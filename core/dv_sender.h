// Sender engine: one worker thread that connects, authenticates, encodes the
// newest screen image and reconnects. Shared by iOS and the desktop test tool.
#ifndef DV_SENDER_H
#define DV_SENDER_H
#include "dv_core.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { DV_S_CONNECTING = 0, DV_S_APPROVAL, DV_S_STREAMING, DV_S_PAUSED, DV_S_RECONNECTING, DV_S_ENDED } dv_sender_state;
typedef struct {
    char     host[64];            // numeric IPv4 address
    uint16_t port;
    int      auth_mode, purpose;
    char     code[7];             // DV_AUTH_CODE
    uint8_t  pair_key[32];        // DV_AUTH_PAIRED
    uint8_t  client_id[16];
    char     name[DV_NAME_SIZE];
    int      fps_max;             // 0 = 30
    void    *ctx;
    // Callbacks run on the worker thread.
    void (*on_state)(void *ctx, dv_sender_state state, dv_status status, int attempts_left);
    void (*on_paired)(void *ctx, const uint8_t pair_key[32], const char *viewer_name);
} dv_sender_config;
typedef struct { uint32_t sent, acked, skipped, replaced; int quality, fps_cap, latency_ms, ack_ms; uint64_t bytes; } dv_sender_stats;
typedef struct dv_sender dv_sender;
dv_sender *dv_sender_start(const dv_sender_config *cfg);
// Copies the image, replacing any image not yet used. Safe from any thread.
bool dv_sender_submit(dv_sender *s, const dv_nv12 *img);
// Microphone sound. Ignored unless the viewer can play it. Safe from any thread.
void dv_sender_submit_audio(dv_sender *s, const dv_pcm *pcm);
void dv_sender_pause(dv_sender *s, bool paused);
void dv_sender_get_stats(dv_sender *s, dv_sender_stats *out);
bool dv_sender_running(dv_sender *s);
void dv_sender_stop(dv_sender *s); // says goodbye, joins, frees
#ifdef __cplusplus
}
#endif
#endif
