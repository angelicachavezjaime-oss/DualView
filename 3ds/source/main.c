// DualView viewer for Nintendo 3DS
#include "app.h"
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

u32 __stacksize__ = 64 * 1024;

typedef struct { C3D_Tex tex; dv_frame_meta m; bool valid; } layer;
static layer wide[2], tall[2], over;   // double-buffered main picture, minimap picture
static layer *shown;
static C3D_RenderTarget *top, *bottom;
static ui_model ui;
static aptHookCookie hook;
static float cx = 0.5f, cy = 0.5f;
static struct { u64 start, frames, lat_sum, lat_n; } perf;

static void on_apt(APT_HookType h, void *p) { (void)p; net_apt(h); }

static void fatal(const char *msg) {
    consoleInit(GFX_TOP, NULL);
    printf("\n DualView could not start.\n\n %s\n\n Press START to close.", msg);
    while (aptMainLoop()) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gfxFlushBuffers(); gfxSwapBuffers(); gspWaitForVBlank(); }
}

static void upload(layer *l, const picture *p) {
    u32 dim = GX_BUFFER_DIM(p->tw, p->th);
    C3D_SyncDisplayTransfer((u32 *)p->pix, dim, (u32 *)l->tex.data, dim,
        GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(1) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    l->m = p->meta; l->valid = true;
}
// rows [y0, y1) of a layer's picture as a citro2d image
static C2D_Image slice(const layer *l, Tex3DS_SubTexture *s, float y0, float y1) {
    s->width = l->m.crop.out_w; s->height = (u16)(y1 - y0 + 0.5f);
    s->left = 0; s->right = (float)l->m.crop.out_w / l->tex.width;
    s->top = 1 - y0 / l->tex.height; s->bottom = 1 - y1 / l->tex.height;
    return (C2D_Image){ (C3D_Tex *)&l->tex, s };
}

// Any picture can be drawn under any view: the crop it carries says where it
// belongs, so panning moves at once and sharpens when the new crop arrives.
static void draw_flat(const layer *l, const dv_crop *v, float z) {
    if (!l->valid || l->m.src_w != ui.src_w || l->m.src_h != ui.src_h) return;
    Tex3DS_SubTexture st;
    C2D_Image im = slice(l, &st, 0, l->m.crop.out_h);
    float sx = (float)v->out_w / v->w, sy = (float)v->out_h / v->h;
    float x = (400 - v->out_w) / 2 + (l->m.crop.x - (float)v->x) * sx, y = (240 - v->out_h) / 2 + (l->m.crop.y - (float)v->y) * sy;
    C2D_DrawImageAt(im, x, y, z, NULL, l->m.crop.w * sx / st.width, l->m.crop.h * sy / st.height);
}
// Console held like a book, top screen on the left. The picture is turned a
// quarter clockwise; its upper part goes on the top screen, the rest below.
static void split_pages(const dv_crop *v, float *p1, float *p2) {
    float h = v->out_h;
    *p2 = h > 400 ? fminf(320, floorf(h / 2)) : 0;
    *p1 = h - *p2;
}
static void draw_page(const layer *l, const dv_crop *v, bool second) {
    if (!l->valid || l->m.src_w != ui.src_w || l->m.src_h != ui.src_h || l->m.crop.w != l->m.src_w || l->m.crop.h != l->m.src_h) return;
    float p1, p2;
    split_pages(v, &p1, &p2);
    float len = second ? p2 : p1, screen = second ? 320 : 400, k = (float)l->m.crop.out_h / v->out_h;
    if (len <= 0) return;
    Tex3DS_SubTexture st;
    C2D_Image im = slice(l, &st, (second ? p1 : 0) * k, (second ? p1 + p2 : p1) * k);
    C2D_DrawParams d = { { screen / 2, 120, v->out_w, len }, { v->out_w / 2.0f, len / 2 }, 0.3f, (float)M_PI_2 };
    C2D_DrawImage(im, &d, NULL);
}

static void perf_begin(void) { memset(&perf, 0, sizeof perf); perf.start = dv_now_ms(); }
static void perf_end(void) { // one line of numbers per session, only while stats are on
    double s = (dv_now_ms() - perf.start) / 1000.0;
    if (!perf.start || s < 10 || !ui.stats) { perf.start = 0; return; }
    mkdir("sdmc:/3ds", 0777); mkdir("sdmc:/3ds/DualView", 0777);
    FILE *f = fopen("sdmc:/3ds/DualView/performance.csv", "a");
    if (f) {
        fseek(f, 0, SEEK_END);
        if (!ftell(f)) fprintf(f, "model,seconds,frames,average fps,average delay ms,free linear memory,heap in use\n");
        fprintf(f, "%s,%.0f,%llu,%.1f,%.0f,%lu,%u\n", ui.new3ds ? "New 3DS" : "3DS", s, perf.frames, perf.frames / s,
                perf.lat_n ? (double)perf.lat_sum / perf.lat_n : 0, linearSpaceFree(), (unsigned)mallinfo().uordblks);
        fclose(f);
    }
    perf.start = 0;
}

static void reset_view(void) { ui.view.mode = DV_FIT; ui.view.zoom_q8 = 256; cx = cy = 0.5f; }
static void set_frozen(bool f) { ui.frozen = f; net_freeze(f); }

static bool session_input(u32 down, u32 held) {
    dv_view before = ui.view;
    if (down & KEY_A) { ui.view.mode = (ui.view.mode + 1) % DV_MODE_END; if (ui.view.mode == DV_ZOOM && ui.view.zoom_q8 < 512) ui.view.zoom_q8 = 512; }
    if (down & KEY_B) reset_view();
    if (down & KEY_Y) ui.view.preset = (ui.view.preset + 1) % DV_PRESET_END;
    if (down & KEY_X) set_frozen(!ui.frozen);
    if (down & KEY_DDOWN) { ui.muted = !ui.muted; audio_mute(ui.muted); }
    if (down & KEY_SELECT) ui.stats = !ui.stats;
    if ((held & (KEY_L | KEY_R)) && ui.view.mode != DV_SIDEWAYS) {
        if (ui.view.mode != DV_ZOOM) { // carry on from the size on screen now
            float fit = fminf(400.0f / ui.src_w, 240.0f / ui.src_h), now = (float)ui.crop.out_w / ui.crop.w;
            ui.view.zoom_q8 = ui.src_w ? (u16)fminf(1024, 256 * now / fit) : 256;
            ui.view.mode = DV_ZOOM;
        }
        float z = ui.view.zoom_q8 * (held & KEY_R ? 1.03f : 1 / 1.03f);
        ui.view.zoom_q8 = (u16)(z < 256 ? 256 : z > 1024 ? 1024 : z + (held & KEY_R ? 0.5f : 0));
    }
    circlePosition c;
    hidCircleRead(&c);
    if (ui.src_w && (ui.view.mode == DV_FILL || ui.view.mode == DV_ZOOM)) {
        float mag = sqrtf(c.dx * c.dx + c.dy * c.dy);
        if (mag > 25) {
            float v = (mag - 25) / 130 * 7 / mag, s = (float)ui.crop.out_w / ui.crop.w;
            cx += c.dx * v / s / ui.src_w; cy -= c.dy * v / s / ui.src_h;
        }
        if (held & KEY_TOUCH) {
            touchPosition t; float x, y, w, h;
            hidTouchRead(&t);
            ui_map_rect(ui.src_w, ui.src_h, &x, &y, &w, &h);
            if (t.px >= MAP_X && t.px < MAP_X + MAP_S && t.py >= MAP_Y && t.py < MAP_Y + MAP_S) { cx = (t.px - x) / w; cy = (t.py - y) / h; }
        }
    }
    cx = fminf(1, fmaxf(0, cx)); cy = fminf(1, fmaxf(0, cy));
    ui.view.cx = (u16)(cx * 65535); ui.view.cy = (u16)(cy * 65535);
    if (ui.src_w) { // clamp here too, so the pad never "winds up" past an edge
        ui.crop = dv_view_compute(&ui.view, ui.src_w, ui.src_h);
        cx = ui.view.cx / 65535.0f; cy = ui.view.cy / 65535.0f;
    }
    net_view(&ui.view);
    return memcmp(&before, &ui.view, sizeof before) != 0;
}

int main(void) {
    gfxInitDefault();
    APT_CheckNew3DS(&ui.new3ds);
    osSetSpeedupEnable(true);
    ptmuInit();
    char err[128] = "Not enough memory. Restart the console.";
    if (!decode_start(ui.new3ds) || !net_start(ui.new3ds, ui.sound = audio_start(), err, sizeof err)) { fatal(err); decode_stop(); ptmuExit(); gfxExit(); return 1; }
    aptHook(&hook, on_apt, NULL);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    ui_init();
    top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    bool ok = C3D_TexInit(&over.tex, 128, 128, GPU_RGB565);
    for (int i = 0; i < 2; i++) ok = C3D_TexInit(&wide[i].tex, 512, 256, GPU_RGB565) && C3D_TexInit(&tall[i].tex, 256, 1024, GPU_RGB565) && ok;
    layer *all[5] = { &wide[0], &wide[1], &tall[0], &tall[1], &over };
    for (int i = 0; i < 5 && ok; i++) { C3D_TexSetFilter(&all[i]->tex, GPU_LINEAR, GPU_LINEAR); C3D_TexSetWrap(&all[i]->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE); }
    ui.view = (dv_view){ DV_FIT, DV_BALANCED, 256, 32768, 32768 };

    dv_viewer_state last = DV_V_ENDED;
    u64 tick = 0, start_held = 0, rx_last = 0;
    int shown_count = 0;
    bool flip = false, dirty = true;
    while (ok && aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld();
        u64 now = dv_now_ms();
        net_get(&ui.n);
        bool top_dirty = dirty, bottom_dirty = dirty;
        dirty = false;

        if (ui.n.state != last) {
            if (ui.n.state == DV_V_CONNECTED && last != DV_V_RECONNECTING) {
                reset_view(); set_frozen(false); shown = NULL; ui.src_w = ui.src_h = 0; over.valid = false; perf_begin();
            }
            if (last == DV_V_CONNECTED && ui.n.state != DV_V_RECONNECTING) perf_end();
            if (last == DV_V_RECONNECTING && ui.n.state != DV_V_CONNECTED) perf_end();
            if (ui.n.state != DV_V_WAITING) net_clear_paired_note();
            last = ui.n.state;
            ui.allowing = false;
            top_dirty = bottom_dirty = true;
        }
        bool live = ui.n.state == DV_V_CONNECTED;
        switch (ui.n.state) {
        case DV_V_WAITING:
            if (down & KEY_X) net_forget();
            if (held & KEY_START) { if (!start_held) start_held = now; } else start_held = 0;
            if (start_held && now - start_held > 800) ok = false;
            break;
        case DV_V_APPROVE: {
            touchPosition t = { 0, 0 };
            if (down & KEY_TOUCH) hidTouchRead(&t);
            if ((down & KEY_A) || (t.py >= 50 && t.py < 114)) { net_approve(true); ui.allowing = true; top_dirty = bottom_dirty = true; }
            else if ((down & (KEY_B | KEY_START)) || (t.py >= 126 && t.py < 190)) net_approve(false);
            break; }
        case DV_V_CONNECTED:
            if (down & KEY_START) { net_disconnect(); break; }
            if (session_input(down, held) || (down & (KEY_X | KEY_SELECT | KEY_DDOWN))) top_dirty = bottom_dirty = true;
            break;
        case DV_V_RECONNECTING: if (down & KEY_START) net_disconnect(); break;
        case DV_V_ENDED: if (down & (KEY_A | KEY_START | KEY_TOUCH)) net_dismiss(); break;
        }
        if (now - tick >= 1000) {
            float s = (now - tick) / 1000.0f;
            ui.fps = tick ? shown_count / s : 0;
            ui.kbps = ui.n.rx_bytes > rx_last ? (ui.n.rx_bytes - rx_last) / s / 1024 : 0;
            rx_last = ui.n.rx_bytes; shown_count = 0; tick = now;
            ui.decode_ms = decode_last_ms();
            u8 lvl = 5, chg = 0;
            PTMU_GetBatteryLevel(&lvl); PTMU_GetBatteryChargeState(&chg);
            bool low = lvl <= 1 && !chg;
            if (!live || low != ui.low_battery) top_dirty = true;
            ui.low_battery = low;
            bottom_dirty = true;
        }

        bool mic = live && audio_live();
        if (mic != ui.mic) { ui.mic = mic; bottom_dirty = true; }
        picture p, o;
        bool have = decode_take(&p), have_o = decode_take_overview(&o);
        if (have && (ui.frozen || !live)) { decode_give_back(); have = false; }
        if (!have && !have_o && !top_dirty && !bottom_dirty) { gspWaitForVBlank(); continue; }

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        if (have) {
            layer *l = p.th > 256 ? &tall[flip] : &wide[flip];
            flip = !flip;
            upload(l, &p);
            decode_give_back();
            shown = l; shown_count++; perf.frames++;
            if (ui.src_w != l->m.src_w || ui.src_h != l->m.src_h) { ui.src_w = l->m.src_w; ui.src_h = l->m.src_h; bottom_dirty = true; }
            ui.crop = dv_view_compute(&ui.view, ui.src_w, ui.src_h);
            ui.latency = l->m.latency_ms; ui.quality = l->m.quality;
            if (l->m.latency_ms) { perf.lat_sum += l->m.latency_ms; perf.lat_n++; }
            top_dirty = true;
        }
        if (have_o) { upload(&over, &o); decode_overview_done(); bottom_dirty = true; }
        bool sideways = live && ui.view.mode == DV_SIDEWAYS && ui.src_w;
        if (sideways && have) bottom_dirty = true;
        u32 bg = C2D_Color32(0x15, 0x1A, 0x22, 255), black = C2D_Color32(0, 0, 0, 255);
        if (top_dirty) {
            C2D_TargetClear(top, live && ui.src_w ? black : bg);
            C2D_SceneBegin(top);
            if (sideways) { if (shown) draw_page(shown, &ui.crop, false); }
            else if (live && ui.src_w) {
                draw_flat(&over, &ui.crop, 0.1f);
                if (shown) draw_flat(shown, &ui.crop, 0.2f);
            }
            ui_top(&ui);
            C2D_Flush();
        }
        if (bottom_dirty) {
            float p1 = 0, p2 = 0;
            if (sideways) split_pages(&ui.crop, &p1, &p2);
            C2D_TargetClear(bottom, sideways && p2 > 0 ? black : bg);
            C2D_SceneBegin(bottom);
            if (sideways && p2 > 0) { if (shown) draw_page(shown, &ui.crop, true); }
            else {
                Tex3DS_SubTexture st; C2D_Image im;
                ui.overview = NULL;
                if (over.valid && over.m.src_w == ui.src_w && over.m.src_h == ui.src_h) { im = slice(&over, &st, 0, over.m.crop.out_h); ui.overview = &im; }
                ui_bottom(&ui);
                ui.overview = NULL;
            }
            C2D_Flush();
        }
        C3D_FrameEnd(0);
    }
    if (last == DV_V_CONNECTED) perf_end();
    aptUnhook(&hook);
    net_stop();
    audio_stop();
    decode_stop();
    ui_exit();
    C2D_Fini(); C3D_Fini();
    ptmuExit();
    gfxExit();
    return 0;
}
