#include "app.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../../core/vendor/qrcodegen.h"

#define BG     C2D_Color32(0x15, 0x1A, 0x22, 255)
#define PANEL  C2D_Color32(0x23, 0x2B, 0x37, 255)
#define INK    C2D_Color32(0xF3, 0xF5, 0xF8, 255)
#define MUTED  C2D_Color32(0xA4, 0xB1, 0xC0, 255)
#define ACCENT C2D_Color32(0xFF, 0xC8, 0x57, 255)
#define TEAL   C2D_Color32(0x4F, 0xD1, 0xC5, 255)
#define WARN   C2D_Color32(0xFF, 0x8A, 0x70, 255)
#define DARK   C2D_Color32(0x15, 0x1A, 0x22, 255)

static C2D_TextBuf tb;
void ui_init(void) { tb = C2D_TextBufNew(2048); }
void ui_exit(void) { C2D_TextBufDelete(tb); }

static float text(float x, float y, float s, u32 col, u32 align, float wrap, const char *str) {
    C2D_Text t;
    float h = 0;
    C2D_TextParse(&t, tb, str);
    C2D_TextOptimize(&t);
    if (wrap > 0) C2D_DrawText(&t, C2D_WithColor | C2D_WordWrap | align, x, y, 0.5f, s, s, col, wrap);
    else C2D_DrawText(&t, C2D_WithColor | align, x, y, 0.5f, s, s, col);
    C2D_TextGetDimensions(&t, s, s, NULL, &h);
    return h;
}
static void rect(float x, float y, float w, float h, u32 c) { C2D_DrawRectSolid(x, y, 0.4f, w, h, c); }

static void qr(float x, float y, float box, const char *s) {
    static uint8_t q[qrcodegen_BUFFER_LEN_FOR_VERSION(6)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
    static char cached[160];
    static bool ok;
    if (strcmp(cached, s)) {
        ok = qrcodegen_encodeText(s, tmp, q, qrcodegen_Ecc_LOW, 1, 6, qrcodegen_Mask_AUTO, true);
        snprintf(cached, sizeof cached, "%s", s);
    }
    if (!ok) return;
    int n = qrcodegen_getSize(q), px = (int)box / (n + 6); // keeps a light border of 3+ modules
    float o = floorf((box - n * px) / 2);
    rect(x, y, box, box, 0xFFFFFFFF);
    for (int r = 0; r < n; r++) for (int c = 0; c < n; c++) {
        int run = 0;
        while (c + run < n && qrcodegen_getModule(q, c + run, r)) run++;
        if (run) rect(x + o + c * px, y + o + r * px, run * px, px, DARK);
        c += run;
    }
}

static const char *mode_name(int m) { static const char *n[] = { "Fit", "Fill", "Zoom", "Sideways" }; return n[m & 3]; }
static const char *preset_name(int p) { static const char *n[] = { "Smooth", "Balanced", "Sharp" }; return n[p % 3]; }

void ui_top(const ui_model *m) {
    char b[160];
    C2D_TextBufClear(tb);
    const net_info *n = &m->n;
    if (n->state == DV_V_CONNECTED) {
        if (!m->src_w) text(200, 105, 0.6f, MUTED, C2D_AlignCenter, 0, "Waiting for the first picture...");
        const char *tag = m->frozen ? "Frozen" : n->peer_paused ? "Paused on the phone" : NULL;
        if (tag && m->view.mode != DV_SIDEWAYS) { rect(0, 214, 400, 26, C2D_Color32(0x15, 0x1A, 0x22, 225)); text(200, 218, 0.55f, ACCENT, C2D_AlignCenter, 0, tag); }
        if (m->low_battery && m->view.mode != DV_SIDEWAYS) { rect(0, 0, 400, 24, C2D_Color32(0x15, 0x1A, 0x22, 225)); text(200, 4, 0.5f, WARN, C2D_AlignCenter, 0, "Low battery. Plug in the 3DS soon."); }
        return;
    }
    switch (n->state) {
    case DV_V_WAITING:
        text(28, 18, 1.1f, INK, 0, 0, "DualView");
        text(30, 56, 0.55f, MUTED, 0, 0, "Your iPhone or iPad screen, on your 3DS.");
        if (!n->online) {
            rect(28, 92, 344, 78, PANEL);
            text(42, 102, 0.6f, WARN, 0, 0, "Not connected to Wi-Fi");
            text(42, 126, 0.5f, INK, 0, 316, "Turn on wireless in the HOME Menu settings and join the same network as your phone.");
        } else {
            static const char *step[3] = { "Open DualView on your iPhone or iPad.", "Scan the code below, or type it in.", "Tap Start sharing, then press A here." };
            for (int i = 0; i < 3; i++) {
                rect(28, 88 + i * 34, 26, 26, PANEL);
                snprintf(b, sizeof b, "%d", i + 1);
                text(41, 92 + i * 34, 0.6f, ACCENT, C2D_AlignCenter, 0, b);
                text(66, 92 + i * 34, 0.58f, INK, 0, 0, step[i]);
            }
        }
        if (n->just_paired) { snprintf(b, sizeof b, "Paired with %s.", n->peer); text(30, 204, 0.55f, TEAL, 0, 0, b); }
        else if (m->low_battery) text(30, 204, 0.5f, WARN, 0, 0, "Low battery. Plug in the 3DS soon.");
        else text(30, 204, 0.45f, MUTED, 0, 0, "Encrypted, and only on your own network.  v1.2.1");
        break;
    case DV_V_APPROVE:
        text(200, 66, 0.8f, INK, C2D_AlignCenter, 360, n->peer);
        text(200, 104, 0.6f, INK, C2D_AlignCenter, 0, "wants to show its screen here.");
        snprintf(b, sizeof b, "Closes in %d seconds", DV_APPROVE_MS / 1000 - n->state_secs > 0 ? DV_APPROVE_MS / 1000 - n->state_secs : 0);
        text(200, 150, 0.5f, MUTED, C2D_AlignCenter, 0, b);
        if (n->stuck_secs >= 2) { snprintf(b, sizeof b, "The network has not answered for %d seconds", n->stuck_secs); text(200, 180, 0.5f, WARN, C2D_AlignCenter, 0, b); }
        break;
    case DV_V_RECONNECTING:
        text(200, 70, 0.8f, ACCENT, C2D_AlignCenter, 0, "Reconnecting...");
        snprintf(b, sizeof b, "The Wi-Fi connection dropped. Trying for %d more seconds.", DV_RESUME_MS / 1000 - n->state_secs > 0 ? DV_RESUME_MS / 1000 - n->state_secs : 0);
        text(200, 110, 0.55f, INK, C2D_AlignCenter, 330, b);
        break;
    default:
        text(200, 58, 0.8f, INK, C2D_AlignCenter, 0, "Sharing ended");
        text(200, 98, 0.58f, INK, C2D_AlignCenter, 340, dv_status_text(n->reason));
        text(200, 140, 0.52f, MUTED, C2D_AlignCenter, 340, dv_status_fix(n->reason));
    }
}

void ui_map_rect(int w, int h, float *x, float *y, float *ow, float *oh) {
    float s = (float)MAP_S / (w > h ? w : h);
    *ow = w * s; *oh = h * s;
    *x = MAP_X + (MAP_S - *ow) / 2; *y = MAP_Y + (MAP_S - *oh) / 2;
}

static void button(float x, float y, float w, float h, u32 bg, u32 fg, const char *s) {
    rect(x, y, w, h, bg);
    text(x + w / 2, y + h / 2 - 11, 0.65f, fg, C2D_AlignCenter, 0, s);
}

void ui_bottom(const ui_model *m) {
    char b[160];
    const net_info *n = &m->n;
    C2D_TextBufClear(tb);
    switch (n->state) {
    case DV_V_WAITING:
        if (!n->online) { text(160, 96, 0.6f, MUTED, C2D_AlignCenter, 280, "The pairing code appears once Wi-Fi is connected."); }
        else {
            snprintf(b, sizeof b, "dualview://pair?h=%s&p=%d&c=%s", n->ip, DV_PORT, n->code);
            if (!n->lock_secs) qr(12, 26, 152, b); else { rect(12, 26, 152, 152, PANEL); snprintf(b, sizeof b, "Too many wrong codes. Wait %d seconds.", n->lock_secs); text(88, 70, 0.5f, WARN, C2D_AlignCenter, 130, b); }
            text(178, 26, 0.45f, MUTED, 0, 0, "Code");
            snprintf(b, sizeof b, "%.3s %s", n->code, n->code + 3);
            text(178, 38, 0.95f, ACCENT, 0, 0, b);
            text(178, 84, 0.45f, MUTED, 0, 0, "Address");
            text(178, 97, 0.6f, INK, 0, 0, n->ip);
            snprintf(b, sizeof b, "Port %d", DV_PORT);
            text(178, 118, 0.45f, MUTED, 0, 0, b);
            if (n->paired_count) { snprintf(b, sizeof b, "%d saved device%s", n->paired_count, n->paired_count == 1 ? "" : "s"); text(178, 146, 0.45f, MUTED, 0, 0, b); text(178, 160, 0.45f, MUTED, 0, 0, "X: forget all"); }
        }
        if (!m->sound) text(160, 188, 0.42f, MUTED, C2D_AlignCenter, 0, "No microphone sound: DSP firmware not found");
        rect(0, 210, 320, 30, PANEL);
        text(160, 217, 0.5f, MUTED, C2D_AlignCenter, 0, "Hold START to close DualView");
        break;
    case DV_V_APPROVE:
        button(20, 50, 280, 64, TEAL, DARK, m->allowing ? "Connecting..." : "A  Allow");
        button(20, 126, 280, 64, PANEL, INK, "B  Don't allow");
        text(160, 208, 0.45f, MUTED, C2D_AlignCenter, 0, "Only allow devices you know.");
        break;
    case DV_V_RECONNECTING:
        button(20, 88, 280, 64, PANEL, INK, "START  Stop trying");
        break;
    case DV_V_ENDED:
        button(20, 88, 280, 64, TEAL, DARK, "A  Back to pairing");
        break;
    default: {
        text(12, 10, 0.5f, INK, 0, 0, n->peer);
        if (m->mic) text(308, 11, 0.45f, m->muted ? WARN : TEAL, C2D_AlignRight, 0, m->muted ? "Mic muted" : "Mic on");
        float x, y, w, h;
        rect(MAP_X, MAP_Y, MAP_S, MAP_S, PANEL);
        if (m->src_w) {
            ui_map_rect(m->src_w, m->src_h, &x, &y, &w, &h);
            if (m->overview) C2D_DrawImageAt(*m->overview, x, y, 0.45f, NULL, w / m->overview->subtex->width, h / m->overview->subtex->height);
            else rect(x, y, w, h, C2D_Color32(0x38, 0x44, 0x55, 255));
            float s = w / m->src_w, rx = x + m->crop.x * s, ry = y + m->crop.y * s, rw = m->crop.w * s, rh = m->crop.h * s;
            C2D_DrawRectSolid(rx, ry, 0.6f, rw, 2, ACCENT); C2D_DrawRectSolid(rx, ry + rh - 2, 0.6f, rw, 2, ACCENT);
            C2D_DrawRectSolid(rx, ry, 0.6f, 2, rh, ACCENT); C2D_DrawRectSolid(rx + rw - 2, ry, 0.6f, 2, rh, ACCENT);
        }
        if (m->view.mode == DV_ZOOM) snprintf(b, sizeof b, "Zoom %.1fx", m->view.zoom_q8 / 256.0f); else snprintf(b, sizeof b, "%s", mode_name(m->view.mode));
        text(174, 40, 0.65f, ACCENT, 0, 0, b);
        text(174, 62, 0.5f, INK, 0, 0, preset_name(m->view.preset));
        if (m->stats) {
            snprintf(b, sizeof b, "%.1f fps\n%d ms delay\n%.0f KB/s\nJPEG quality %d\nDecode %d ms\nPing %d ms", m->fps, m->latency, m->kbps, m->quality, m->decode_ms, n->rtt);
            text(174, 84, 0.45f, MUTED, 0, 0, b);
        } else text(174, 84, 0.45f, MUTED, 0, 0, "Circle Pad  move\nL / R  zoom\nB  reset view\nX  freeze\nY  picture quality\nSELECT  numbers\nDown  mute mic");
        text(174, 172, 0.45f, m->low_battery ? WARN : MUTED, 0, 0, m->frozen ? "Frozen: press X" : n->peer_paused ? "Paused on the phone" : m->low_battery ? "Low battery" : "");
        rect(0, 210, 320, 30, PANEL);
        text(160, 217, 0.5f, MUTED, C2D_AlignCenter, 0, "A  change view      START  stop");
    } }
}
