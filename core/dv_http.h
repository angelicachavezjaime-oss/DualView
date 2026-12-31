// Lets a web page reach the viewer. Browsers cannot open plain sockets, so the
// page POSTs protocol bytes to /t/<session> and gets the viewer's bytes back.
// Everything inside is still paired and encrypted by the normal protocol.
#ifndef DV_HTTP_H
#define DV_HTTP_H
#include "dv_server.h"
#ifdef __cplusplus
extern "C" {
#endif
#define DV_HTTP_CLIENTS 6
#define DV_HTTP_BODY    (DV_MAX_FRAME + 8192)
typedef struct {
    int fd, stage;                    // 0 headers, 1 waiting its turn, 2 body, 3 being handled, 4 replying
    char hdr[1536];
    uint32_t hdr_len, body_start, body_len, got;
    uint8_t reply[4096 + 512];
    uint32_t reply_len, sent;
    uint64_t since;
    char session[17];
} dv_http_client;
typedef struct {
    int listen_fd, active;            // client whose POST is being handled, or -1
    dv_http_client cl[DV_HTTP_CLIENTS];
    dv_pipe pipe;
    char session[17];
    bool open;
} dv_http;
void dv_http_init(dv_http *h, uint8_t *body_buffer); // DV_HTTP_BODY bytes
bool dv_http_listen(dv_http *h, uint16_t port);
void dv_http_tick(dv_http *h, dv_server *s);
void dv_http_down(dv_http *h);
#ifdef __cplusplus
}
#endif
#endif
