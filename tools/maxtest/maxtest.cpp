// Build (from the repository top, with recomp-common/archive.cpp and lzma/*.c compiled to obj/*.o, and -lz):
//   g++ -std=c++20 -O2 -w -I recomp-common -I. -o maxtest tools/maxtest/maxtest.cpp video/video.cpp video/native.cpp video/native_render.cpp video/gxscene.cpp sound/z80.cpp sound/qsound.cpp sound/driver.cpp sound/okim6295.cpp third_party/ymfm_opm.cpp machine/*.cpp runtime/recomp.cpp runtime/recomp_z80.cpp runtime/no_blocks.cpp runtime/no_z80_blocks.cpp runtime/no_game.cpp obj/*.o -lz
// Checks: maxtest ROMDIR FRAMES; RAND=1 made-up play; STREAMCHECK=1 streamed set through the GX scene code against the set held whole
// Headless check of the CPS+ set (game.cfg games/sfa3max): loads it through machine/romset, runs frames, dumps PPMs.
//   maxtest ROMDIR FRAMES        (env: RAND=1 made-up play; DUMPDIR=dir writes flat program images and exits)
#include "machine/machine.h"
#include "video/gxscene.h"
#include "runtime/game.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
using namespace cps2recomp;
namespace cps2recomp { Game &TheGame() { static Game g; return g; } }
int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/home/claude/maxrom";
    int frames = argc > 2 ? atoi(argv[2]) : 600;
    RomList list = ParseRomList(
        "sfa3max.03c:9ec9a93b sfa3max.04c:960b0cb6 sz3dup.05c:49e2fce9 sz3up.06c:5d665555 sz3up.07c:1c11e502 sz3upu.08c:fcdd63d4 sfa3max.09c:a1ade035 sfa3max.10b:2804ffd2 plus/sfa3max.prg:dfae9bd2 plus/sfa3max.win:d0310610",
        "sfa3max.13m:94820c14 sfa3max.15m:0adba05d sfa3max.17m:19176778 sfa3max.19m:79852579 sz3upu.14m:8598055a sz3upu.16m:579b0116 sz3upu.18m:688028bc sz3upu.20m:e56e5e97 plus/sfa3max.gfx:6894d2d0",
        "sz3dup.01:b569dd9d sz3up.02:fed1a62c sz3dup.z80:5c98459f",
        "sz3.11m:1c89eed1 sz3.12m:f392b13a plus/sz3dup.snd:6eef473a",
        "sfz3j.key:d30cca8d");
    RomSet set; std::string err;
    if (!LoadRomSet(dir, list, set, err)) { fprintf(stderr, "load: %s\n", err.c_str()); return 1; }
    fprintf(stderr, "loaded: program %zu gfx %zu z80 %zu samples %zu plus.program %zu plus.gfx %zu windowF %zu\n", set.program.size(), set.graphics.size(), set.soundProgram.size(), set.samples.size(), set.plus ? set.plus->program.size() : 0, set.plus ? set.plus->graphics.size() : 0, set.windowF.size());
    if (const char *d = getenv("DUMPDIR")) {
        std::vector<uint8_t> ops(0x1000000, 0), dat(0x1000000, 0);
        memcpy(ops.data(), set.opcodes.data(), set.opcodes.size()); memcpy(dat.data(), set.program.data(), set.program.size());
        memcpy(ops.data() + 0xA00000, set.plus->program.data(), set.plus->program.size()); memcpy(dat.data() + 0xA00000, set.plus->program.data(), set.plus->program.size());
        memcpy(ops.data() + 0x500000, set.windowF.data(), set.windowF.size()); memcpy(dat.data() + 0x500000, set.windowF.data(), set.windowF.size());
        std::string b = std::string(d) + "/program.bin";
        FILE *o = fopen(b.c_str(), "wb"); fwrite(ops.data(), 1, ops.size(), o); fclose(o);
        o = fopen((b + ".data").c_str(), "wb"); fwrite(dat.data(), 1, dat.size(), o); fclose(o);
        o = fopen((b + ".z80").c_str(), "wb"); fwrite(set.soundProgram.data(), 1, set.soundProgram.size(), o); fclose(o);
        return 0;
    }

    if (getenv("STREAMCHECK")) {
        // The streamed set (extra graphics and samples read a page at a time) drawn through the GX scene code, against the
        // set held whole drawn by the video: every frame's picture and the sound must be the same.
        RomList ls = list;
        ls.streamPlus = true; ls.sidecar = std::string(dir) + "/sfa3max";
        ls.gfxPages = getenv("GFXPAGES") ? atoi(getenv("GFXPAGES")) : 512;
        RomSet ss;
        if (!LoadRomSet(dir, ls, ss, err)) { fprintf(stderr, "stream load: %s\n", err.c_str()); return 1; }
        fprintf(stderr, "streamed: samples %zu (resident), graphics file %llu, samples file %llu\n", ss.samples.size(), (unsigned long long)ss.plusGraphicsFile->Size(), (unsigned long long)ss.plusSamplesFile->Size());
        Machine A(set), B(ss);
        static gx::Frame frame; memset(&frame, 0, sizeof frame);
        gx::TileCache cache; cache.SetGraphics(ss.graphics.data(), ss.graphics.size()); cache.SetExtension(ss.plusGraphicsFile.get());
        B.lineHook = [&](int row) { if (row == 0) gx::Capture::FirstLine(B.video, frame); gx::Capture::Line(B.video, frame, row); };
        B.drawing = false;
        static uint32_t pic[gx::kW * gx::kH];
        uint32_t r = 12345; uint16_t h0 = 0, h1 = 0; int badFrames = 0, badAudio = 0; long badPixels = 0;
        for (int f = 0; f < frames; f++) {
            uint16_t p0, p1 = 0;
            if (getenv("RAND") && f > 800) {
                if (f % 6 == 0) { r = r * 1664525u + 1013904223u; h0 = (uint16_t)(r >> 8) & 0x3FF; if ((r >> 4) % 9 == 0) h0 |= kStart; if ((r >> 9) % 40 == 0) h0 |= kCoin; r = r * 1664525u + 1013904223u; h1 = (uint16_t)(r >> 8) & 0x3FF; if ((r >> 4) % 9 == 0) h1 |= kStart; }
                p0 = h0; p1 = h1;
            } else { int t = f % 240; p0 = 0; if (f > 800) { if (t < 6) p0 |= kCoin; if (t >= 60 && t < 66) p0 |= kStart; if (t >= 120 && t < 126) p0 |= kPunch1; if (t >= 180 && t < 186) p0 |= kPunch1; } }
            A.players[0] = B.players[0] = p0; A.players[1] = B.players[1] = p1;
            A.RunFrame(); B.RunFrame();
            cache.NewFrame();
            gx::Scene scene; gx::Build(frame, cache, scene);
            gx::Replay(scene, cache, frame.palette, pic);
            const uint32_t *pa = A.Picture(); long bad = 0;
            for (int i = 0; i < gx::kW * gx::kH; i++) if ((pa[i] & 0xFFFFFF) != (pic[i] & 0xFFFFFF)) bad++;
            if (bad && getenv("DUMPBAD") && badFrames < 12) {
                char n1[64], n2[64]; snprintf(n1, sizeof n1, "bad%04d_video.ppm", f); snprintf(n2, sizeof n2, "bad%04d_gx.ppm", f);
                for (int k = 0; k < 2; k++) { FILE *o = fopen(k ? n2 : n1, "wb"); fprintf(o, "P6\n%d %d\n255\n", gx::kW, gx::kH); const uint32_t *src = k ? pic : pa; for (int i = 0; i < gx::kW * gx::kH; i++) { fputc(src[i], o); fputc(src[i] >> 8, o); fputc(src[i] >> 16, o); } fclose(o); }
            }
            if (bad) { badFrames++; badPixels += bad; if (badFrames <= 20) fprintf(stderr, "frame %d: %ld pixels differ\n", f, bad); }
            if (A.audio != B.audio) { badAudio++; if (badAudio <= 3) fprintf(stderr, "frame %d: audio differs\n", f); }
            A.audio.clear(); B.audio.clear();
        }
        fprintf(stderr, "STREAMCHECK: %d frames, %d pictures differ (%ld pixels), %d sound frames differ\n", frames, badFrames, badPixels, badAudio);
        fprintf(stderr, "gfx pager: hits %llu misses %llu failed %llu; samples pager: hits %llu misses %llu failed %llu; tiles outside %llu full %llu\n",
                (unsigned long long)ss.plusGraphicsFile->hits, (unsigned long long)ss.plusGraphicsFile->misses, (unsigned long long)ss.plusGraphicsFile->failed,
                (unsigned long long)ss.plusSamplesFile->hits, (unsigned long long)ss.plusSamplesFile->misses, (unsigned long long)ss.plusSamplesFile->failed,
                (unsigned long long)cache.outside, (unsigned long long)cache.full);
        return badFrames || badAudio ? 2 : 0;
    }
    Machine m(set);
    m.cpu.keepHistory = true;
    std::vector<uint8_t> touch(set.plus->graphics.size() >> 14, 0), everTouch(touch.size(), 0); m.video.SetExtraTouch(touch.data());
    size_t maxPages = 0, totalNew = 0; double sumPages = 0; size_t framesMeasured = 0;
    double audioE = 0; size_t audioN = 0;
    uint32_t r = 12345; uint16_t h0 = 0, h1 = 0;
    for (int f = 0; f < frames; f++) {
        if (getenv("RAND") && f > 800) {
            if (f % 6 == 0) {
                r = r * 1664525u + 1013904223u; h0 = (uint16_t)(r >> 8) & 0x3FF; if ((r >> 4) % 9 == 0) h0 |= kStart; if ((r >> 9) % 40 == 0) h0 |= kCoin;
                r = r * 1664525u + 1013904223u; h1 = (uint16_t)(r >> 8) & 0x3FF; if ((r >> 4) % 9 == 0) h1 |= kStart;
            }
            m.players[0] = h0; m.players[1] = h1;
        } else {
            int t = f % 240; uint16_t b = 0;
            if (f > 800) { if (t < 6) b |= kCoin; if (t >= 60 && t < 66) b |= kStart; if (t >= 120 && t < 126) b |= kPunch1; if (t >= 180 && t < 186) b |= kPunch1; }
            m.players[0] = b;
        }
        std::fill(touch.begin(), touch.end(), 0);
        m.RunFrame();
        { size_t n = 0; for (size_t i = 0; i < touch.size(); i++) if (touch[i]) { n++; if (!everTouch[i]) { everTouch[i] = 1; totalNew++; } } maxPages = std::max(maxPages, n); sumPages += n; framesMeasured++; }
        { double e = 0; for (int16_t v : m.audio) e += (double)v * v; audioE += e; audioN += m.audio.size(); m.audio.clear(); }
        if (f % 200 == 199) {
            char name[64]; snprintf(name, sizeof name, "frame%04d.ppm", f + 1);
            FILE *o = fopen(name, "wb"); int w = m.PictureWidth();
            fprintf(o, "P6\n%d 224\n255\n", w);
            const uint32_t *p = m.Picture();
            for (int i = 0; i < w * 224; i++) { fputc(p[i], o); fputc(p[i] >> 8, o); fputc(p[i] >> 16, o); }
            fclose(o);
        }
    }
    fprintf(stderr, "ext gfx: max %zu pages/frame (%zu KB), mean %.1f, distinct %zu pages (%zu KB) of %zu\n", maxPages, maxPages * 16, sumPages / framesMeasured, totalNew, totalNew * 16, touch.size());
    fprintf(stderr, "audio samples %zu rms %.1f\n", audioN, audioN ? sqrt(audioE / audioN) : 0.0);
    return 0;
}
