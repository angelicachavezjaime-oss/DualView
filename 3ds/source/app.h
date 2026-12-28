#pragma once
#include <3ds.h>
#include <citro2d.h>
#include "../../core/dv_server.h"

// ---- decode.c: JPEG -> RGB565 on its own thread, newest picture wins
typedef struct { dv_frame_meta meta; u16 *pix; int tw, th; } picture; // tw x th = texture size
bool     decode_start(bool new3ds);
void     decode_stop(void);
uint8_t *decode_spare(void);           // a DV_MAX_FRAME buffer for the first receive
uint8_t *decode_push(void *ctx, const dv_frame_meta *m, uint32_t ts, uint8_t *buf, uint32_t len);
bool     decode_pop_ack(uint32_t *id, uint32_t *ts, int *ms, bool *ok);
bool     decode_take(picture *out);    // newest finished picture, if any
void     decode_give_back(void);       // call once it has been uploaded
bool     decode_take_overview(picture *out);
void     decode_overview_done(void);
int      decode_last_ms(void);

// ---- audio.c: microphone sound
bool audio_start(void);              // false without a DSP firmware dump
void audio_stop(void);
void audio_packet(void *ctx, const uint8_t *data, uint32_t len);
void audio_mute(bool on);
bool audio_live(void);

// ---- net.c: owns the server on the network thread
typedef struct {
    dv_viewer_state state; dv_status reason;
    char code[7], ip[16], peer[DV_NAME_SIZE];
    bool online, peer_paused, just_paired, fatal;
    int lock_secs, state_secs, stuck_secs, rtt, paired_count;
    u64 rx_bytes, state_since;
} net_info;
bool net_start(bool new3ds, bool sound, char *err, size_t errlen);
void net_stop(void);
void net_get(net_info *out);
void net_view(const dv_view *v);
void net_freeze(bool on);
void net_approve(bool yes);
void net_disconnect(void);
void net_dismiss(void);
void net_forget(void);
void net_clear_paired_note(void);
void net_apt(APT_HookType hook);       // HOME, sleep, wake

// ---- ui.c
typedef struct {
    net_info n; dv_view view; int src_w, src_h;
    bool sound, mic, muted, allowing, frozen, stats, low_battery, new3ds; int battery;
    float fps, kbps; int latency, quality, decode_ms;
    C2D_Image *overview; dv_crop crop;
} ui_model;
void ui_init(void);
void ui_exit(void);
void ui_top(const ui_model *m);        // everything except the live picture
void ui_bottom(const ui_model *m);
#define MAP_X 12
#define MAP_Y 40
#define MAP_S 148
void ui_map_rect(int src_w, int src_h, float *x, float *y, float *w, float *h);
