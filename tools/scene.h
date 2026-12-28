// Draws a fake phone screen into NV12 so the pipeline can be tested without a phone.
#ifndef SCENE_H
#define SCENE_H
#include "../core/dv_core.h"
#include <stdlib.h>
#include <string.h>
typedef struct { int w, h; uint8_t *mem; dv_nv12 img; } scene_t;
static void sc_rect(scene_t *s, int x, int y, int w, int h, int Y, int Cb, int Cr) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
        if (i < 0 || j < 0 || i >= s->w || j >= s->h) continue;
        s->mem[j * s->w + i] = (uint8_t)Y;
        uint8_t *c = s->mem + s->w * s->h + j / 2 * s->w + (i & ~1);
        c[0] = (uint8_t)Cb; c[1] = (uint8_t)Cr;
    }
}
static inline scene_t sc_new(int w, int h) {
    scene_t s = { w, h, malloc((size_t)(w * h * 3 / 2)), { 0 } };
    s.img = (dv_nv12){ s.mem, s.mem + w * h, w, w, w, h, 1, true, false };
    return s;
}
// t = animation step. Red marks the top-left corner, green the top-right.
static inline void sc_draw(scene_t *s, int t) {
    int w = s->w, h = s->h, u = (w < h ? w : h) / 12;
    memset(s->mem, 235, (size_t)(w * h)); memset(s->mem + w * h, 128, (size_t)(w * h / 2));
    sc_rect(s, 0, 0, w, u * 3 / 2, 60, 170, 110);
    sc_rect(s, 0, 0, u * 3 / 2, u * 3 / 2, 76, 85, 255);
    sc_rect(s, w - u * 3 / 2, 0, u * 3 / 2, u * 3 / 2, 150, 44, 21);
    for (int r = 0, y = u * 2; y + u < h; y += u * 3 / 2, r++) {
        sc_rect(s, u / 2, y, u, u, 90 + (r * 37) % 120, 90 + (r * 53) % 90, 100 + (r * 71) % 90);
        for (int k = 0; k < 6; k++) sc_rect(s, u * 2 + k * u * 4 / 3, y + u / 6, u * (3 + (r + k) % 3) / 5, u / 5, 40, 128, 128);
        for (int k = 0; k < 4; k++) sc_rect(s, u * 2 + k * u * 4 / 3, y + u * 3 / 5, u * (3 + (r * k) % 3) / 5, u / 6, 130, 128, 128);
    }
    if (t >= 0) sc_rect(s, (t * u / 4) % (w - u * 2), h / 2, u * 2, u * 2, 120, 60, 200);
}
#endif
