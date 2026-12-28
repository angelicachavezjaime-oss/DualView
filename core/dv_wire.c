// Platform-free protocol code: wire format, status texts and key exchange.
// Also compiled to WebAssembly for the website.
#include "dv_core.h"
#include "vendor/monocypher.h"
#include <string.h>

void dv_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void dv_put32(uint8_t *p, uint32_t v) { dv_put16(p, (uint16_t)v); dv_put16(p + 2, (uint16_t)(v >> 16)); }
uint16_t dv_get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t dv_get32(const uint8_t *p) { return dv_get16(p) | (uint32_t)dv_get16(p + 2) << 16; }

void dv_copy_name(char out[DV_NAME_SIZE], const char *in) {
    size_t n = 0;
    memset(out, 0, DV_NAME_SIZE);
    while (n < DV_NAME_SIZE - 1 && in[n]) n++;
    if (in[n]) while (n && ((uint8_t)in[n] & 0xC0) == 0x80) n--;
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)in[i] < 32 || in[i] == 127 ? ' ' : in[i];
}

const char *dv_status_text(dv_status s) {
    switch (s) {
    case DV_OK: case DV_APPROVED: case DV_PAIRED_OK: return "Connected.";
    case DV_PENDING: return "Waiting for approval on the 3DS.";
    case DV_E_WRONG_CODE: return "That code is not right.";
    case DV_E_LOCKED: return "Too many wrong codes. Pairing is locked for a minute.";
    case DV_E_DENIED: return "The request was turned down on the 3DS.";
    case DV_E_NOT_PAIRED: return "This 3DS does not remember this device.";
    case DV_E_BUSY: return "The 3DS is busy with another device.";
    case DV_E_APPROVAL_TIMEOUT: return "Nobody approved the request in time.";
    case DV_E_VERSION: return "The two apps are different versions.";
    case DV_E_PROTOCOL: return "The connection sent data DualView did not understand.";
    case DV_E_LOST: return "The Wi-Fi connection was lost.";
    case DV_E_UNREACHABLE: return "The 3DS could not be found on this network.";
    case DV_E_USER_STOPPED: return "Sharing was stopped on the other device.";
    case DV_E_VIEWER_STOPPED: return "Viewing was stopped on the 3DS.";
    default: return "Something went wrong inside DualView.";
    }
}

const char *dv_status_fix(dv_status s) {
    switch (s) {
    case DV_OK: case DV_APPROVED: case DV_PAIRED_OK: return "";
    case DV_PENDING: return "Press A on the 3DS to allow it.";
    case DV_E_WRONG_CODE: return "Check the 6 digits on the 3DS and try again.";
    case DV_E_LOCKED: return "Wait a minute, then use the new code shown on the 3DS.";
    case DV_E_DENIED: return "Start sharing again and press A on the 3DS.";
    case DV_E_NOT_PAIRED: return "Pair again with the code or QR code on the 3DS.";
    case DV_E_BUSY: return "Press START on the 3DS to end the other session, then retry.";
    case DV_E_APPROVAL_TIMEOUT: return "Start sharing again and press A within a minute.";
    case DV_E_VERSION: return "Install the same DualView release on both devices.";
    case DV_E_PROTOCOL: return "Restart DualView on both devices.";
    case DV_E_LOST: return "Move closer to the router, then start sharing again.";
    case DV_E_UNREACHABLE: return "Check that both use the same Wi-Fi, the address matches, and Local Network is allowed in iOS Settings.";
    case DV_E_USER_STOPPED: return "Start sharing again when you are ready.";
    case DV_E_VIEWER_STOPPED: return "Start sharing again to reconnect.";
    default: return "Restart DualView on both devices.";
    }
}

void dv_header_write(uint8_t o[DV_HEADER_SIZE], const dv_header *h) {
    dv_put32(o, DV_MAGIC);
    o[4] = h->version; o[5] = h->type;
    dv_put16(o + 6, h->flags);
    dv_put32(o + 8, h->seq);
    dv_put32(o + 12, h->timestamp);
    dv_put32(o + 16, h->length);
}

dv_status dv_header_read(dv_header *h, const uint8_t in[DV_HEADER_SIZE]) {
    if (dv_get32(in) != DV_MAGIC) return DV_E_PROTOCOL;
    h->version = in[4]; h->type = in[5];
    h->flags = dv_get16(in + 6);
    h->seq = dv_get32(in + 8);
    h->timestamp = dv_get32(in + 12);
    h->length = dv_get32(in + 16);
    if (h->version != DV_VERSION) return DV_E_VERSION;
    if (h->type == 0 || h->type >= DV_TYPE_END) return DV_E_PROTOCOL;
    if (h->length > (uint32_t)(h->type == DV_FRAME ? DV_MAX_FRAME : h->type == DV_AUDIO ? DV_MAX_AUDIO : DV_MAX_SMALL)) return DV_E_PROTOCOL;
    return DV_OK;
}

// ---- key exchange
void dv_wipe(void *p, size_t n) { crypto_wipe(p, n); }
bool dv_equal32(const uint8_t a[32], const uint8_t b[32]) { return crypto_verify32(a, b) == 0; }

bool dv_kx_start(dv_kx *kx, int mode, const uint8_t *secret, size_t len) {
    static const char dsi[] = "DualView-v1 generator";
    uint8_t h[64], gen[32], m = (uint8_t)mode, l = (uint8_t)len;
    if (len > 64 || !dv_random(kx->secret, 32)) return false;
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, 64);
    crypto_blake2b_update(&c, (const uint8_t *)dsi, sizeof dsi);
    crypto_blake2b_update(&c, &m, 1);
    crypto_blake2b_update(&c, &l, 1);
    crypto_blake2b_update(&c, secret, len);
    crypto_blake2b_final(&c, h);
    crypto_elligator_map(gen, h);
    crypto_x25519(kx->pub, kx->secret, gen);
    crypto_wipe(h, sizeof h); crypto_wipe(gen, sizeof gen);
    return true;
}

bool dv_kx_finish(dv_kx *kx, const uint8_t peer[32], const uint8_t hc[DV_HELLO_C_SIZE],
                  const uint8_t hs[DV_HELLO_S_SIZE], dv_keys *out) {
    static const char dsi[] = "DualView-v1 session";
    uint8_t shared[32], isk[64];
    const uint8_t zero[32] = {0};
    crypto_x25519(shared, kx->secret, peer);
    crypto_wipe(kx->secret, 32);
    if (dv_equal32(shared, zero)) return false; // low-order point
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, 64);
    crypto_blake2b_update(&c, (const uint8_t *)dsi, sizeof dsi);
    crypto_blake2b_update(&c, shared, 32);
    crypto_blake2b_update(&c, hc, DV_HELLO_C_SIZE); // both carry the public shares
    crypto_blake2b_update(&c, hs, DV_HELLO_S_SIZE);
    crypto_blake2b_final(&c, isk);
    uint8_t *dst[4] = { out->c2s, out->s2c, out->mac_c, out->mac_s };
    for (uint8_t i = 0; i < 4; i++) crypto_blake2b_keyed(dst[i], 32, isk, 64, &i, 1);
    crypto_wipe(shared, sizeof shared); crypto_wipe(isk, sizeof isk);
    return true;
}

// ---- frame metadata
void dv_meta_write(uint8_t o[DV_FRAME_META], const dv_frame_meta *m) {
    const uint16_t v[8] = { m->src_w, m->src_h, m->crop.x, m->crop.y, m->crop.w, m->crop.h, m->crop.out_w, m->crop.out_h };
    dv_put32(o, m->id);
    for (int i = 0; i < 8; i++) dv_put16(o + 4 + i * 2, v[i]);
    o[20] = m->mode; o[21] = m->overview; o[22] = m->quality; o[23] = m->fps;
    dv_put16(o + 24, m->latency_ms);
    dv_put16(o + 26, 0);
}
bool dv_meta_read(dv_frame_meta *m, const uint8_t *p, uint32_t len) {
    if (len < DV_FRAME_META + 4) return false;
    m->id = dv_get32(p);
    m->src_w = dv_get16(p + 4);  m->src_h = dv_get16(p + 6);
    m->crop.x = dv_get16(p + 8); m->crop.y = dv_get16(p + 10);
    m->crop.w = dv_get16(p + 12); m->crop.h = dv_get16(p + 14);
    m->crop.out_w = dv_get16(p + 16); m->crop.out_h = dv_get16(p + 18);
    m->mode = p[20]; m->overview = p[21]; m->quality = p[22]; m->fps = p[23];
    m->latency_ms = dv_get16(p + 24);
    if (!m->src_w || !m->src_h || !m->crop.w || !m->crop.h || !m->crop.out_w || !m->crop.out_h) return false;
    if (m->crop.x + m->crop.w > m->src_w || m->crop.y + m->crop.h > m->src_h) return false;
    if (m->mode >= DV_MODE_END || m->overview > 1) return false;
    if (m->overview) return m->crop.out_w <= DV_OVERVIEW_MAX && m->crop.out_h <= DV_OVERVIEW_MAX;
    return m->mode == DV_SIDEWAYS ? m->crop.out_w <= 240 && m->crop.out_h <= 720
                                  : m->crop.out_w <= 400 && m->crop.out_h <= 240;
}
