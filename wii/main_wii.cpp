// Wii front end, step 2: mount the SD card, load the ROM set, run the core for 600 frames with no picture, no sound,
// no input, and log the timing to sd:/cps2/cps2.log. Reused from the MVC2 port: video init, libfat, log-per-write.
#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <sys/stat.h>
#include <wiiuse/wpad.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "game_info.h"
#include "machine/machine.h"
#include "video/gxscene.h"

#include "bootdol.h"
#include "astropad.h"
#include "home.h"
#include <new>
#include <exception>
size_t Mem2Used();
size_t Mem2Peak();

static void *g_xfb, *g_xfbs[3];
static int g_cur;
static void *g_fifo;
static GXRModeObj *g_mode;
static volatile bool g_quit;

static bool g_hold;
static char g_held[24000];
static int g_heldN;
static void Log(const char *fmt, ...) {
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    line[n++] = '\n';
    if (g_hold) { // (while the game runs: kept in memory, no console text over the picture, no SD write in a frame)
        if (g_heldN + n > (int)sizeof g_held) g_heldN = 0;
        memcpy(g_held + g_heldN, line, n);
        g_heldN += n;
        return;
    }
    fwrite(line, 1, n, stdout);
    if (g_heldN) {
        if (FILE *f = fopen(HP("/cps2.log"), "a")) { fwrite(g_held, 1, g_heldN, f); fclose(f); }
        g_heldN = 0;
    }
    if (FILE *f = fopen(HP("/cps2.log"), "a")) { // opened for every write: libfat only records the size at close
        fwrite(line, 1, n, f);
        fclose(f);
    }
}
namespace cps2recomp { extern void (*g_romProgress)(const char *what); }
static void PowerCb() { g_quit = true; }
static void WaitHome() {
    Log("Press HOME to leave.");
    while (!g_quit) {
        WPAD_ScanPads(); PAD_ScanPads();
        if ((WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (WPAD_ButtonsDown(0) & WPAD_CLASSIC_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) break;
        VIDEO_WaitVSync();
    }
    astropad::Stop();
    BootDol(BootDolPath(), [](u32 sz) -> void * { return ::operator new(sz, std::nothrow); });
    exit(0);
}
// "video = 240p" (or 480i, 480p) in sd:/cps2/cps2.cfg; default 480i. 240p: 640x240 progressive, the 240-line mode.
static bool g_frameskip = true; // "frameskip = 0" in cps2.cfg turns it off
static bool g_sharp = false; // "filter = sharp": nearest-pixel scaling (uneven column widths) instead of smooth
static int g_y0, g_vh; // the picture's place on the screen: whole-number line scale, centred
static bool g_gpu = true; // "renderer = cpu" in cps2.cfg: the picture drawn by the CPU as before
static bool g_defl = true; // "deflicker = 0" in cps2.cfg turns the 480i deflicker filter off
static int g_ax, g_ay; // "alignx" / "aligny" in cps2.cfg: the picture moved across and down (pixels, and 240p lines)
static int g_cheatXor = 1; // RetroArch's FBNeo cheat addresses count the 68000's work RAM byte-swapped; "cheatswap = 0" in cps2.cfg turns that off
struct CheatPoke { uint32_t addr; uint8_t value; };
static CheatPoke g_pokes[16];
static int g_npokes;
static void ReadCheats() {
    if (FILE *f = fopen(HP("/" GAME_ROM_SET ".cheats"), "r")) {
        unsigned i, a, v;
        while (g_npokes < 16 && fscanf(f, "%u %u %u", &i, &a, &v) == 3) g_pokes[g_npokes++] = {a, static_cast<uint8_t>(v)};
        fclose(f);
        Log("cheats on: %d", g_npokes);
    }
}
static int g_asgKind[4], g_asgIdx[4]; // sd:/cps2/players.cfg: who is player 1..4 (kind 1 GameCube pad, 2 Classic Controller, 0 nobody)
static bool g_asg;
static void ReadAssign() {
    if (FILE *f = fopen(HP("/players.cfg"), "r")) {
        char line[64];
        while (fgets(line, sizeof line, f)) {
            int n = 0, idx = 0;
            char kind[8] = {};
            if (sscanf(line, "p%d = %2s%d", &n, kind, &idx) >= 2 && n >= 1 && n <= 4) {
                g_asg = true;
                if (!strcmp(kind, "gc")) { g_asgKind[n - 1] = 1; g_asgIdx[n - 1] = idx; }
                if (!strcmp(kind, "cl")) { g_asgKind[n - 1] = 2; g_asgIdx[n - 1] = idx; }
                if (!strcmp(kind, "as")) { g_asgKind[n - 1] = 3; g_asgIdx[n - 1] = idx > 0 && idx < astropad::kPads ? idx : 0; }
            }
        }
        fclose(f);
    }
}
static int g_rot = 0; // sd:/cps2/<rom set>.rot: 0 normal, 1 rotated right (clockwise), 2 rotated left
static int g_want = 1; // 0 = 480i, 1 = 240p (default), 2 = 480p
static void ReadCfg() {
    char line[200];
    if (FILE *f = fopen(HP("/cps2.cfg"), "r")) {
        while (fgets(line, sizeof line, f)) {
            if (line[0] != '#' && strstr(line, "frameskip") && strstr(line, "0")) g_frameskip = false;
            if (line[0] != '#' && strstr(line, "filter") && strstr(line, "sharp")) g_sharp = true;
            if (line[0] != '#' && strstr(line, "renderer") && strstr(line, "cpu")) g_gpu = false;
            if (line[0] != '#' && !strncmp(line, "deflicker", 9)) { const char *q = strchr(line, '='); if (q) g_defl = atoi(q + 1) != 0; }
            if (line[0] != '#' && !strncmp(line, "alignx", 6)) { const char *q = strchr(line, '='); if (q) g_ax = atoi(q + 1); }
            if (line[0] != '#' && !strncmp(line, "aligny", 6)) { const char *q = strchr(line, '='); if (q) g_ay = atoi(q + 1); }
            if (line[0] != '#' && strstr(line, "cheatswap") && strstr(line, "0")) g_cheatXor = 0;
            if (line[0] == '#' || !strstr(line, "video")) continue;
            if (strstr(line, "480i")) g_want = 0;
            else if (strstr(line, "240")) g_want = 1;
            else if (strstr(line, "480p")) g_want = 2;
        }
        fclose(f);
    }
}
static void ReadRot() {
    if (FILE *f = fopen(HP("/" GAME_ROM_SET ".rot"), "r")) {
        int v;
        if (fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 2) g_rot = v;
        fclose(f);
    }
}
static void VideoStart() {
    VIDEO_Init();
    const bool pal = VIDEO_GetCurrentTvMode() == VI_PAL;
    switch (g_want) {
    case 1: g_mode = pal ? &TVEurgb60Hz240Ds : &TVNtsc240Ds; break;
    case 2: g_mode = pal ? &TVEurgb60Hz480Prog : &TVNtsc480Prog; break;
    default: g_mode = pal ? &TVEurgb60Hz480IntDf : &TVNtsc480IntDf; break;
    }
    g_xfbs[0] = g_xfb = SYS_AllocateFramebuffer(g_mode);
    g_xfbs[1] = SYS_AllocateFramebuffer(g_mode);
    g_xfbs[2] = SYS_AllocateFramebuffer(g_mode);
    VIDEO_ClearFrameBuffer(g_mode, g_xfbs[1], COLOR_BLACK);
    VIDEO_ClearFrameBuffer(g_mode, g_xfbs[2], COLOR_BLACK);
    VIDEO_Configure(g_mode);
    VIDEO_ClearFrameBuffer(g_mode, g_xfb, COLOR_BLACK);
    console_init(g_xfb, 20, 20, g_mode->fbWidth, g_mode->xfbHeight - 20, g_mode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_SetNextFramebuffer(g_xfb);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (g_mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    printf("\x1b[2;0H");
}


// ---- GX: the 384x224 picture as an RGB565 texture on a quad over the whole screen ----
static GXTexObj g_tex;
static uint16_t *g_texbuf;
enum { kW = 384, kH = 224 };

static void GxStart() {
    g_fifo = memalign(32, 256 * 1024);
    memset(g_fifo, 0, 256 * 1024);
    GX_Init(g_fifo, 256 * 1024);
    GXColor black = {0, 0, 0, 255};
    GX_SetCopyClear(black, GX_MAX_Z24);
    GX_SetViewport(0, 0, g_mode->fbWidth, g_mode->efbHeight, 0, 1);
    const f32 yscale = GX_GetYScaleFactor(g_mode->efbHeight, g_mode->xfbHeight);
    const u32 xfbh = GX_SetDispCopyYScale(yscale);
    GX_SetScissor(0, 0, g_mode->fbWidth, g_mode->efbHeight);
    GX_SetDispCopySrc(0, 0, g_mode->fbWidth, g_mode->efbHeight);
    GX_SetDispCopyDst(g_mode->fbWidth, xfbh);
    {
        static const u8 on[7] = {8, 8, 10, 12, 10, 8, 8};
        u8 v[7];
        memcpy(v, on, 7);
        if (!(g_mode->viTVMode & VI_NON_INTERLACE) && g_defl) GX_SetCopyFilter(g_mode->aa, g_mode->sample_pattern, GX_TRUE, v);
        else GX_SetCopyFilter(g_mode->aa, g_mode->sample_pattern, GX_TRUE, g_mode->vfilter);
    }
    GX_SetFieldMode(g_mode->field_rendering, (g_mode->viHeight == 2 * g_mode->xfbHeight) ? GX_ENABLE : GX_DISABLE);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetDispCopyGamma(GX_GM_1_0);

    g_texbuf = static_cast<uint16_t *>(memalign(32, kW * kH * 2));
    memset(g_texbuf, 0, kW * kH * 2);
    GX_InitTexObj(&g_tex, g_texbuf, kW, kH, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjFilterMode(&g_tex, g_sharp ? GX_NEAR : GX_LINEAR, g_sharp ? GX_NEAR : GX_LINEAR);
    { const int vs = g_mode->efbHeight / kH > 0 ? g_mode->efbHeight / kH : 1; g_vh = kH * vs; g_y0 = (g_mode->efbHeight - g_vh) / 2; }

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetNumChans(0);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    Mtx44 proj;
    guOrtho(proj, 0, g_mode->efbHeight, 0, g_mode->fbWidth, 0, 1);
    GX_LoadProjectionMtx(proj, GX_ORTHOGRAPHIC);
    Mtx mv;
    guMtxIdentity(mv);
    GX_LoadPosMtxImm(mv, GX_PNMTX0);
}

// the picture (0x00BBGGRR words) to the texture's 4x4 tiles of RGB565
#define RGB565(c) static_cast<uint32_t>((((c) & 0xF8) << 8) | (((c) >> 5) & 0x7E0) | (((c) >> 19) & 0x1F))
static void ConvertPicture(const uint32_t *pic) {
    uint32_t *out = reinterpret_cast<uint32_t *>(g_texbuf); // two pixels a store
    for (int ty = 0; ty < kH; ty += 4) {
        const uint32_t *r0 = pic + ty * kW, *r1 = r0 + kW, *r2 = r1 + kW, *r3 = r2 + kW;
        for (int tx = 0; tx < kW; tx += 4) {
            const uint32_t *r[4] = {r0 + tx, r1 + tx, r2 + tx, r3 + tx};
            for (int y = 0; y < 4; y++) {
                const uint32_t *p = r[y];
                __builtin_prefetch(p + 16); // two tiles ahead: the 750 has no prefetcher of its own
                *out++ = (RGB565(p[0]) << 16) | RGB565(p[1]);
                *out++ = (RGB565(p[2]) << 16) | RGB565(p[3]);
            }
        }
    }
    DCFlushRange(g_texbuf, kW * kH * 2);
}

void AudioOpen();
void AudioPush(const int16_t *in, int n, int rate);
unsigned AudioDry();
unsigned AudioBlocks();
unsigned AudioRing();
static u64 g_tConv, g_tGx, g_tWait;
void GxSceneInit(const cps2recomp::gx::TileCache &cache);
void GxSceneRender(const cps2recomp::gx::Scene &scene, cps2recomp::gx::TileCache &cache, const uint32_t *palette, void *texbuf, int fbW, int efbH, int yOff);
static cps2recomp::gx::Frame *g_frame;
static cps2recomp::gx::TileCache *g_cache;
static cps2recomp::gx::Scene g_scene;
static u64 g_quads;
static void Present(const uint32_t *pic) {
    const u64 t0 = gettime();
    if (pic) {
        ConvertPicture(pic);
    } else {
        cps2recomp::gx::Build(*g_frame, *g_cache, g_scene);
        g_quads += g_scene.quads.size();
        GxSceneRender(g_scene, *g_cache, g_frame->palette, g_texbuf, g_mode->fbWidth, g_mode->efbHeight, g_y0);
    }
    const u64 t1 = gettime();
    GX_InvalidateTexAll();
    GX_LoadTexObj(&g_tex, GX_TEXMAP0);
    const f32 w = g_mode->fbWidth, oy = g_ay * (g_mode->efbHeight / 240.0f), ox = (f32)g_ax, y0 = g_y0 + oy, h = g_y0 + g_vh + oy;
    if (g_rot) {
        // sideways: a 3:4 picture, full height, centred (a TV is 4:3, so it is 0.5625 of the width)
        const f32 pw = w * 0.5625f, x0 = (w - pw) / 2 + ox, x1 = x0 + pw, ty0 = oy, ty1 = g_mode->efbHeight + oy;
        // corners top-left, top-right, bottom-right, bottom-left take these texture corners
        static const f32 uv[2][4][2] = {{{0, 1}, {0, 0}, {1, 0}, {1, 1}}, {{1, 0}, {1, 1}, {0, 1}, {0, 0}}};
        const f32 (*t)[2] = uv[g_rot - 1];
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(x0, ty0, 0); GX_TexCoord2f32(t[0][0], t[0][1]);
        GX_Position3f32(x1, ty0, 0); GX_TexCoord2f32(t[1][0], t[1][1]);
        GX_Position3f32(x1, ty1, 0); GX_TexCoord2f32(t[2][0], t[2][1]);
        GX_Position3f32(x0, ty1, 0); GX_TexCoord2f32(t[3][0], t[3][1]);
        GX_End();
    } else {
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    GX_Position3f32(ox, y0, 0);  GX_TexCoord2f32(0, 0);
    GX_Position3f32(w + ox, y0, 0);  GX_TexCoord2f32(1, 0);
    GX_Position3f32(w + ox, h, 0);  GX_TexCoord2f32(1, 1);
    GX_Position3f32(ox, h, 0);  GX_TexCoord2f32(0, 1);
    GX_End();
    }
    GX_DrawDone();
    g_cur = (g_cur + 1) % 3;
    GX_CopyDisp(g_xfbs[g_cur], GX_TRUE);
    GX_Flush();
    g_tConv += t1 - t0;
    g_tGx += gettime() - t1;
}
// the picture is shown at the next refresh after this
static void Show() {
    VIDEO_SetNextFramebuffer(g_xfbs[g_cur]);
    VIDEO_Flush();
}

// buttons: GameCube pad, or a Classic Controller. A/B/X = punches 1-3, Y/L/R = kicks, START, Z or MINUS = coin, HOME quits
// The DIP switches: kept in sd:/cps2/<set>.dip (three hex bytes, banks A B C); X on the selection screen edits them
static bool g_wantDip;
static bool LoadDip(uint8_t *dip) {
    unsigned a, b, c;
    bool ok = false;
    if (FILE *f = fopen(HP("/" GAME_ROM_SET ".dip"), "r")) {
        ok = fscanf(f, "%x %x %x", &a, &b, &c) == 3;
        fclose(f);
        if (ok) { dip[0] = a; dip[1] = b; dip[2] = c; }
    }
    return ok;
}
static void SaveDip(const uint8_t *dip) {
    if (FILE *f = fopen(HP("/" GAME_ROM_SET ".dip"), "w")) {
        fprintf(f, "%02X %02X %02X\n", dip[0], dip[1], dip[2]);
        fclose(f);
    }
}
static void EditDip(uint8_t *dip, const uint8_t *board) {
    int row = 0, col = 0;
    for (;;) {
        printf("\x1b[2J\x1b[2;0H  ==== DIP switches: %s ====\n\n  switch:   1 2 3 4 5 6 7 8   (1 = on, as bits 0-7)\n\n", GAME_NAME);
        for (int r = 0; r < 3; r++) {
            printf("  bank %c:  ", 'A' + r);
            for (int c = 0; c < 8; c++) printf("%c%d%c", (r == row && c == col) ? '[' : ' ', (dip[r] >> c) & 1, (r == row && c == col) ? ']' : ' ');
            printf("   %02X (board: %02X)\n", dip[r], board[r]);
        }
        printf("\n  d-pad: move   A: flip   Y: back to the board's settings   START/B: save and go\n");
        for (;;) {
            VIDEO_WaitVSync();
            PAD_ScanPads();
            WPAD_ScanPads();
            const u32 pd = PAD_ButtonsDown(0), wd = WPAD_ButtonsDown(0);
            if (g_quit) return;
            if ((pd & PAD_BUTTON_LEFT) || (wd & WPAD_CLASSIC_BUTTON_LEFT)) { col = (col + 7) % 8; break; }
            if ((pd & PAD_BUTTON_RIGHT) || (wd & WPAD_CLASSIC_BUTTON_RIGHT)) { col = (col + 1) % 8; break; }
            if ((pd & PAD_BUTTON_UP) || (wd & WPAD_CLASSIC_BUTTON_UP)) { row = (row + 2) % 3; break; }
            if ((pd & PAD_BUTTON_DOWN) || (wd & WPAD_CLASSIC_BUTTON_DOWN)) { row = (row + 1) % 3; break; }
            if ((pd & PAD_BUTTON_A) || (wd & WPAD_CLASSIC_BUTTON_A)) { dip[row] ^= (uint8_t)(1 << col); break; }
            if ((pd & PAD_BUTTON_Y) || (wd & WPAD_CLASSIC_BUTTON_Y)) { memcpy(dip, board, 3); break; }
            if ((pd & (PAD_BUTTON_START | PAD_BUTTON_B)) || (wd & (WPAD_CLASSIC_BUTTON_PLUS | WPAD_CLASSIC_BUTTON_B))) { SaveDip(dip); printf("\x1b[2J\x1b[2;0H"); return; }
        }
    }
}

// One controller, one player: Classic Controllers (and a sideways-held Wii Remote is not used), then GameCube pads, in the order
// they are found; player 1 is the first, player 2 the next. (HOME on any controller, or L+R+START on a GameCube pad, quits.)
static uint16_t Decode(u32 pad, u32 wp) {
    using cps2recomp::Button;
    uint16_t b = 0;
    if ((pad & PAD_BUTTON_UP) || (wp & WPAD_CLASSIC_BUTTON_UP)) b |= Button::kUp;
    if ((pad & PAD_BUTTON_DOWN) || (wp & WPAD_CLASSIC_BUTTON_DOWN)) b |= Button::kDown;
    if ((pad & PAD_BUTTON_LEFT) || (wp & WPAD_CLASSIC_BUTTON_LEFT)) b |= Button::kLeft;
    if ((pad & PAD_BUTTON_RIGHT) || (wp & WPAD_CLASSIC_BUTTON_RIGHT)) b |= Button::kRight;
    if ((pad & PAD_BUTTON_A) || (wp & WPAD_CLASSIC_BUTTON_A)) b |= Button::kPunch1;
    if ((pad & PAD_BUTTON_B) || (wp & WPAD_CLASSIC_BUTTON_B)) b |= Button::kPunch2;
    if ((pad & PAD_BUTTON_X) || (wp & WPAD_CLASSIC_BUTTON_X)) b |= Button::kPunch3;
    if ((pad & PAD_BUTTON_Y) || (wp & WPAD_CLASSIC_BUTTON_Y)) b |= Button::kKick1;
    if ((pad & PAD_TRIGGER_L) || (wp & (WPAD_CLASSIC_BUTTON_FULL_L | WPAD_CLASSIC_BUTTON_ZL))) b |= Button::kKick2;
    if ((pad & PAD_TRIGGER_R) || (wp & (WPAD_CLASSIC_BUTTON_FULL_R | WPAD_CLASSIC_BUTTON_ZR))) b |= Button::kKick3;
    if ((pad & PAD_BUTTON_START) || (wp & WPAD_CLASSIC_BUTTON_PLUS)) b |= Button::kStart;
    if ((pad & PAD_TRIGGER_Z) || (wp & WPAD_CLASSIC_BUTTON_MINUS)) b |= Button::kCoin;
    return b;
}
// the Astro City pad is laid out like a six-button Genesis pad: D E F are its A B C, and A B C (the top row) are its X Y Z.
// A six-button game (a fighter) takes A B C as the punches and D E F as the kicks, as Genesis fighters do; a game with
// three buttons or fewer takes D E F as its buttons 1 2 3, as on a Genesis, and A B C repeat them for the other hand
constexpr int ButtonCount(const char *s) {
    int n = 1;
    for (; *s; s++) if (*s == '|') n++;
    return n;
}
#ifdef GAME_BUTTONS
static const bool kSixButtons = ButtonCount(GAME_BUTTONS) > 3 || GAME_GENRE[0] == 'F'; // (or a fighter)
#else
static const bool kSixButtons = GAME_GENRE[0] == 'F'; // "Fighting"
#endif
static uint16_t DecodeAstro(unsigned a) {
    using cps2recomp::Button;
    uint16_t b = 0;
    if (a & astropad::kUp) b |= Button::kUp;
    if (a & astropad::kDown) b |= Button::kDown;
    if (a & astropad::kLeft) b |= Button::kLeft;
    if (a & astropad::kRight) b |= Button::kRight;
    if (kSixButtons) {
        if (a & astropad::kB4) b |= Button::kPunch1; // A B C, the top row (X Y Z)
        if (a & astropad::kB5) b |= Button::kPunch2;
        if (a & astropad::kB6) b |= Button::kPunch3;
        if (a & astropad::kB1) b |= Button::kKick1; // D E F, the bottom row (A B C)
        if (a & astropad::kB2) b |= Button::kKick2;
        if (a & astropad::kB3) b |= Button::kKick3;
    } else {
        if (a & (astropad::kB1 | astropad::kB4)) b |= Button::kPunch1; // D or A
        if (a & (astropad::kB2 | astropad::kB5)) b |= Button::kPunch2; // E or B
        if (a & (astropad::kB3 | astropad::kB6)) b |= Button::kPunch3; // F or C
    }
    if (a & astropad::kStart) b |= Button::kStart;
    if (a & astropad::kCoin) b |= Button::kCoin;
    return b;
}
static void ReadInputs(cps2recomp::Machine &m) {
    if (astropad::Poll()) Log("astro pad: %s", astropad::g_status);
    if ((astropad::Bits(0) | astropad::Bits(1)) & astropad::kHome) g_quit = true;
    const u32 padsOn = PAD_ScanPads();
    WPAD_ScanPads();
    int n = 0;
    for (int a = 0; a < astropad::kPads; a++) if (astropad::Found(a)) m.players[n++] = DecodeAstro(astropad::Bits(a)); // (plugged in, so it is player 1 unless Controller Order says otherwise)
    for (int c = 0; c < 4; c++) {
        u32 type;
        if (WPAD_Probe(c, &type) != WPAD_ERR_NONE) continue;
        const u32 wp = WPAD_ButtonsHeld(c);
        if (wp & (WPAD_CLASSIC_BUTTON_HOME | WPAD_BUTTON_HOME)) g_quit = true;
        if (type == WPAD_EXP_CLASSIC && n < cps2recomp::Machine::kMaxPlayers) m.players[n++] = Decode(0, wp);
    }
    for (int c = 0; c < 4; c++) {
        if (!(padsOn & (1u << c))) continue;
        const u32 pad = PAD_ButtonsHeld(c);
        if ((pad & (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_BUTTON_START)) == (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_BUTTON_START)) g_quit = true;
        if (n < cps2recomp::Machine::kMaxPlayers) m.players[n++] = Decode(pad, 0);
    }
    for (; n < cps2recomp::Machine::kMaxPlayers; n++) m.players[n] = 0;
    if (g_asg) { // the launcher's "assign players": each player is the controller that was assigned to it
        for (int s = 0; s < 4 && s < cps2recomp::Machine::kMaxPlayers; s++) {
            uint16_t v = 0;
            if (g_asgKind[s] == 1 && (padsOn & (1u << g_asgIdx[s]))) v = Decode(PAD_ButtonsHeld(g_asgIdx[s]), 0);
            else if (g_asgKind[s] == 2) {
                u32 type;
                if (WPAD_Probe(g_asgIdx[s], &type) == WPAD_ERR_NONE && type == WPAD_EXP_CLASSIC) v = Decode(0, WPAD_ButtonsHeld(g_asgIdx[s]));
            }
            if (g_asgKind[s] == 3) v = DecodeAstro(astropad::Bits(g_asgIdx[s]));
            m.players[s] = v;
        }
    }
}

// the board's settings memory (difficulty, lives and so on from the game's test menu): sd:/cps2/<rom set>.eep
static void LoadEeprom(cps2recomp::Machine &m) {
    if (FILE *f = fopen(HP("/" GAME_ROM_SET ".eep"), "rb")) {
        uint8_t b[128];
        if (fread(b, 1, 128, f) == 128) {
            for (int i = 0; i < 64; i++) m.eeprom.words[i] = static_cast<uint16_t>(b[i * 2] | (b[i * 2 + 1] << 8));
            Log("settings memory loaded");
        }
        fclose(f);
    }
    m.eeprom.changed = false;
}
static void SaveEeprom(cps2recomp::Machine &m) {
    if (FILE *f = fopen(HP("/" GAME_ROM_SET ".eep"), "wb")) {
        uint8_t b[128];
        for (int i = 0; i < 64; i++) { b[i * 2] = m.eeprom.words[i] & 255; b[i * 2 + 1] = m.eeprom.words[i] >> 8; }
        fwrite(b, 1, 128, f);
        fclose(f);
        Log("settings memory saved");
    }
    m.eeprom.changed = false;
}

using namespace cps2recomp;

int main() {
    fatInitDefault();
    InitHome(); // (the SD card first, else a USB stick)
    { FILE *lf = fopen("usb:/cps2/launcher.log", "ab"); if (lf) { fprintf(lf, "game start: home=%s\n", g_home); fclose(lf); } }
    // the video mode comes from cps2.cfg: the SD card first: the video mode comes from cps2.cfg
    ReadCfg();
    ReadRot();
    VideoStart();
    PAD_Init();
    WPAD_Init();
    SYS_SetPowerCallback(PowerCb);
    printf("cps2recomp for the Wii (step 2)\n\n");
    mkdir(HP(""), 0777);
    Log("---- build %s %s ---- %s, MEM2 free %u KB, MEM1 arena %u KB", __DATE__, __TIME__, GAME_NAME, (unsigned)(((u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo()) >> 10),
        (unsigned)(((u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo()) >> 10));

#ifndef GAME_BOARD
#define GAME_BOARD ""
#endif
#ifndef GAME_CPS_B
#define GAME_CPS_B ""
#endif
#ifndef GAME_KEY
#define GAME_KEY ""
#endif
#ifndef GAME_OTHER_SET
#define GAME_OTHER_SET ""
#endif
#ifndef GAME_GFX_MAP
#define GAME_GFX_MAP ""
#endif
    RomList list = ParseRomList(GAME_PROGRAM, GAME_GRAPHICS, GAME_SOUND_PROGRAM, GAME_SAMPLES, GAME_KEY, GAME_ROM_SET, GAME_ROM_PARENT, GAME_BOARD, GAME_CPS_B, GAME_OTHER_SET);
    if (!ParseGfxMap(GAME_GFX_MAP, list.board)) { Log("game.cfg's gfx_map cannot be read"); WaitHome(); }
#ifdef GAME_CPU_CLOCK
    list.board.cpuClock = atoi(GAME_CPU_CLOCK);
#endif
#ifdef GAME_DIP
    {
        unsigned a, b, c;
        if (sscanf(GAME_DIP, "%x %x %x", &a, &b, &c) == 3) { list.board.dip[0] = a; list.board.dip[1] = b; list.board.dip[2] = c; }
    }
#endif
    if (!list.plusProgram.empty()) {
        // CPS+ (game.cfg's "plus/" files): the extra graphics and samples are too big for memory; read from the card a page at a time
        // (the graphics are put in order in a file beside the set the first time, which takes a minute or so)
        list.streamPlus = true;
        list.sidecar = std::string(HP("/rom/")) + GAME_ROM_SET;
    }
    RomSet roms;
    std::string error;
    u64 t0 = gettime();
    std::string path = std::string(HP("/rom/")) + GAME_ROM_SET; // the folder, else the .zip (LoadRomSet wants a path that exists)
    struct stat st;
    if (stat(path.c_str(), &st) != 0) path += ".zip";
    cps2recomp::g_romProgress = [](const char *what) { Log("load: %s (MEM2 used %u KB, peak %u KB)", what, (unsigned)(Mem2Used() >> 10), (unsigned)(Mem2Peak() >> 10)); };
    bool loaded = false;
    try {
        loaded = LoadRomSet(path, list, roms, error);
    } catch (const std::exception &e) {
        error = std::string("out of memory (") + e.what() + ")";
    } catch (...) {
        error = "unknown exception while loading";
    }
    if (!loaded) {
        Log("ROM load failed from %s: %s", path.c_str(), error.c_str());
        Log("Put the ROM set at %s/rom/%s (a folder) or %s/rom/%s.zip", g_home, GAME_ROM_SET, g_home, GAME_ROM_SET);
        WaitHome();
    }
    Log("ROMs loaded in %u ms: program %u KB, graphics %u KB, sound %u KB, samples %u KB", (unsigned)ticks_to_millisecs(gettime() - t0),
        (unsigned)(roms.program.size() >> 10), (unsigned)(roms.graphics.size() >> 10), (unsigned)(roms.soundProgram.size() >> 10), (unsigned)(roms.samples.size() >> 10));
    Log("MEM2 used %u KB (peak %u KB)", (unsigned)(Mem2Used() >> 10), (unsigned)(Mem2Peak() >> 10));

    auto machine = std::make_unique<Machine>(roms); // the interpreter: Machine's default cpuMode/soundMode
#ifdef GAME_CD_MUSIC
    { // the arranged CD music (an audio pack on the card, played as it is read; it is not in the repository)
        std::string cdError;
        if (machine->cdMusic.Open(HP("/" GAME_CD_MUSIC), cdError)) Log("CD music: " GAME_CD_MUSIC);
        else Log("CD music: %s (the game keeps its own music)", cdError.c_str());
    }
#endif
#ifdef CPS2_NATIVE
    machine->cpuMode = M68K::Mode::Native; // the translated 68000 and Z80 code (work/puzzle_fighter/gen), and the sound driver as C++
    machine->soundMode = Z80::Mode::Native;
    if (machine->soundDriver) machine->soundSide = Machine::SoundSide::Driver;
    Log("CPU: translated code%s", machine->soundDriver ? ", sound driver in C++" : "");
#else
    Log("CPU: interpreter");
#endif
    {
        uint8_t dip[3];
        memcpy(dip, machine->DipAsSet(), 3);
        const uint8_t board[3] = {dip[0], dip[1], dip[2]};
        LoadDip(dip);
        if (g_wantDip) EditDip(dip, board);
        memcpy(machine->dip, dip, 3);
        Log("DIP switches: %02X %02X %02X (board %02X %02X %02X)", dip[0], dip[1], dip[2], board[0], board[1], board[2]);
    }
    LoadEeprom(*machine);
    ReadCheats();
    ReadAssign();
    if (IOS_GetVersion() == 58) astropad::Start();
    Log("astro pad: %s", astropad::g_status);
    if (FILE *tf = fopen(HP("/testmenu.flag"), "r")) { // the launcher's "arcade menu": the board's test switch on for this run
        fclose(tf);
        remove(HP("/testmenu.flag"));
        machine->testSwitch = true;
        Log("test switch on (arcade menu)");
    }
    machine->Reset();
    Log("machine up; MEM2 used %u KB, MEM1 heap %u KB", (unsigned)(Mem2Used() >> 10), (unsigned)(mallinfo().uordblks >> 10));

    // the game: RunFrame, then the picture to the screen. Timing to the log every 300 frames (us per frame).
    GxStart();
    if (g_gpu) {
        g_frame = new cps2recomp::gx::Frame;
        memset(g_frame, 0, sizeof(*g_frame));
        g_cache = new cps2recomp::gx::TileCache;
        g_cache->SetGraphics(roms.graphics.data(), roms.graphics.size());
        if (roms.plusGraphicsFile) g_cache->SetExtension(roms.plusGraphicsFile.get());
        if (roms.graphicsFile) g_cache->SetStock(roms.graphicsFile.get()); // (CPS+: the stock graphics streamed too)
        GxSceneInit(*g_cache);
        Machine *m = machine.get();
        machine->lineHook = [m](int row) {
            if (row == 0) cps2recomp::gx::Capture::FirstLine(m->video, *g_frame);
            cps2recomp::gx::Capture::Line(m->video, *g_frame, row);
        };
        machine->drawing = false;
    }
    Log("renderer: %s", g_gpu ? "GX (tiles and sprites drawn by the GPU)" : "CPU");
    AudioOpen();
    if (machine->PictureWidth() != kW) { Log("picture width %d, expected %d", machine->PictureWidth(), kW); WaitHome(); }
    Log("video: %dx%d (efb %d), running", g_mode->fbWidth, g_mode->xfbHeight, g_mode->efbHeight);
    u64 sumRun = 0, worst = 0;
    unsigned over = 0, n = 0, skipped = 0, drawn = 0;
    const u64 period = microsecs_to_ticks(static_cast<u32>(1000000.0 / Machine::kFramesPerSecond)); // timebase ticks in a frame (59.63 Hz; the Wii's timebase is not the GameCube's)
    u64 deadline = gettime() + period;
    bool lastDrawn = true;
    g_hold = true;
    std::set_terminate([]() {
        g_hold = false;
        try { throw; } catch (const std::exception &e) { Log("uncaught exception: %s", e.what()); } catch (...) { Log("uncaught exception of an unknown kind"); }
        Log("std::terminate called; MEM2 used %u KB, MEM1 heap %u KB", (unsigned)(Mem2Used() >> 10), (unsigned)(mallinfo().uordblks >> 10));
        exit(1);
    });
    while (!g_quit) {
        ReadInputs(*machine);
        // behind schedule: skip the drawing (the costly part) of this frame, never two in a row
        const bool draw = g_gpu || !(g_frameskip && lastDrawn && gettime() > deadline);
        machine->drawing = draw && !g_gpu; // (the GPU draws from the registers the line hook takes: the CPU draws nothing)
        const u64 a = gettime();
        machine->RunFrame();
        if (machine->eeprom.changed) SaveEeprom(*machine);
        for (int i = 0; i < g_npokes; i++) {
            const uint32_t at = (g_pokes[i].addr ^ g_cheatXor) & 0xFFFF;
            if (at < machine->ram.size()) machine->ram[at] = g_pokes[i].value;
        }
        if (g_gpu && g_cache && roms.plusGraphicsFile) {
            // CPS+: the extra graphics the game has put in the object lists since the last latch are read ahead (what the next
            // frame draws is known as the game writes it)
            for (int bank = 0; bank < 2; bank++) {
                const uint8_t *marks = machine->objectsFromExtra[bank];
                static uint16_t objs[0x1000];
                const uint8_t *ram = &machine->objectRam[bank * 0x2000];
                for (int w = 0; w < 0x1000; w++) objs[w] = static_cast<uint16_t>((ram[w * 2] << 8) | ram[w * 2 + 1]);
                g_cache->Prefetch(objs, marks, 0x400);
            }
        }
        const u64 b = gettime();
        if (machine->cdMusic.IsOpen()) {
            static std::vector<int16_t> cdMixed;
            machine->cdMusic.Render(machine->audio.data(), static_cast<int>(machine->audio.size() / 2), QSound::kSampleRate, cdMixed, 0x10000);
            if (!cdMixed.empty()) AudioPush(cdMixed.data(), static_cast<int>(cdMixed.size() / 2), CdMusic::kRate);
        } else
        AudioPush(machine->audio.data(), static_cast<int>(machine->audio.size() / 2), QSound::kSampleRate);
        machine->audio.clear();
        if (draw) {
            Present(g_gpu ? nullptr : machine->Picture());
            drawn++;
        } else {
            skipped++;
        }
        lastDrawn = draw;
        sumRun += b - a;
        if (b - a > worst) worst = b - a;
        if (ticks_to_microsecs(b - a) > 16780) over++;
        // pace: the next frame starts at its time (if far behind, start again from now)
        const u64 w0 = gettime();
        if (draw) {
            while (gettime() + microsecs_to_ticks(2000) < deadline) LWP_YieldThread(); // (a spin to ~2 ms before: the refresh latches the next picture)
            Show();
        }
        deadline += period;
        if (gettime() > deadline + 4 * period) deadline = gettime() + period;
        while (gettime() + microsecs_to_ticks(1000) < deadline) LWP_YieldThread();
        g_tWait += gettime() - w0;
        if (++n % 300 == 0) {
            Log("frame %u: RunFrame avg %u us (worst %u, %u over 16780); convert %u, gpu %u (per drawn frame), wait %u us; %u drawn, %u skipped; audio ring %u, dry %u of %u; %u quads/frame, %u tiles decoded, cache full %u", n,
                (unsigned)(ticks_to_microsecs(sumRun) / 300), (unsigned)ticks_to_microsecs(worst), over, (unsigned)(drawn ? ticks_to_microsecs(g_tConv) / drawn : 0),
                (unsigned)(drawn ? ticks_to_microsecs(g_tGx) / drawn : 0), (unsigned)(ticks_to_microsecs(g_tWait) / 300), drawn, skipped, AudioRing(), AudioDry(), AudioBlocks(), (unsigned)(g_quads / 300), g_cache ? (unsigned)g_cache->decoded : 0u, g_cache ? (unsigned)g_cache->full : 0u);
            if (roms.plusGraphicsFile)
                Log("CPS+ streaming: stock graphics pages hit %u miss %u failed %u; extra graphics pages hit %u miss %u failed %u; sample pages hit %u miss %u failed %u; MEM2 used %u KB",
                    roms.graphicsFile ? (unsigned)roms.graphicsFile->hits : 0u, roms.graphicsFile ? (unsigned)roms.graphicsFile->misses : 0u, roms.graphicsFile ? (unsigned)roms.graphicsFile->failed : 0u,
                    (unsigned)roms.plusGraphicsFile->hits, (unsigned)roms.plusGraphicsFile->misses, (unsigned)roms.plusGraphicsFile->failed,
                    (unsigned)roms.plusSamplesFile->hits, (unsigned)roms.plusSamplesFile->misses, (unsigned)roms.plusSamplesFile->failed, (unsigned)(Mem2Used() >> 10));
            g_quads = 0;
            sumRun = worst = 0;
            over = drawn = skipped = 0;
            g_tConv = g_tGx = g_tWait = 0;
        }
    }
    g_hold = false;
    Log("stopped after %u frames", n);
    { // back to the launcher; the Homebrew Channel only if it is not there
        astropad::Stop(); // (the pad is let go, or the launcher cannot open it again)
        const char *err = BootDol(BootDolPath(), [](u32 sz) -> void * { return ::operator new(sz, std::nothrow); });
        Log("could not return to the launcher: %s", err);
    }
    WaitHome();
    return 0;
}
