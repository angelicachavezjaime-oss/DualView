// View maths, shared by every sender and viewer. Platform-free.
#include "dv_core.h"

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
