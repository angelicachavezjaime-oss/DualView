// Plays microphone sound through the DSP. Fed by the network thread.
#include "app.h"
#include <string.h>

#define NBUF 8
#define PRIME 2      // start after 80 ms so small network gaps are not heard
#define MOST 5       // never more than 200 ms behind
static bool ready;
static volatile bool muted;
static ndspWaveBuf wave[NBUF];
static int16_t *mem, hold[PRIME][DV_AUDIO_SAMPLES];
static int held;
static volatile u64 last_heard;

bool audio_start(void) {
    if (R_FAILED(ndspInit())) return false; // no DSP firmware dump on this console
    mem = linearAlloc(NBUF * DV_AUDIO_SAMPLES * 2);
    if (!mem) { ndspExit(); return false; }
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, DV_AUDIO_RATE);
    ndspChnSetFormat(0, NDSP_FORMAT_MONO_PCM16);
    float mix[12] = { 1, 1 };
    ndspChnSetMix(0, mix);
    for (int i = 0; i < NBUF; i++) { wave[i].data_vaddr = mem + i * DV_AUDIO_SAMPLES; wave[i].status = NDSP_WBUF_DONE; }
    ready = true;
    return true;
}
void audio_stop(void) {
    if (!ready) return;
    ready = false;
    ndspChnWaveBufClear(0);
    ndspExit();
    linearFree(mem);
}
static void play(const int16_t *pcm) {
    for (int i = 0; i < NBUF; i++) {
        if (wave[i].status != NDSP_WBUF_DONE && wave[i].status != NDSP_WBUF_FREE) continue;
        int16_t *d = mem + i * DV_AUDIO_SAMPLES;
        memcpy(d, pcm, DV_AUDIO_SAMPLES * 2);
        DSP_FlushDataCache(d, DV_AUDIO_SAMPLES * 2);
        memset(&wave[i], 0, sizeof wave[i]);
        wave[i].data_vaddr = d;
        wave[i].nsamples = DV_AUDIO_SAMPLES;
        ndspChnWaveBufAdd(0, &wave[i]);
        return;
    }
}
void audio_packet(void *ctx, const uint8_t *data, uint32_t len) {
    (void)ctx;
    if (!ready) return;
    last_heard = dv_now_ms();
    int queued = 0;
    for (int i = 0; i < NBUF; i++) queued += wave[i].status == NDSP_WBUF_QUEUED || wave[i].status == NDSP_WBUF_PLAYING;
    int16_t pcm[DV_AUDIO_SAMPLES];
    if (muted || queued >= MOST || !dv_adpcm_decode(data, len, pcm)) return;
    if (queued) { play(pcm); return; }
    memcpy(hold[held++], pcm, sizeof pcm);
    if (held == PRIME) { for (int i = 0; i < PRIME; i++) play(hold[i]); held = 0; }
}
void audio_mute(bool on) { muted = on; if (on && ready) ndspChnWaveBufClear(0); }
bool audio_live(void) { return last_heard && dv_now_ms() - last_heard < 600; }
