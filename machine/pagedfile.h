// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of cps2recomp.
//
// A big read-only file (a CPS+ set's 32 MiB of extra graphics, 24 MiB of extra samples) held a few pages at a time in
// memory, the least recently used page let go: for a Wii, which has room for the rest of the game but not for these.
// The pages are read from wherever `read` gets them (an archive's stored file, a file on the SD card). Not thread safe.
#pragma once

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

namespace cps2recomp {

class PagedFile {
public:
    using Read = std::function<bool(uint64_t at, uint8_t *out, size_t size)>;

    // pageSize: a power of two; pages: how many are kept
    PagedFile(Read read, uint64_t size, size_t pageSize, int pages)
        : m_read(std::move(read))
        , m_size(size)
        , m_shift(Log2(pageSize))
        , m_pageSize(pageSize)
        , m_slotOf((size + pageSize - 1) / pageSize, -1)
        , m_page(static_cast<size_t>(pages) * pageSize)
        , m_stamp(pages, 0)
        , m_which(pages, -1) {}

    uint64_t Size() const {
        return m_size;
    }
    size_t PageSize() const {
        return m_pageSize;
    }
    // `size` bytes at `at`, which must not cross a page (tiles, aligned, do not); null past the end or if a read failed
    const uint8_t *Get(uint64_t at, size_t size) {
        if (at + size > m_size) {
            return nullptr;
        }
        const int slot = Slot(at >> m_shift);
        return slot < 0 ? nullptr : &m_page[static_cast<size_t>(slot) * m_pageSize + (at & (m_pageSize - 1))];
    }
    // One byte (0 past the end): for a reader that moves through the file in order, as a sample voice does. When it
    // moves into the second half of a page, the next page is read ahead.
    uint8_t Byte(uint64_t at) {
        const uint64_t page = at >> m_shift;
        if (page != m_lastPage) {
            if (at >= m_size) {
                return 0;
            }
            const int slot = Slot(page);
            if (slot < 0) {
                return 0;
            }
            m_lastPage = page;
            m_lastPtr = &m_page[static_cast<size_t>(slot) * m_pageSize];
        }
        if ((at & (m_pageSize - 1)) == (m_pageSize >> 1) && page + 1 < m_slotOf.size() && m_slotOf[page + 1] < 0) {
            Slot(page + 1);
            // (the read may have let the page just used go: take it again)
            m_lastPage = ~0ull;
            return Byte(at);
        }
        return m_lastPtr[at & (m_pageSize - 1)];
    }
    // Reads the page that has `at` if it is not here (a guess at what is needed soon)
    void Prefetch(uint64_t at) {
        if (at < m_size) {
            Slot(at >> m_shift);
        }
    }

    uint64_t hits = 0, misses = 0, failed = 0;
    // Diagnostics: the page reads that took over 4 ms and the longest read (ms) since the last TakeReadStats
    unsigned slowReads = 0, longestMs = 0;
    void TakeReadStats(unsigned &slow, unsigned &longest) {
        slow = slowReads;
        longest = longestMs;
        slowReads = longestMs = 0;
    }
    // Pages in memory and how many are kept
    int Resident() const {
        int n = 0;
        for (int w : m_which) {
            n += w >= 0;
        }
        return n;
    }

private:
    static unsigned Log2(size_t v) {
        unsigned n = 0;
        while ((static_cast<size_t>(1) << n) < v) {
            n++;
        }
        return n;
    }
    int Slot(uint64_t page) {
        const int found = m_slotOf[page];
        if (found >= 0) {
            hits++;
            m_stamp[found] = ++m_clock;
            return found;
        }
        misses++;
        int victim = 0;
        for (size_t s = 0; s < m_stamp.size(); s++) {
            if (m_which[s] < 0) {
                victim = static_cast<int>(s);
                break;
            }
            if (m_stamp[s] < m_stamp[victim]) {
                victim = static_cast<int>(s);
            }
        }
        if (m_which[victim] >= 0) {
            m_slotOf[m_which[victim]] = -1;
            if (m_lastPage == static_cast<uint64_t>(m_which[victim])) {
                m_lastPage = ~0ull;
            }
            m_which[victim] = -1;
        }
        uint8_t *at = &m_page[static_cast<size_t>(victim) * m_pageSize];
        const uint64_t first = page << m_shift;
        const size_t want = static_cast<size_t>(std::min<uint64_t>(m_pageSize, m_size - first));
        const auto began = std::chrono::steady_clock::now();
        const bool ok = m_read(first, at, want);
        const unsigned ms = static_cast<unsigned>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
        if (ms > 4) {
            slowReads++;
        }
        longestMs = std::max(longestMs, ms);
        if (!ok) {
            failed++;
            return -1;
        }
        if (want < m_pageSize) {
            memset(at + want, 0, m_pageSize - want);
        }
        m_which[victim] = static_cast<int64_t>(page);
        m_slotOf[page] = victim;
        m_stamp[victim] = ++m_clock;
        return victim;
    }

    Read m_read;
    uint64_t m_size;
    unsigned m_shift;
    size_t m_pageSize;
    std::vector<int> m_slotOf;     // the slot each page is in, or -1
    std::vector<uint8_t> m_page;   // the slots' bytes
    std::vector<uint64_t> m_stamp; // when each slot was last used
    std::vector<int64_t> m_which;  // the page each slot has, or -1
    uint64_t m_clock = 0;
    uint64_t m_lastPage = ~0ull;
    const uint8_t *m_lastPtr = nullptr;
};

} // namespace cps2recomp
