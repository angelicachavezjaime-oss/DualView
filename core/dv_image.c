#include "dv_core.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

int dv_preset_quality(int p) { return p == DV_SMOOTH ? 35 : p == DV_SHARP ? 70 : 50; }

static int even_dim(float v, int max) {
    int i = (int)(v / 2 + 0.5f) * 2;
    return i < 16 ? 16 : i > max ? max : i;
}
static uint16_t place(uint16_t *centre, int size, int crop) {
    float c = *centre / 65535.0f * (float)size, half = (float)crop / 2;
    if (c < half) c = half;
    if (c > (float)size - half) c = (float)size - half;
    *centre = (uint16_t)(c / (float)size * 65535.0f + 0.5f);
    int x = (int)(c - half + 0.5f);
    return (uint16_t)(x < 0 ? 0 : x + crop > size ? size - crop : x);
}

dv_crop dv_view_compute(dv_view *v, int w, int h) {
    dv_crop r;
    int bw = v->mode == DV_SIDEWAYS ? 240 : 400, bh = v->mode == DV_SIDEWAYS ? 720 : 240;
    float sx = (float)bw / (float)w, sy = (float)bh / (float)h, s = sx < sy ? sx : sy;
    if (v->zoom_q8 < 256) v->zoom_q8 = 256;
    if (v->zoom_q8 > 1024) v->zoom_q8 = 1024;
    if (v->mode == DV_FILL) s = sx > sy ? sx : sy;
    if (v->mode == DV_ZOOM) s *= (float)v->zoom_q8 / 256.0f;
    r.out_w = (uint16_t)even_dim((float)w * s, bw);
    r.out_h = (uint16_t)even_dim((float)h * s, bh);
    float cw = (float)r.out_w / s, ch = (float)r.out_h / s;
    r.w = (uint16_t)(cw >= (float)w - 1.5f ? w : (int)(cw + 0.5f));
    r.h = (uint16_t)(ch >= (float)h - 1.5f ? h : (int)(ch + 0.5f));
    r.x = place(&v->cx, w, r.w);
    r.y = place(&v->cy, h, r.h);
    return r;
}

dv_crop dv_overview_compute(int w, int h) {
    float s = (float)DV_OVERVIEW_MAX / (float)(w > h ? w : h);
    dv_crop r = { 0, 0, (uint16_t)w, (uint16_t)h,
                  (uint16_t)even_dim((float)w * s, DV_OVERVIEW_MAX), (uint16_t)even_dim((float)h * s, DV_OVERVIEW_MAX) };
    return r;
}

void dv_oriented_size(const dv_nv12 *s, int *w, int *h) {
    bool swap = s->orientation >= 5;
    *w = swap ? s->h : s->w; *h = swap ? s->w : s->h;
}

// ---- resampling: area average when shrinking a lot, triangle otherwise
#define MAX_TAPS 64
typedef struct { int start, n; int16_t w[MAX_TAPS]; } taps_t;

static void make_taps(taps_t *t, int dst, float from, float span, int limit) {
    float scale = span / (float)dst;
    float radius = scale >= 2 ? scale / 2 : scale > 1 ? scale : 1;
    bool box = scale >= 2;
    for (int i = 0; i < dst; i++) {
        float c = from + ((float)i + 0.5f) * scale, wf[MAX_TAPS], sum = 0;
        int a = (int)floorf(c - radius), b = (int)ceilf(c + radius);
        if (b - a > MAX_TAPS) { a = (int)c - MAX_TAPS / 2; b = a + MAX_TAPS; }
        if (a < 0) a = 0;
        if (b > limit) b = limit;
        int n = b - a;
        if (n < 1) { a = a >= limit ? limit - 1 : a; n = 1; }
        for (int k = 0; k < n; k++) {
            float w;
            if (box) {
                float l = fmaxf((float)(a + k), c - radius), r = fminf((float)(a + k + 1), c + radius);
                w = r > l ? r - l : 0;
            } else {
                w = 1 - fabsf((float)(a + k) + 0.5f - c) / radius;
                if (w < 0) w = 0;
            }
            wf[k] = w; sum += w;
        }
        if (sum <= 0) { wf[0] = sum = 1; for (int k = 1; k < n; k++) wf[k] = 0; }
        int total = 0, big = 0;
        for (int k = 0; k < n; k++) {
            t[i].w[k] = (int16_t)lrintf(wf[k] / sum * 16384);
            total += t[i].w[k];
            if (t[i].w[k] > t[i].w[big]) big = k;
        }
        t[i].w[big] = (int16_t)(t[i].w[big] + 16384 - total);
        t[i].start = a; t[i].n = n;
    }
}

typedef struct { float x, y, w, h; } rect_t;
// step 1 = luma, step 2 = one channel of interleaved chroma. tmp: rows * dw bytes.
static void scale_plane(const uint8_t *src, int stride, int step, int sw, int sh, rect_t r,
                        uint8_t *dst, int dw, int dh, taps_t *tx, taps_t *ty, uint8_t *tmp, int32_t *acc) {
    make_taps(tx, dw, r.x, r.w, sw);
    make_taps(ty, dh, r.y, r.h, sh);
    int first = ty[0].start, last = ty[dh - 1].start + ty[dh - 1].n;
    for (int y = first; y < last; y++) {
        const uint8_t *s = src + (size_t)y * (size_t)stride;
        uint8_t *d = tmp + (size_t)(y - first) * (size_t)dw;
        for (int x = 0; x < dw; x++) {
            const uint8_t *p = s + tx[x].start * step;
            const int16_t *w = tx[x].w;
            int sum = 8192, n = tx[x].n;
            for (int k = 0; k < n; k++) sum += p[k * step] * w[k];
            d[x] = (uint8_t)(sum >> 14);
        }
    }
    for (int y = 0; y < dh; y++) {
        for (int x = 0; x < dw; x++) acc[x] = 8192;
        for (int k = 0; k < ty[y].n; k++) {
            const uint8_t *s = tmp + (size_t)(ty[y].start + k - first) * (size_t)dw;
            int w = ty[y].w[k];
            for (int x = 0; x < dw; x++) acc[x] += s[x] * w;
        }
        for (int x = 0; x < dw; x++) dst[y * dw + x] = (uint8_t)(acc[x] >> 14);
    }
}

static void rotate_plane(const uint8_t *s, int sw, int sh, int o, uint8_t *d) {
    if (o == 3) { for (int i = 0, n = sw * sh; i < n; i++) d[i] = s[n - 1 - i]; return; }
    int dw = sh, dh = sw;
    for (int v = 0; v < dh; v++) for (int u = 0; u < dw; u++)
        d[v * dw + u] = o == 6 ? s[(sh - 1 - u) * sw + v] : s[u * sw + (sw - 1 - v)];
}

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

bool dv_render(const dv_nv12 *s, const dv_crop *c, dv_yuv *out, dv_work *wk) {
    int ow, oh, o = s->orientation, dw = c->out_w, dh = c->out_h;
    dv_oriented_size(s, &ow, &oh);
    if (!s->y || !s->uv || s->w < 16 || s->h < 16 || c->x + c->w > ow || c->y + c->h > oh ||
        !c->w || !c->h || dw < 2 || dh < 2 || (dw | dh) & 1 || dw > 1024 || dh > 1024) return false;
    rect_t r = { c->x, c->y, c->w, c->h };          // -> buffer coordinates
    if (o == 3) { r.x = (float)(ow - c->x - c->w); r.y = (float)(oh - c->y - c->h); }
    else if (o == 6) { r.x = c->y; r.y = (float)(ow - c->x - c->w); r.w = c->h; r.h = c->w; }
    else if (o == 8) { r.x = (float)(oh - c->y - c->h); r.y = c->x; r.w = c->h; r.h = c->w; }
    else o = 1;
    int bw = o >= 5 ? dh : dw, bh = o >= 5 ? dw : dh; // size before rotation
    size_t tap = (size_t)(bw > bh ? bw : bh) * sizeof(taps_t), acc = (size_t)bw * 4 + 8;
    size_t tmp = ((size_t)r.h + 2 * MAX_TAPS + 8) * (size_t)bw, img = (size_t)dw * (size_t)dh;
    size_t need = tap * 2 + acc + tmp + img * 3;
    if (wk->cap < need) {
        uint8_t *m = realloc(wk->mem, need);
        if (!m) return false;
        wk->mem = m; wk->cap = need;
    }
    taps_t *tx = (taps_t *)(void *)wk->mem, *ty = (taps_t *)(void *)(wk->mem + tap);
    int32_t *ac = (int32_t *)(void *)(wk->mem + tap * 2);
    uint8_t *tm = wk->mem + tap * 2 + acc, *ro = tm + tmp, *im = ro + img;
    out->w = dw; out->h = dh; out->y = im; out->cb = im + img; out->cr = out->cb + img / 4;
    rect_t rc = { r.x / 2, r.y / 2, r.w / 2, r.h / 2 };
    uint8_t *dst[3] = { out->y, out->cb, out->cr };
    for (int p = 0; p < 3; p++) {
        int pw = p ? bw / 2 : bw, ph = p ? bh / 2 : bh;
        uint8_t *t = o == 1 ? dst[p] : ro;
        if (p == 0) scale_plane(s->y, s->y_stride, 1, s->w, s->h, r, t, pw, ph, tx, ty, tm, ac);
        else scale_plane(s->uv + p - 1, s->uv_stride, 2, s->w / 2, s->h / 2, rc, t, pw, ph, tx, ty, tm, ac);
        if (o != 1) rotate_plane(ro, pw, ph, o, dst[p]);
    }
    // to full-range BT.601, which is what JPEG means by YCbCr
    if (!s->full_range) {
        for (size_t i = 0; i < img; i++) out->y[i] = clamp8(((out->y[i] - 16) * 298 + 128) >> 8);
        for (size_t i = 0; i < img / 2; i++) out->cb[i] = clamp8(128 + (((out->cb[i] - 128) * 291 + 128) >> 8));
    }
    if (s->bt709) for (int y = 0; y < dh; y += 2) for (int x = 0; x < dw; x += 2) {
        int i = y / 2 * (dw / 2) + x / 2, b = out->cb[i] - 128, q = out->cr[i] - 128;
        int dy = (b * 6657 + q * 12850 + 32768) >> 16;
        uint8_t *l = out->y + y * dw + x;
        l[0] = clamp8(l[0] + dy); l[1] = clamp8(l[1] + dy);
        l[dw] = clamp8(l[dw] + dy); l[dw + 1] = clamp8(l[dw + 1] + dy);
        out->cb[i] = clamp8(128 + ((b * 64871 - q * 7252 + 32768) >> 16));
        out->cr[i] = clamp8(128 + ((q * 64448 - b * 4748 + 32768) >> 16));
    }
    return true;
}

// ---- baseline JPEG encoder (ITU T.81 with the Annex K tables)
static const uint8_t zigzag[64] = { 0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
static const uint8_t qluma[64] = { 16,11,10,16,24,40,51,61,12,12,14,19,26,58,60,55,14,13,16,24,40,57,69,56,14,17,22,29,51,87,80,62,
    18,22,37,56,68,109,103,77,24,35,55,64,81,104,113,92,49,64,78,87,103,121,120,101,72,92,95,98,112,100,103,99 };
static const uint8_t qchroma[64] = { 17,18,24,47,99,99,99,99,18,21,26,66,99,99,99,99,24,26,56,99,99,99,99,99,47,66,99,99,99,99,99,99,
    99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99 };
static const uint8_t dc_l[28] = { 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0, 0,1,2,3,4,5,6,7,8,9,10,11 };
static const uint8_t dc_c[28] = { 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0, 0,1,2,3,4,5,6,7,8,9,10,11 };
static const uint8_t ac_l[178] = { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d,
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,
    0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,
    0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,
    0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa };
static const uint8_t ac_c[178] = { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77,
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,
    0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
    0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,
    0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,
    0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
    0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa };

typedef struct { uint16_t code[256]; uint8_t len[256]; } huff_t;
typedef struct { uint8_t *p, *end; uint32_t bits; int n; bool full; } bw_t;
static void make_huff(huff_t *h, const uint8_t *t) {
    unsigned code = 0, k = 16;
    memset(h, 0, sizeof *h);
    for (int l = 1; l <= 16; l++, code <<= 1)
        for (int i = 0; i < t[l - 1]; i++, k++) { h->code[t[k]] = (uint16_t)code++; h->len[t[k]] = (uint8_t)l; }
}
static void put(bw_t *b, uint32_t v, int n) {
    b->bits = b->bits << n | (v & ((1u << n) - 1)); b->n += n;
    while (b->n >= 8) {
        uint8_t c = (uint8_t)(b->bits >> (b->n - 8));
        if (b->end - b->p < 2) { b->full = true; b->n = 0; return; }
        *b->p++ = c;
        if (c == 0xFF) *b->p++ = 0;
        b->n -= 8;
    }
}
static void fdct1(float *d, int s) {
    float t0 = d[0] + d[7*s], t7 = d[0] - d[7*s], t1 = d[s] + d[6*s], t6 = d[s] - d[6*s];
    float t2 = d[2*s] + d[5*s], t5 = d[2*s] - d[5*s], t3 = d[3*s] + d[4*s], t4 = d[3*s] - d[4*s];
    float a = t0 + t3, e = t0 - t3, b = t1 + t2, c = t1 - t2, z1 = (c + e) * 0.707106781f;
    d[0] = a + b; d[4*s] = a - b; d[2*s] = e + z1; d[6*s] = e - z1;
    a = t4 + t5; b = t5 + t6; c = t6 + t7;
    float z5 = (a - c) * 0.382683433f, z2 = 0.541196100f * a + z5, z4 = 1.306562965f * c + z5, z3 = b * 0.707106781f;
    float z11 = t7 + z3, z13 = t7 - z3;
    d[5*s] = z13 + z2; d[3*s] = z13 - z2; d[s] = z11 + z4; d[7*s] = z11 - z4;
}
static int size_of(int v) { int n = 0; if (v < 0) v = -v; while (v) { n++; v >>= 1; } return n; }
static void block(bw_t *b, const uint8_t *px, int stride, int w, int h, int bx, int by,
                  const float *q, const huff_t *dc, const huff_t *ac, int *pred) {
    float d[64]; int z[64];
    for (int y = 0; y < 8; y++) {
        const uint8_t *r = px + (by + y < h ? by + y : h - 1) * stride;
        for (int x = 0; x < 8; x++) d[y * 8 + x] = (float)r[bx + x < w ? bx + x : w - 1] - 128.0f;
    }
    for (int i = 0; i < 8; i++) fdct1(d + i * 8, 1);
    for (int i = 0; i < 8; i++) fdct1(d + i, 8);
    for (int i = 0; i < 64; i++) { float v = d[zigzag[i]] * q[zigzag[i]]; z[i] = (int)(v < 0 ? v - 0.5f : v + 0.5f); }
    int diff = z[0] - *pred, n = size_of(diff);
    *pred = z[0];
    put(b, dc->code[n], dc->len[n]);
    if (n) put(b, (uint32_t)(diff < 0 ? diff - 1 : diff), n);
    int last = 63, run = 0;
    while (last && !z[last]) last--;
    for (int i = 1; i <= last; i++) {
        if (!z[i]) { run++; continue; }
        for (; run > 15; run -= 16) put(b, ac->code[0xF0], ac->len[0xF0]);
        n = size_of(z[i]);
        put(b, ac->code[run << 4 | n], ac->len[run << 4 | n]);
        put(b, (uint32_t)(z[i] < 0 ? z[i] - 1 : z[i]), n);
        run = 0;
    }
    if (last < 63) put(b, ac->code[0], ac->len[0]);
}

size_t dv_jpeg_encode(const dv_yuv *im, int quality, uint8_t *out, size_t cap) {
    static const float aan[8] = { 1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f };
    huff_t hd[2], ha[2];
    uint8_t qt[2][64], *p = out;
    float fq[2][64];
    if (cap < 700) return 0;
    quality = quality < 1 ? 1 : quality > 100 ? 100 : quality;
    int sc = quality < 50 ? 5000 / quality : 200 - quality * 2;
    for (int t = 0; t < 2; t++) for (int i = 0; i < 64; i++) {
        int v = ((t ? qchroma : qluma)[i] * sc + 50) / 100;
        qt[t][i] = (uint8_t)(v < 1 ? 1 : v > 255 ? 255 : v);
        fq[t][i] = 1.0f / ((float)qt[t][i] * aan[i >> 3] * aan[i & 7] * 8.0f);
    }
    make_huff(&hd[0], dc_l); make_huff(&hd[1], dc_c); make_huff(&ha[0], ac_l); make_huff(&ha[1], ac_c);
    *p++ = 0xFF; *p++ = 0xD8;
    static const uint8_t jfif[18] = { 0xFF,0xE0,0,16,'J','F','I','F',0,1,1,0,0,1,0,1,0,0 };
    memcpy(p, jfif, 18); p += 18;
    for (int t = 0; t < 2; t++) {
        *p++ = 0xFF; *p++ = 0xDB; *p++ = 0; *p++ = 67; *p++ = (uint8_t)t;
        for (int i = 0; i < 64; i++) *p++ = qt[t][zigzag[i]];
    }
    const uint8_t sof[19] = { 0xFF,0xC0,0,17,8,(uint8_t)(im->h >> 8),(uint8_t)im->h,(uint8_t)(im->w >> 8),(uint8_t)im->w,
                              3, 1,0x22,0, 2,0x11,1, 3,0x11,1 };
    memcpy(p, sof, 19); p += 19;
    const struct { uint8_t id; const uint8_t *t; int n; } ht[4] = { {0,dc_l,28},{0x10,ac_l,178},{1,dc_c,28},{0x11,ac_c,178} };
    for (int i = 0; i < 4; i++) {
        *p++ = 0xFF; *p++ = 0xC4; *p++ = 0; *p++ = (uint8_t)(ht[i].n + 3); *p++ = ht[i].id;
        memcpy(p, ht[i].t, (size_t)ht[i].n); p += ht[i].n;
    }
    static const uint8_t sos[14] = { 0xFF,0xDA,0,12,3,1,0,2,0x11,3,0x11,0,63,0 };
    memcpy(p, sos, 14); p += 14;
    bw_t b = { p, out + cap - 4, 0, 0, false };
    int pred[3] = { 0, 0, 0 }, cw = im->w / 2, ch = im->h / 2;
    for (int y = 0; y < im->h && !b.full; y += 16) for (int x = 0; x < im->w; x += 16) {
        for (int k = 0; k < 4; k++)
            block(&b, im->y, im->w, im->w, im->h, x + (k & 1) * 8, y + (k >> 1) * 8, fq[0], &hd[0], &ha[0], &pred[0]);
        block(&b, im->cb, cw, cw, ch, x / 2, y / 2, fq[1], &hd[1], &ha[1], &pred[1]);
        block(&b, im->cr, cw, cw, ch, x / 2, y / 2, fq[1], &hd[1], &ha[1], &pred[2]);
    }
    put(&b, 0x7F, 7);
    if (b.full) return 0;
    *b.p++ = 0xFF; *b.p++ = 0xD9;
    return (size_t)(b.p - out);
}

// ---- rate control: quality first, then frame rate
void dv_rate_init(dv_rate *r, int preset, int fps_max) {
    r->q_max = r->quality = dv_preset_quality(preset);
    r->q_min = r->q_max - 20;
    r->fps_max = r->fps = fps_max;
    r->since = 0; r->avg_ms = 0;
}
void dv_rate_ack(dv_rate *r, int ms) {
    r->avg_ms = r->avg_ms <= 0 ? (float)ms : r->avg_ms * 0.8f + (float)ms * 0.2f;
    r->since++;
    if (r->avg_ms > 150 && r->since >= 6) {
        if (r->quality > r->q_min) r->quality = r->quality - 5 < r->q_min ? r->q_min : r->quality - 5;
        else if (r->fps > 8) r->fps = r->fps * 4 / 5 < 8 ? 8 : r->fps * 4 / 5;
        r->since = 0;
    } else if (r->avg_ms < 100 && r->since >= 15) {
        if (r->fps < r->fps_max) r->fps = r->fps + 3 > r->fps_max ? r->fps_max : r->fps + 3;
        else if (r->quality < r->q_max) r->quality = r->quality + 3 > r->q_max ? r->q_max : r->quality + 3;
        r->since = 0;
    }
}
