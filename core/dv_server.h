// Viewer side of the protocol. No threads, no blocking waits: call dv_server_tick
// often. Portable, so the same code runs on the 3DS and in the desktop tests.
#ifndef DV_SERVER_H
#define DV_SERVER_H
#include "dv_core.h"
#ifdef __cplusplus
extern "C" {
#endif
#define DV_MAX_PAIRED 8
#define DV_RESUME_MS  30000
#define DV_LOCK_MS    60000
#define DV_APPROVE_MS 60000
#define DV_MAX_WRONG  5
typedef enum { DV_V_WAITING = 0, DV_V_APPROVE, DV_V_CONNECTED, DV_V_RECONNECTING, DV_V_ENDED } dv_viewer_state;
typedef struct { uint8_t id[16], key[32]; char name[DV_NAME_SIZE]; } dv_paired;
typedef struct dv_server {
    int listen_fd, spare_fd;
    uint16_t port;
    dv_viewer_state state;
    dv_status reason;                 // for DV_V_ENDED
    char code[7], name[DV_NAME_SIZE], peer[DV_NAME_SIZE];
    dv_paired paired[DV_MAX_PAIRED];
    int paired_count;
    bool paired_dirty;                // owner saves the list and clears this
    int wrong;
    uint64_t lock_until, state_since, spare_since;
    bool is_new3ds, peer_paused, just_paired;
    dv_conn c;
    // Called for every valid FRAME. Return a DV_MAX_FRAME buffer to take
    // ownership of data's buffer, or NULL to refuse the frame.
    uint8_t *(*on_frame)(void *ctx, const dv_frame_meta *m, uint32_t ts, uint8_t *buf, uint32_t len);
    // Microphone packets. Leave NULL if this viewer cannot play sound.
    void (*on_audio)(void *ctx, const uint8_t *data, uint32_t len);
    void *ctx;
    // internal
    int step;                         // 0 idle, 1 HELLO, 2 AUTH, 3 in session
    uint64_t step_since, last_ping, last_view;
    uint8_t hc[DV_HELLO_C_SIZE], hs[DV_HELLO_S_SIZE], peer_id[16];
    dv_kx kx;
    dv_view view;
    bool view_dirty, paused, paused_sent;
    int rtt;
} dv_server;
bool dv_server_init(dv_server *s, uint8_t *rxbuf, const char *name, bool is_new3ds);
bool dv_server_new_code(dv_server *s);
bool dv_server_listen(dv_server *s, uint16_t port); // (re)opens the socket
int  dv_listen(uint16_t port);                      // non-blocking listening socket, or -1
void dv_server_lost(dv_server *s);                   // the transport died
bool dv_server_attach(dv_server *s, dv_pipe *pipe); // new connection over HTTP; false if busy
void dv_server_net_down(dv_server *s);              // network vanished (sleep)
void dv_server_tick(dv_server *s);
void dv_server_approve(dv_server *s, bool yes);
void dv_server_set_view(dv_server *s, const dv_view *v);
void dv_server_pause(dv_server *s, bool paused);
void dv_server_ack(dv_server *s, uint32_t id, uint32_t ts, int decode_ms, bool shown);
void dv_server_disconnect(dv_server *s);            // user pressed START
void dv_server_dismiss(dv_server *s);               // ENDED -> WAITING
void dv_server_forget(dv_server *s);
#ifdef __cplusplus
}
#endif
#endif
