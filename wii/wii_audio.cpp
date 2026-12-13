// QSound output: the game's stereo samples (24038 Hz, a frame at a time) to the Wii's audio interface (48 kHz DMA).
// A ring between them: each frame is resampled (linear) into it, and the DMA's blocks are taken from it, silence when
// it has run dry. The resampling speeds up or slows down a little to keep the ring near its level. After the MVC2 port.
#include <gccore.h>
#include <cstdint>
#include <cstring>

namespace {
constexpr int kOut = 48000, kBlock = 512, kBlockBytes = kBlock * 4, kRing = 8192, kTarget = kBlock * 4;
uint8_t g_dma[2][kBlockBytes] __attribute__((aligned(32)));
int16_t g_ring[kRing * 2];
volatile uint32_t g_head, g_tail, g_dry, g_blocks;
int g_cur;
bool g_open;
double g_pos, g_level = -1;
int16_t g_last[2];

void BlockDone() {
    g_cur ^= 1;
    int16_t *out = reinterpret_cast<int16_t *>(g_dma[g_cur]);
    const uint32_t have = g_head - g_tail, n = kBlock;
    g_blocks++;
    if (have < n) g_dry++;
    for (uint32_t i = 0; i < n; i++) {
        if (i < have) {
            const uint32_t at = (g_tail + i) & (kRing - 1);
            out[2 * i] = g_ring[2 * at];
            out[2 * i + 1] = g_ring[2 * at + 1];
        } else {
            out[2 * i] = out[2 * i + 1] = 0;
        }
    }
    g_tail += have < n ? have : n;
    DCFlushRange(out, kBlockBytes);
    AUDIO_InitDMA(reinterpret_cast<u32>(out), kBlockBytes);
}
} // namespace

void AudioOpen() {
    if (g_open) return;
    AUDIO_Init(nullptr);
    AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
    memset(g_dma, 0, sizeof g_dma);
    DCFlushRange(g_dma, sizeof g_dma);
    AUDIO_RegisterDMACallback(BlockDone);
    AUDIO_InitDMA(reinterpret_cast<u32>(g_dma[0]), kBlockBytes);
    AUDIO_StartDMA();
    g_open = true;
}

void AudioClose() { // (before another program is started: the DMA stopped and its callback let go)
    if (!g_open) return;
    AUDIO_RegisterDMACallback(nullptr);
    AUDIO_StopDMA();
    g_open = false;
    g_head = g_tail = 0;
    g_pos = 0;
    g_level = -1;
}

unsigned AudioDry() { return g_dry; }
unsigned AudioBlocks() { return g_blocks; }
unsigned AudioRing() { return g_head - g_tail; }

// n stereo frames at `rate` Hz (interleaved int16)
void AudioPush(const int16_t *in, int n, int rate) {
    if (!g_open || n <= 0) return;
    const uint32_t have = g_head - g_tail;
    if (g_level < 0) g_level = have;
    g_level += (static_cast<double>(have) - g_level) * 0.05;
    // (a gentle correction, at most half a percent: more is heard as the pitch wavering, in the games that keep their
    // own frame rate (The Simpsons, TMNT: 59.185 Hz) and fill the ring unevenly against the Wii's refresh)
    double stretch = (static_cast<double>(kTarget) - g_level) * 0.000005;
    stretch = stretch > 0.005 ? 0.005 : stretch < -0.005 ? -0.005 : stretch;
    const double step = static_cast<double>(rate) / (kOut * (1.0 + stretch));
    if (have + static_cast<uint32_t>(n / step) + 2 >= kRing) return; // far too full: this frame's sound is dropped
    while (g_pos < n) {
        const int i = static_cast<int>(g_pos);
        const double f = g_pos - i;
        const int a0 = i > 0 ? in[2 * (i - 1)] : g_last[0], a1 = i > 0 ? in[2 * (i - 1) + 1] : g_last[1];
        const int b0 = in[2 * i], b1 = in[2 * i + 1];
        const uint32_t at = g_head & (kRing - 1);
        g_ring[2 * at] = static_cast<int16_t>(a0 + static_cast<int>((b0 - a0) * f));
        g_ring[2 * at + 1] = static_cast<int16_t>(a1 + static_cast<int>((b1 - a1) * f));
        g_head++;
        g_pos += step;
    }
    g_pos -= n;
    g_last[0] = in[2 * (n - 1)];
    g_last[1] = in[2 * (n - 1) + 1];
}
