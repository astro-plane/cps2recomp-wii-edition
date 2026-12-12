// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of cps2recomp.
#include "gxscene.h"
#include "../machine/pagedfile.h"

#include "video.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

namespace cps2recomp {

namespace {
// CPS-A registers (word index), as in video.cpp
enum { kScroll1Base = 1, kOtherBase = 4, kScroll1X = 6, kRowScrollOffset = 16, kVideoControl = 17 };
enum { kObjPriority = 2, kObjXOffset = 4, kObjYOffset = 5 };

inline uint16_t Word(const uint8_t *p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

// Eight pixels of a tile row from its four bytes: one bit plane per byte, leftmost pixel in bit 7
inline void Unpack(const uint8_t *row, uint8_t *pixels) {
    const uint8_t b0 = row[0], b1 = row[1], b2 = row[2], b3 = row[3];
    for (int k = 0; k < 8; k++) {
        const int s = 7 - k;
        pixels[k] = static_cast<uint8_t>(((b0 >> s) & 1) | (((b1 >> s) & 1) << 1) | (((b2 >> s) & 1) << 2) | (((b3 >> s) & 1) << 3));
    }
}
} // namespace

// Friend of Video: its registers and what it has latched
struct GxCapture {
    static void FirstLine(Video &v, gx::Frame &f) {
        memcpy(f.objRegs, v.m_src.objectRegs, sizeof(f.objRegs));
        memcpy(f.objects, v.m_objects, sizeof(f.objects));
        f.lastObject = v.m_lastObject;
        f.priorityControl = v.m_priorityControl;
        memcpy(f.palette, v.m_palette, sizeof(f.palette));
        f.baseChanged = 0;
        f.cps1 = v.m_src.board.cps1;
        f.cpsPlus = v.m_cpsPlus;
        memcpy(f.objExt, v.m_objectsFromExtra, sizeof(f.objExt));
        f.board = &v.m_src.board;
        const uint16_t *a = v.m_src.cpsA;
        for (int which = 0; which < 3; which++) {
            const uint32_t base = (static_cast<uint32_t>(a[kScroll1Base + which]) * 256) & ~0x3FFFu & 0x3FFFF;
            memcpy(f.maps[which], &v.m_src.videoRam[base], 0x4000);
        }
        const uint32_t other = (static_cast<uint32_t>(a[kOtherBase]) * 256) & ~0x7FFu & 0x3FFFF;
        for (int n = 0; n < 0x400; n++) {
            f.rowTable[n] = Word(&v.m_src.videoRam[(other + n * 2) & 0x3FFFF]);
        }
    }
    static void Line(Video &v, gx::Frame &f, int row) {
        const uint16_t *a = v.m_src.cpsA;
        gx::LineRegs &l = f.line[row];
        for (int which = 0; which < 3; which++) {
            l.base[which] = a[kScroll1Base + which];
            l.sx[which] = a[kScroll1X + which * 2];
            l.sy[which] = a[kScroll1X + which * 2 + 1];
        }
        l.videoControl = a[kVideoControl];
        l.other = a[kOtherBase];
        l.rowOffset = a[kRowScrollOffset];
        l.layerControl = v.m_src.cpsB[v.m_src.board.layerControl / 2];
        if (v.m_src.board.cps1) {
            const Board &b = v.m_src.board;
            l.on = 0;
            for (int layer = 1; layer <= 3; layer++) {
                if ((l.layerControl & b.enable[layer - 1]) && (layer == 1 || (l.videoControl & (layer == 2 ? 0x04 : 0x08)))) {
                    l.on |= 1u << layer;
                }
            }
            for (int g = 0; g < 4; g++) {
                l.high[g] = v.m_src.cpsB[b.priority[g] / 2];
            }
        }
        if (row > 0 && (l.base[0] != f.line[0].base[0] || l.base[1] != f.line[0].base[1] || l.base[2] != f.line[0].base[2] || l.other != f.line[0].other)) {
            f.baseChanged++;
        }
    }
};

namespace gx {

void Capture::FirstLine(Video &video, Frame &frame) {
    GxCapture::FirstLine(video, frame);
}
void Capture::Line(Video &video, Frame &frame, int row) {
    GxCapture::Line(video, frame, row);
}

// ---- the tile cache ----

TileCache::TileCache() {
    for (int c = 0; c < 3; c++) {
        const size_t bytes = static_cast<size_t>(kAtlas) * kAtlas / 2;
        m_atlas[c] = static_cast<uint8_t *>(memalign(32, bytes));
        memset(m_atlas[c], 0, bytes);
        const int slots = (kAtlas / Size(static_cast<UnitClass>(c))) * (kAtlas / Size(static_cast<UnitClass>(c)));
        m_key[c].assign(slots, 0);
        m_stamp[c].assign(slots, 0);
        m_empty[c].assign(slots, 0);
    }
}

TileCache::~TileCache() {
    for (uint8_t *a : m_atlas) {
        free(a);
    }
}

void TileCache::SetGraphics(const uint8_t *graphics, size_t size) {
    m_g = graphics;
    m_size = size;
    for (int c = 0; c < 3; c++) {
        m_slots[c].clear();
        m_next[c] = m_hand[c] = 0;
        std::fill(m_stamp[c].begin(), m_stamp[c].end(), 0);
    }
}

void TileCache::Prefetch(const uint16_t *objects, const uint8_t *marks, int entries) {
    if (!m_extra && !m_stock) {
        return;
    }
    for (int e = 0; e < entries; e++) {
        const uint16_t *o = &objects[e * 4];
        if (o[1] >= 0x8000 || o[3] >= 0xFF00) {
            break; // (the list ends at the first entry marked so, as Video's does)
        }
        PagedFile *pager = marks[e] ? m_extra : m_stock;
        if (!pager) {
            continue;
        }
        const uint32_t code = o[2] + ((static_cast<uint32_t>(o[1]) & 0x6000u) << 3) + (marks[e] == 2 ? 0x10000u : 0u); // (mark 2: a bank up)
        const uint16_t attr = o[3];
        const int across = ((attr >> 8) & 0x0F) + 1, down = ((attr >> 12) & 0x0F) + 1;
        // (the entry's tiles: a block of up to 16 across wraps within its row of sixteen; the pages it spans)
        for (int ty = 0; ty < down; ty++) {
            for (int tx = 0; tx < across; tx++) {
                const uint32_t tile = (code & ~0xFu) + ((code + tx) & 0xF) + 0x10 * ty;
                pager->Prefetch(static_cast<uint64_t>(tile) * 128);
            }
        }
    }
}

void TileCache::NewFrame() {
    m_frame++;
    for (auto &f : fresh) {
        f.clear();
    }
}

int TileCache::Get(UnitClass c, uint32_t at, bool &empty) {
    const uint64_t key = at;
    auto found = m_slots[c].find(key);
    if (found != m_slots[c].end()) {
        const int slot = found->second;
        m_stamp[c][slot] = m_frame;
        empty = m_empty[c][slot] != 0;
        return slot;
    }
    const int size = Size(c), rowBytes = c == k32 ? 16 : 8, parts = size / 8;
    const size_t tileBytes = static_cast<size_t>(size - 1) * rowBytes + parts * 4;
    const uint8_t *src = nullptr;
    bool later = false; // (the page is being read by the helper: the tile is left out of this frame, not waited for)
    if (m_extra && at >= kExtraBase) {
        src = m_extra->GetOrAsk(at - kExtraBase, tileBytes, later); // (CPS+: read a page at a time)
    } else if (m_stock && at < kExtraBase) {
        src = m_stock->GetOrAsk(at, tileBytes, later);
    } else if (m_g && at < m_size && static_cast<size_t>(at) + tileBytes <= m_size) {
        src = &m_g[at];
    }
    if (!src) {
        if (!later) {
            outside++;
        }
        return -1;
    }
    const int slots = static_cast<int>(m_key[c].size());
    int slot = -1;
    if (m_next[c] < slots) {
        slot = m_next[c]++;
    } else {
        // (a slot not used this frame: the GPU draws the frame's quads after they are all made, so those must stay)
        for (int tries = 0; tries < slots; tries++) {
            const int s = m_hand[c];
            m_hand[c] = (m_hand[c] + 1) % slots;
            if (m_stamp[c][s] != m_frame) {
                slot = s;
                m_slots[c].erase(m_key[c][s]);
                break;
            }
        }
        if (slot < 0) {
            full++;
            return -1;
        }
    }
    // decode: rows of `parts` eight-pixel pieces
    int ox, oy;
    Origin(c, slot, ox, oy);
    uint8_t px[32];
    bool any = false;
    uint8_t *atlas = m_atlas[c];
    for (int r = 0; r < size; r++) {
        for (int part = 0; part < parts; part++) {
            Unpack(&src[static_cast<size_t>(r) * rowBytes + part * 4], &px[part * 8]);
        }
        const int ay = oy + r;
        for (int x = 0; x < size; x += 2) {
            const int ax = ox + x;
            any |= px[x] != 15 || px[x + 1] != 15;
            atlas[((ay >> 3) * (kAtlas / 8) + (ax >> 3)) * 32 + (ay & 7) * 4 + ((ax & 7) >> 1)] = static_cast<uint8_t>((px[x] << 4) | px[x + 1]);
        }
    }
    decoded++;
    fresh[c].push_back(slot);
    m_key[c][slot] = key;
    m_stamp[c][slot] = m_frame;
    m_empty[c][slot] = any ? 0 : 1;
    m_slots[c][key] = slot;
    empty = !any;
    return slot;
}

uint8_t TileCache::Pen(UnitClass c, int ax, int ay) const {
    const uint8_t b = m_atlas[c][((ay >> 3) * (kAtlas / 8) + (ax >> 3)) * 32 + (ay & 7) * 4 + ((ax & 7) >> 1)];
    return (ax & 1) ? (b & 15) : (b >> 4);
}

// ---- the quads ----

namespace {

struct Emitter {
    Scene &scene;
    TileCache &cache;

    // A unit of class c placed with its top left at (px, py), clipped to the screen and to lines [l0, l1)
    void Tile(UnitClass c, uint32_t at, int px, int py, bool flipX, bool flipY, int line, int z, int kind, int l0, int l1, uint16_t mask = 0, uint16_t highMask = 0) {
        const int size = TileCache::Size(c);
        const int dx0 = std::max(px, 0), dx1 = std::min(px + size, kW);
        const int dy0 = std::max(py, l0), dy1 = std::min(py + size, l1);
        if (dx0 >= dx1 || dy0 >= dy1) {
            return;
        }
        bool empty = false;
        const int slot = cache.Get(c, at, empty);
        if (slot < 0) {
            scene.dropped++;
            return;
        }
        if (empty) {
            return;
        }
        Quad q;
        q.x0 = static_cast<int16_t>(dx0);
        q.x1 = static_cast<int16_t>(dx1);
        q.y0 = static_cast<int16_t>(dy0);
        q.y1 = static_cast<int16_t>(dy1);
        q.u0 = static_cast<int16_t>(flipX ? size - (dx0 - px) : dx0 - px);
        q.u1 = static_cast<int16_t>(flipX ? size - (dx1 - px) : dx1 - px);
        q.v0 = static_cast<int16_t>(flipY ? size - (dy0 - py) : dy0 - py);
        q.v1 = static_cast<int16_t>(flipY ? size - (dy1 - py) : dy1 - py);
        q.slot = static_cast<uint16_t>(slot);
        q.line = static_cast<uint16_t>(line);
        q.cls = static_cast<uint8_t>(c);
        q.z = static_cast<uint8_t>(z);
        q.kind = static_cast<uint8_t>(kind);
        q.mask = mask;
        scene.quads.push_back(q);
        if (highMask) {
            q.kind = kHigh;
            q.mask = highMask;
            q.z = 2;
            scene.quads.push_back(q);
        }
    }
};

// The layer order and priorities a line's layer control and the frame's priority control give (Video::RenderLineAs)
struct Order {
    unsigned layer[3];
    unsigned prio[3];
};

Order OrderOf(uint16_t control, uint16_t priorityControl) {
    unsigned l0 = (control >> 6) & 3, l1 = (control >> 8) & 3, l2 = (control >> 10) & 3, l3 = (control >> 12) & 3;
    unsigned p0 = (priorityControl >> (4 * l0)) & 0xF, p1 = (priorityControl >> (4 * l1)) & 0xF;
    unsigned p2 = (priorityControl >> (4 * l2)) & 0xF, p3 = (priorityControl >> (4 * l3)) & 0xF;
    if (l0 == 0) {
        l0 = l1;
        l1 = 0;
        p0 = p1;
    }
    if (l1 == 0) {
        l1 = l2;
        l2 = 0;
        p1 = p2;
    }
    if (l2 == 0) {
        l2 = l3;
        l3 = 0;
        p2 = p3;
    }
    return Order{{l0, l1, l2}, {p0, p1, p2}};
}

bool Enabled(unsigned layer, uint16_t control, uint16_t videoControl) {
    switch (layer) {
    case 1: return (control & 0x02) != 0;
    case 2: return (control & 0x04) != 0 && (videoControl & 0x04) != 0;
    case 3: return (control & 0x08) != 0 && (videoControl & 0x08) != 0;
    default: return false;
    }
}

} // namespace

namespace {
int64_t MapTile(const Board &board, uint8_t kind, uint32_t unit) {
    for (const GfxRange &range : board.gfxMap) {
        if ((range.kinds & kind) && unit >= range.start && unit <= range.end) {
            uint32_t base = 0;
            for (unsigned b = 0; b < range.bank; b++) {
                base += board.gfxBanks[b];
            }
            return base + (unit & (board.gfxBanks[range.bank] - 1));
        }
    }
    return -1;
}

// A CPS-1 frame (Video::RenderLineCps1): lines are grouped in bands of one layer order; in each, the layers back to
// front with the objects at their place in the order. The layer just below the objects also puts its high pens
// (kHigh: depth 2) in front of them. Objects are the first entry in front: colour where the depth is still 0, then
// a claim.
void BuildCps1(const Frame &f, TileCache &cache, Scene &scene) {
    Emitter e{scene, cache};
    int start = 0;
    while (start < kH) {
        auto same = [&](int a, int b) {
            return f.line[a].layerControl == f.line[b].layerControl && f.line[a].on == f.line[b].on;
        };
        int end = start + 1;
        while (end < kH && same(start, end)) {
            end++;
        }
        const LineRegs &r0 = f.line[start];
        unsigned order[4];
        for (int n = 0; n < 4; n++) {
            order[n] = (r0.layerControl >> (6 + 2 * n)) & 3u;
        }
        for (int n = 0; n < 4; n++) {
            const unsigned layer = order[n];
            if (layer == 0) {
                for (int i = 0; i <= f.lastObject; i += 4) {
                    const int x = f.objects[i], y = f.objects[i + 1];
                    const uint32_t code = f.objects[i + 2];
                    const uint16_t attr = f.objects[i + 3];
                    const bool blocks = (attr & 0xFF00) != 0;
                    const int across = blocks ? ((attr >> 8) & 0x0F) + 1 : 1, down = blocks ? ((attr >> 12) & 0x0F) + 1 : 1;
                    const bool flipX = attr & 0x20, flipY = attr & 0x40;
                    for (int ty = 0; ty < down; ty++) {
                        const int sy = (y + ty * 16) & 0x1FF;
                        if (sy - Video::kFirstLine >= end || sy - Video::kFirstLine + 16 <= start) {
                            continue;
                        }
                        for (int tx = 0; tx < across; tx++) {
                            const int tileX = static_cast<int16_t>(x) + tx * 16;
                            const int sx = (tileX & 0x1FF) - Video::kFirstColumn;
                            if (sx <= -16 || sx >= kW) {
                                continue;
                            }
                            const int cx = flipX ? across - 1 - tx : tx, cy = flipY ? down - 1 - ty : ty;
                            const uint32_t tile = (code & ~0xFu) + ((code + cx) & 0xF) + 0x10 * cy;
                            uint32_t at = tile * 128;
                            if (!f.board->gfxMap.empty()) {
                                const int64_t mapped = MapTile(*f.board, GfxRange::kObjects, tile << 1);
                                if (mapped < 0) {
                                    continue;
                                }
                                at = static_cast<uint32_t>(mapped) * 64;
                            }
                            e.Tile(k16, at, sx, sy - Video::kFirstLine, flipX, flipY, attr & 0x1F, 1, kColour, start, end);
                        }
                    }
                }
                continue;
            }
            if (!(r0.on & (1u << layer))) {
                continue;
            }
            const bool below = n < 3 && order[n + 1] == 0;
            const int which = static_cast<int>(layer) - 1;
            const int shift = 3 + which, size = 1 << shift;
            const uint32_t mapMask = (64u << shift) - 1;
            const UnitClass cls = which == 0 ? k8 : which == 1 ? k16 : k32;
            const uint8_t *map = f.maps[which];
            // bands of lines in which this layer's registers (and scroll 2's row word) are the same
            int line = start;
            while (line < end) {
                auto keyEq = [&](int a, int b) {
                    const LineRegs &p = f.line[a], &q = f.line[b];
                    uint32_t ra = 0, rb = 0;
                    if (which == 1 && (p.videoControl & 1)) {
                        ra = f.rowTable[(a + 16 + p.rowOffset) & 0x3FF];
                        rb = f.rowTable[(b + 16 + q.rowOffset) & 0x3FF];
                    }
                    return p.base[which] == q.base[which] && p.sx[which] == q.sx[which] && p.sy[which] == q.sy[which] && ra == rb;
                };
                int stop = line + 1;
                while (stop < end && keyEq(line, stop)) {
                    stop++;
                }
                const LineRegs &r = f.line[line];
                uint32_t scrollX = r.sx[which];
                if (which == 1 && (r.videoControl & 1)) {
                    scrollX += f.rowTable[(line + 16 + r.rowOffset) & 0x3FF];
                }
                const uint32_t firstX = static_cast<uint32_t>(64 + static_cast<int>(scrollX)) & mapMask;
                const uint32_t y0 = static_cast<uint32_t>(line + 16 + r.sy[which]) & mapMask;
                uint32_t row = y0 >> shift;
                for (int top = line - static_cast<int>(y0 & (size - 1)); top < stop; top += size, row = (row + 1) & 63) {
                    int out = -static_cast<int>(firstX & (size - 1));
                    uint32_t column = firstX >> shift;
                    for (; out < kW; out += size, column = (column + 1) & 63) {
                        uint32_t index;
                        switch (which) {
                        case 0: index = (row & 0x1F) + (column << 5) + ((row & 0x20) << 6); break;
                        case 1: index = (row & 0x0F) + (column << 4) + ((row & 0x30) << 6); break;
                        default: index = (row & 0x07) + (column << 3) + ((row & 0x38) << 6); break;
                        }
                        uint32_t code = Word(&map[index * 4]);
                        const uint16_t attr = Word(&map[index * 4 + 2]);
                        if (which == 2) {
                            code &= 0x3FFF;
                        }
                        uint32_t at;
                        if (!f.board->gfxMap.empty()) {
                            static const uint8_t kKinds[3] = {GfxRange::kScroll1, GfxRange::kScroll2, GfxRange::kScroll3};
                            const int64_t mapped = MapTile(*f.board, kKinds[which], code << (which == 0 ? 0 : which == 1 ? 1 : 3));
                            if (mapped < 0) {
                                continue;
                            }
                            at = static_cast<uint32_t>(mapped) * 64 + (which == 0 && (column & 1) ? 4 : 0);
                        } else {
                            switch (which) {
                            case 0: at = code * 64 + ((column & 1) ? 4 : 0); break;
                            case 1: at = code * 128; break;
                            default: at = code * 512; break;
                            }
                        }
                        const uint16_t highMask = below ? r.high[(attr >> 7) & 3] & 0x7FFF : 0;
                        e.Tile(cls, at, out, top, (attr & 0x20) != 0, (attr & 0x40) != 0, (attr & 0x1F) + 0x20 * (which + 1), 0, kScroll, line, stop, 0, highMask);
                    }
                }
                line = stop;
            }
        }
        start = end;
    }
    scene.scrollQuads = 0;
    scene.objectQuads = static_cast<uint32_t>(scene.quads.size());
}
} // namespace

void Build(const Frame &f, TileCache &cache, Scene &scene) {
    scene.quads.clear();
    scene.dropped = 0;
    cache.NewFrame();
    scene.backdrop = f.palette[0xBFF];
    if (f.cps1) {
        BuildCps1(f, cache, scene);
        return;
    }
    Emitter e{scene, cache};

    // The scroll screens, back to front. A layer's lines are grouped in bands where what it is drawn with is the same.
    struct Key {
        int which; // 0-2, or -1: none on this line
        uint16_t base, sx, sy;
        uint32_t row; // scroll 2's row scroll word for the line (or 0)
        uint8_t prio;
        bool operator==(const Key &o) const {
            return which == o.which && (which < 0 || (base == o.base && sx == o.sx && sy == o.sy && row == o.row && prio == o.prio));
        }
    };
    for (int n = 0; n < 3; n++) {
        int line = 0;
        while (line < kH) {
            auto keyOf = [&](int y) {
                const LineRegs &r = f.line[y];
                const Order o = OrderOf(r.layerControl, f.priorityControl);
                Key k{-1, 0, 0, 0, 0, 0};
                const unsigned layer = o.layer[n];
                if (layer && Enabled(layer, r.layerControl, r.videoControl)) {
                    const int which = static_cast<int>(layer) - 1;
                    k.which = which;
                    k.base = r.base[which];
                    k.sx = r.sx[which];
                    k.sy = r.sy[which];
                    k.prio = static_cast<uint8_t>(o.prio[n]);
                    if (which == 1 && (r.videoControl & 1)) {
                        k.row = f.rowTable[(y + 16 + r.rowOffset) & 0x3FF];
                    }
                }
                return k;
            };
            const Key k = keyOf(line);
            int end = line + 1;
            while (end < kH && keyOf(end) == k) {
                end++;
            }
            if (k.which >= 0) {
                const int which = k.which;
                const int shift = 3 + which, size = 1 << shift;
                const uint32_t mapMask = (64u << shift) - 1;
                const uint32_t scrollX = k.sx + k.row;
                const uint32_t firstX = static_cast<uint32_t>(64 + static_cast<int>(scrollX)) & mapMask;
                const uint32_t y0 = static_cast<uint32_t>(line + 16 + k.sy) & mapMask;
                uint32_t row = y0 >> shift;
                const UnitClass cls = which == 0 ? k8 : which == 1 ? k16 : k32;
                const uint8_t *map = f.maps[which];
                for (int top = line - static_cast<int>(y0 & (size - 1)); top < end; top += size, row = (row + 1) & 63) {
                    int out = -static_cast<int>(firstX & (size - 1));
                    uint32_t column = firstX >> shift;
                    for (; out < kW; out += size, column = (column + 1) & 63) {
                        uint32_t index;
                        switch (which) {
                        case 0: index = (row & 0x1F) + (column << 5) + ((row & 0x20) << 6); break;
                        case 1: index = (row & 0x0F) + (column << 4) + ((row & 0x30) << 6); break;
                        default: index = (row & 0x07) + (column << 3) + ((row & 0x38) << 6); break;
                        }
                        uint32_t code = Word(&map[index * 4]);
                        const uint16_t attr = Word(&map[index * 4 + 2]);
                        uint32_t at;
                        switch (which) {
                        case 0: at = 0x800000 + code * 64 + ((column & 1) ? 4 : 0); break;
                        case 1: at = 0x800000 + code * 128; break;
                        default: code &= 0x3FFF; at = 0x800000 + code * 512; break;
                        }
                        if (f.cpsPlus && (attr & 0x200)) {
                            at += kExtraBase; // (CPS+: attribute bit 9 picks the extra half of the graphics)
                        }
                        e.Tile(cls, at, out, top, (attr & 0x20) != 0, (attr & 0x40) != 0, (attr & 0x1F) + 0x20 * (which + 1), k.prio, kScroll, line, end);
                    }
                }
            }
            line = end;
        }
    }
    scene.scrollQuads = static_cast<uint32_t>(scene.quads.size());

    // The objects, last entry (in front) first
    const int xOffset = 64 - f.objRegs[kObjXOffset];
    const int yOffset = 16 - f.objRegs[kObjYOffset];
    for (int i = f.lastObject; i >= 0; i -= 4) {
        int x = f.objects[i];
        int y = f.objects[i + 1];
        const unsigned level = (x >> 13) & 7;
        const uint32_t code = f.objects[i + 2] + ((y & 0x6000u) << 3);
        const uint16_t attr = f.objects[i + 3];
        if (attr & 0x80) {
            x += f.objRegs[kObjXOffset];
            y += f.objRegs[kObjYOffset];
        }
        const int across = ((attr >> 8) & 0x0F) + 1, down = ((attr >> 12) & 0x0F) + 1;
        const bool flipX = attr & 0x20, flipY = attr & 0x40;
        const int line = attr & 0x1F;
        for (int ty = 0; ty < down; ty++) {
            const int sy = (y + ty * 16 + yOffset) & 0x3FF;
            for (int tx = 0; tx < across; tx++) {
                const int sx = ((x + tx * 16 + xOffset) & 0x3FF) - Video::kFirstColumn;
                if (sx <= -16 || sx >= kW) {
                    continue;
                }
                uint32_t tile;
                if (across == 1 && down == 1) {
                    tile = code;
                } else {
                    const int cx = flipX ? across - 1 - tx : tx;
                    const int cy = flipY ? down - 1 - ty : ty;
                    tile = (!flipX && !flipY) ? (code & ~0xFu) + ((code + cx) & 0xF) + 0x10 * cy : code + cx + 0x10 * cy;
                }
                e.Tile(k16, (f.cpsPlus && f.objExt[i >> 2]) ? (tile + (f.objExt[i >> 2] == 2 ? 0x10000u : 0u)) * 128 + kExtraBase : tile * 128, sx, sy - Video::kFirstLine, flipX, flipY, line, level, level ? kColour : kClaim, 0, kH);
            }
        }
    }
    scene.objectQuads = static_cast<uint32_t>(scene.quads.size()) - scene.scrollQuads;
}

// ---- the same on the CPU ----

void Replay(const Scene &scene, const TileCache &cache, const uint32_t *palette, uint32_t *picture) {
    static uint8_t z[kW * kH];
    for (int i = 0; i < kW * kH; i++) {
        picture[i] = scene.backdrop;
        z[i] = 0;
    }
    for (const Quad &q : scene.quads) {
        int ox, oy;
        TileCache::Origin(static_cast<UnitClass>(q.cls), q.slot, ox, oy);
        const int du = q.u1 > q.u0 ? 1 : -1, dv = q.v1 > q.v0 ? 1 : -1;
        for (int y = q.y0; y < q.y1; y++) {
            // the unit's pixel under this row's centre: a descending range starts at its edge, so take the one inside it
            const int v = dv > 0 ? q.v0 + (y - q.y0) : q.v0 - (y - q.y0) - 1;
            for (int x = q.x0; x < q.x1; x++) {
                const int u = du > 0 ? q.u0 + (x - q.x0) : q.u0 - (x - q.x0) - 1;
                const uint8_t pen = cache.Pen(static_cast<UnitClass>(q.cls), ox + u, oy + v);
                if (pen == 15) {
                    continue;
                }
                const int at = y * kW + x;
                if (q.kind == kHigh) {
                    if ((q.mask >> pen) & 1) {
                        z[at] = 2;
                    }
                } else if (q.kind == kScroll) {
                    picture[at] = palette[q.line * 16 + pen];
                    z[at] = q.z;
                } else {
                    // (a colour pass, then the claim: depth 31 where nothing has claimed it)
                    if (q.kind == kColour && q.z > z[at]) {
                        picture[at] = palette[q.line * 16 + pen];
                    }
                    if (z[at] < 31) {
                        z[at] = 31;
                    }
                }
            }
        }
    }
}

} // namespace gx
} // namespace cps2recomp
