// The parts of the DualView protocol a browser cannot do by itself: the pairing
// exchange, message encryption and the shared view maths.
#include "../../core/dv_core.h"
#include "../../core/vendor/monocypher.h"
#include <string.h>
#define OUT(name) __attribute__((export_name(#name)))
__attribute__((import_module("env"), import_name("random"))) void js_random(void *p, size_t n);
bool dv_random(void *p, size_t n) { js_random(p, n); return true; }

void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
void *memmove(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; if (a < b) while (n--) *a++ = *b++; else while (n--) a[n] = b[n]; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
int memcmp(const void *x, const void *y, size_t n) { const uint8_t *a = x, *b = y; for (; n--; a++, b++) if (*a != *b) return *a - *b; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

static uint8_t io[DV_HEADER_SIZE + DV_MAX_FRAME];   // one message, header first
static uint8_t arg[1024];
static dv_kx kx; static dv_keys keys; static bool sealed;
static uint32_t tx, rx;
OUT(io) uint8_t *w_io(void) { return io; }
OUT(arg) uint8_t *w_arg(void) { return arg; }
OUT(reset) void w_reset(void) { sealed = false; tx = rx = 0; }
// arg: secret in, public share out
OUT(kx_start) int w_kx_start(int mode, uint32_t len) { if (!dv_kx_start(&kx, mode, arg, len)) return 0; memcpy(arg, kx.pub, 32); return 1; }
// arg: sender HELLO then 3DS HELLO in, our proof out
OUT(kx_finish) int w_kx_finish(void) {
    if (!dv_kx_finish(&kx, arg + DV_HELLO_C_SIZE + 36, arg, arg + DV_HELLO_C_SIZE, &keys)) return 0;
    memcpy(arg, keys.mac_c, 32);
    return 1;
}
OUT(check) int w_check(void) { bool ok = dv_equal32(arg, keys.mac_s); if (ok) sealed = true; return ok; } // arg: the 3DS's proof
// Payload at io+20. Returns the whole message length.
OUT(seal) uint32_t w_seal(int type, int flags, uint32_t ts, uint32_t len) {
    dv_header h = { DV_VERSION, (uint8_t)type, (uint16_t)(flags | (sealed ? DV_FLAG_SEALED : 0)), tx, ts, len + (sealed ? DV_TAG_SIZE : 0) };
    if (DV_HEADER_SIZE + h.length > sizeof io) return 0;
    dv_header_write(io, &h);
    if (sealed) {
        uint8_t n[24] = { 0 };
        dv_put32(n, tx);
        crypto_aead_lock(io + 20, io + 20 + len, keys.c2s, n, io, 20, io + 20, len);
    }
    tx++;
    return DV_HEADER_SIZE + h.length;
}
OUT(peek) int w_peek(void) { dv_header h; int e = dv_header_read(&h, io); return e ? -e : (int)h.length; } // header at io
OUT(open) int w_open(void) { // whole message at io, returns the plaintext length
    dv_header h;
    if (dv_header_read(&h, io) || h.seq != rx || !!(h.flags & DV_FLAG_SEALED) != sealed) return -1;
    rx++;
    if (!sealed) return (int)h.length;
    if (h.length < DV_TAG_SIZE) return -1;
    uint8_t n[24] = { 0 };
    dv_put32(n, h.seq);
    uint32_t len = h.length - DV_TAG_SIZE;
    return crypto_aead_unlock(io + 20, io + 20 + len, keys.s2c, n, io, 20, io + 20, len) ? -1 : (int)len;
}
OUT(view) void w_view(int mode, int zoom, int cx, int cy, int w, int h, int overview) { // six u16 to arg
    dv_view v = { (uint8_t)mode, 0, (uint16_t)zoom, (uint16_t)cx, (uint16_t)cy };
    dv_crop c = overview ? dv_overview_compute(w, h) : dv_view_compute(&v, w, h);
    memcpy(arg, &c, sizeof c);
}
OUT(text) const char *w_text(int s) { return dv_status_text((dv_status)s); }
OUT(fix) const char *w_fix(int s) { return dv_status_fix((dv_status)s); }
