// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of cps2recomp.
//
// A frame as a list of textured quads, for a GPU that draws them (the Wii's GX); nothing here depends on it. Three parts:
//   Capture: what a frame is drawn from, taken as the board draws it (the registers each line, and at the first line the
//            scroll maps, the object list and the palette).
//   TileCache: the graphics ROM's tiles, decoded as they are needed into 4-bit atlases laid out as GX wants them (8x8
//            blocks), one atlas for each size of tile: 8x8, 16x16 and 32x32 (the scroll screens' and the objects').
//   Build: the quads, in the order they are drawn:
//            scroll screens back to front, each a pass of tiles that writes colour and its priority as depth;
//            objects front to back, each tile twice: colour where its level is above the depth (the front scroll
//            pixel's priority), then a claim that writes depth 31 (a pixel an object has drawn stays its, shown or not).
//          Pen 15 is transparent (alpha test). Depth starts at 0, the colour at the palette's backdrop.
//   Replay: the same quads drawn on the CPU by those rules, to check them against Video's own lines.
#pragma once
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace cps2recomp {

class Video;
struct Board;
class PagedFile;

namespace gx {

constexpr int kW = 384, kH = 224;
constexpr int kAtlas = 1024; // pixels each way
constexpr uint32_t kExtraBase = 0x2000000; // CPS+: where the extra 32 MiB of graphics start (tile place + this)

struct LineRegs {
    uint16_t base[3], sx[3], sy[3], videoControl, other, rowOffset, layerControl;
    uint16_t on;      // a CPS-1's: the layers (bit 1-3) its layer control and video control have on
    uint16_t high[4]; // a CPS-1's: the pens of each tile group in front of the objects
};

struct Frame {
    LineRegs line[kH];
    uint16_t objRegs[6];
    uint8_t maps[3][0x4000]; // the three scroll maps as video RAM has them at the first line
    uint16_t rowTable[0x400]; // scroll 2's row scroll words
    uint16_t objects[0x1000];
    int lastObject;
    uint16_t priorityControl;
    uint32_t palette[0xC00]; // 0x00BBGGRR
    bool cps1;
    const Board *board; // a CPS-1's graphics mapper
    bool cpsPlus;        // CPS+: objects marked in objExt and scroll tiles with attribute bit 9 are drawn from the extra graphics
    uint8_t objExt[0x400]; // (by object entry)
    int baseChanged; // lines whose map base differs from the first's (not drawn as such)
};

enum UnitClass { k8 = 0, k16 = 1, k32 = 2 };

class TileCache {
public:
    TileCache();
    ~TileCache();
    void SetGraphics(const uint8_t *graphics, size_t size);
    // Streamed stock graphics (the Wii's CPS+): tiles below kExtraBase are read through this, a page at a time, in place of SetGraphics's
    void SetStock(PagedFile *stock) { m_stock = stock; }
    // CPS+: graphics from `extraBase` on (Frame::cpsPlus: tiles at kExtraBase + their place) are read through this, a page at a time
    void SetExtension(PagedFile *extra) { m_extra = extra; }
    // Reads ahead the pages that tile entries of an object list (as video RAM has them: x, y, code, attributes) will want,
    // for the entries marked in `marks` (by entry); the next frame's list is known as the game writes it
    void Prefetch(const uint16_t *objects, const uint8_t *marks, int entries);
    void NewFrame();
    // The slot of the tile whose first row is at `at` in the ROM: -1 if it is not in the ROM or the atlas is full this
    // frame; `empty` is set when every pixel is transparent
    int Get(UnitClass c, uint32_t at, bool &empty);
    const uint8_t *Atlas(UnitClass c) const {
        return m_atlas[c];
    }
    static int Size(UnitClass c) {
        return 8 << c;
    }
    static void Origin(UnitClass c, int slot, int &x, int &y) {
        const int per = kAtlas / Size(c);
        x = (slot % per) * Size(c);
        y = (slot / per) * Size(c);
    }
    // The pen (0-15) at a pixel of an atlas
    uint8_t Pen(UnitClass c, int ax, int ay) const;
    uint64_t decoded = 0, full = 0, outside = 0;
    // The slots decoded since NewFrame (the GPU's copy of the atlas is to be made current for these)
    std::vector<int> fresh[3];

private:
    const uint8_t *m_g = nullptr;
    PagedFile *m_stock = nullptr;
    size_t m_size = 0;
    PagedFile *m_extra = nullptr;
    uint8_t *m_atlas[3] = {};
    std::unordered_map<uint64_t, int> m_slots[3];
    std::vector<uint64_t> m_key[3];
    std::vector<uint32_t> m_stamp[3];
    std::vector<uint8_t> m_empty[3];
    int m_next[3] = {}, m_hand[3] = {};
    uint32_t m_frame = 1;
};

struct Quad {
    int16_t x0, y0, x1, y1; // the screen rectangle
    int16_t u0, v0, u1, v1; // the tile's pixel coordinates at (x0,y0) and (x1,y1): descending where flipped
    uint16_t slot, line;    // the tile's slot in its atlas, the palette line (16 colours)
    uint8_t cls, z;         // UnitClass; the depth value 0-31 (scroll: its priority; objects: its level)
    uint16_t mask;          // kHigh: the pens (bit n: pen n) that stand in front of the objects
    uint8_t kind;           // kScroll, or for an object tile kColour (colour pass, then claim) or kClaim (claim only)
};
// kHigh (a CPS-1's): the pens of the layer below the objects that stay in front of them: depth 2, no colour
enum { kScroll = 0, kColour = 1, kClaim = 2, kHigh = 3 };

struct Scene {
    std::vector<Quad> quads;
    uint32_t backdrop = 0;
    uint32_t scrollQuads = 0, objectQuads = 0, dropped = 0;
};

// What a frame is drawn from, taken from the Video as the board draws it: FirstLine at line 0, Line at every line
struct Capture {
    static void FirstLine(Video &video, Frame &frame);
    static void Line(Video &video, Frame &frame, int row);
};

void Build(const Frame &frame, TileCache &cache, Scene &scene);

// The scene drawn on the CPU by the GPU's rules: 0x00BBGGRR pixels, kW by kH
void Replay(const Scene &scene, const TileCache &cache, const uint32_t *palette, uint32_t *picture);

} // namespace gx
} // namespace cps2recomp
