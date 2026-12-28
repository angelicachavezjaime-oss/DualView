// Microphone sound: any PCM in, 16 kHz mono IMA ADPCM packets out (8 KB/s).
#include "dv_core.h"
#include <math.h>
#include <string.h>

static float sample_at(const dv_pcm *p, size_t i) {
    const uint8_t *b = p->data + i * (size_t)(p->bits / 8);
    if (p->bits == 16) {
        int16_t v = p->big_endian ? (int16_t)(b[0] << 8 | b[1]) : (int16_t)(b[1] << 8 | b[0]);
        return v;
    }
    uint32_t u = p->big_endian ? (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3] : dv_get32(b);
    if (!p->is_float) return (float)(int32_t)u / 65536.0f;
    float f;
    memcpy(&f, &u, 4);
    return isfinite(f) ? f * 32767.0f : 0;
}

// Averages over each output step, which also filters out what 16 kHz cannot carry.
size_t dv_resample(dv_resampler *s, const dv_pcm *p, int16_t *out, size_t cap) {
    if (!p->data || p->rate < 4000 || p->rate > 192000 || p->channels < 1 || p->channels > 8 ||
        (p->bits != 16 && p->bits != 32) || (p->is_float && p->bits != 32)) return 0;
    if (s->rate != p->rate) { memset(s, 0, sizeof *s); s->rate = p->rate; }
    float step = (float)p->rate / DV_AUDIO_RATE;
    size_t frames = p->bytes / (size_t)(p->bits / 8 * p->channels), n = 0;
    for (size_t i = 0; i < frames; i++) {
        float x = 0, left = 1;
        for (int c = 0; c < p->channels; c++) x += sample_at(p, i * (size_t)p->channels + (size_t)c);
        x /= (float)p->channels;
        while (left > 0) {
            float need = step - s->weight;
            if (need > left) { s->sum += x * left; s->weight += left; break; }
            float v = (s->sum + x * need) / step;
            if (n < cap) out[n++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            left -= need; s->sum = 0; s->weight = 0;
        }
    }
    return n;
}

static const int16_t steps[89] = { 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,
    190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,
    3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
static const int8_t shifts[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
static void advance(int *pred, int *index, int code) {
    int st = steps[*index], d = st >> 3;
    if (code & 4) d += st;
    if (code & 2) d += st >> 1;
    if (code & 1) d += st >> 2;
    *pred += code & 8 ? -d : d;
    *pred = *pred > 32767 ? 32767 : *pred < -32768 ? -32768 : *pred;
    *index += shifts[code & 7];
    *index = *index < 0 ? 0 : *index > 88 ? 88 : *index;
}
void dv_adpcm_encode(dv_adpcm *s, const int16_t in[DV_AUDIO_SAMPLES], uint8_t out[DV_AUDIO_SIZE]) {
    dv_put16(out, (uint16_t)(int16_t)s->pred); out[2] = (uint8_t)s->index; out[3] = 0;
    for (int i = 0; i < DV_AUDIO_SAMPLES; i++) {
        int d = in[i] - s->pred, st = steps[s->index], code = 0;
        if (d < 0) { code = 8; d = -d; }
        if (d >= st) { code |= 4; d -= st; }
        if (d >= st >> 1) { code |= 2; d -= st >> 1; }
        if (d >= st >> 2) code |= 1;
        advance(&s->pred, &s->index, code);
        if (i & 1) out[4 + i / 2] |= (uint8_t)(code << 4); else out[4 + i / 2] = (uint8_t)code;
    }
}
bool dv_adpcm_decode(const uint8_t *in, uint32_t len, int16_t out[DV_AUDIO_SAMPLES]) { // each packet stands alone
    if (len != DV_AUDIO_SIZE || in[2] > 88) return false;
    int pred = (int16_t)dv_get16(in), index = in[2];
    for (int i = 0; i < DV_AUDIO_SAMPLES; i++) {
        advance(&pred, &index, in[4 + i / 2] >> (i & 1 ? 4 : 0) & 15);
        out[i] = (int16_t)pred;
    }
    return true;
}
