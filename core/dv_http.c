#include "dv_http.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

void dv_http_init(dv_http *h, uint8_t *body) {
    memset(h, 0, sizeof *h);
    h->listen_fd = h->active = -1;
    h->pipe.in = body; h->pipe.in_cap = DV_HTTP_BODY;
    for (int i = 0; i < DV_HTTP_CLIENTS; i++) h->cl[i].fd = -1;
}
static void hang_up(dv_http *h, int i) {
    if (h->cl[i].fd >= 0) close(h->cl[i].fd);
    h->cl[i].fd = -1;
    if (h->active == i) { h->active = -1; h->pipe.in_len = h->pipe.in_pos = 0; }
}
void dv_http_down(dv_http *h) {
    for (int i = 0; i < DV_HTTP_CLIENTS; i++) hang_up(h, i);
    if (h->listen_fd >= 0) close(h->listen_fd);
    h->listen_fd = -1; h->open = false; h->pipe.out_len = 0;
}
bool dv_http_listen(dv_http *h, uint16_t port) {
    dv_http_down(h);
    h->listen_fd = dv_listen(port);
    return h->listen_fd >= 0;
}

static void reply(dv_http *h, int i, const char *status, const char *type, const void *body, uint32_t len) {
    dv_http_client *c = &h->cl[i];
    int n = snprintf((char *)c->reply, 512,
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nCache-Control: no-store\r\n"
        "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST\r\nAccess-Control-Allow-Headers: Content-Type\r\n"
        "Access-Control-Allow-Private-Network: true\r\nAccess-Control-Max-Age: 600\r\nConnection: keep-alive\r\n\r\n",
        status, type, (unsigned long)len);
    if (len) memcpy(c->reply + n, body, len);
    c->reply_len = (uint32_t)n + len; c->sent = 0; c->stage = 4;
    if (h->active == i) h->active = -1;
}

// Returns the value of a header, or NULL. hdr is NUL-terminated.
static const char *header(const char *hdr, const char *name) {
    size_t n = strlen(name);
    for (const char *p = strstr(hdr, "\r\n"); p; p = strstr(p + 2, "\r\n"))
        if (!strncasecmp(p + 2, name, n) && p[2 + n] == ':') { p += 3 + n; while (*p == ' ') p++; return p; }
    return NULL;
}

static void parse(dv_http *h, int i, dv_server *s) {
    dv_http_client *c = &h->cl[i];
    if (!strncmp(c->hdr, "OPTIONS ", 8)) { c->hdr_len = 0; reply(h, i, "204 No Content", "text/plain", NULL, 0); return; }
    if (!strncmp(c->hdr, "GET ", 4)) {
        char b[96];
        int n = snprintf(b, sizeof b, "{\"app\":\"DualView\",\"protocol\":%d,\"name\":\"%s\",\"busy\":%s}", DV_VERSION, s->name, s->step ? "true" : "false");
        c->hdr_len = 0;
        reply(h, i, "200 OK", "application/json", b, (uint32_t)n);
        return;
    }
    const char *len = header(c->hdr, "Content-Length");
    unsigned long v = len ? strtoul(len, NULL, 10) : DV_HTTP_BODY + 1ul;
    bool ok = !strncmp(c->hdr, "POST /t/", 8) && strspn(c->hdr + 8, "0123456789abcdef") == 16 && c->hdr[24] == ' ' && v <= DV_HTTP_BODY;
    if (!ok) { hang_up(h, i); return; }
    memcpy(c->session, c->hdr + 8, 16); c->session[16] = 0;
    c->body_len = (uint32_t)v; c->got = 0; c->stage = 1;
}

static void begin(dv_http *h, int i, dv_server *s) {
    dv_http_client *c = &h->cl[i];
    if (!h->open || strcmp(c->session, h->session)) {
        // a new session from a page that gave up on its old one: don't make it wait
        if (h->open && s->c.pipe == &h->pipe && dv_now_ms() - s->c.last_rx > 1500) dv_server_lost(s);
        h->pipe.in_len = h->pipe.in_pos = h->pipe.out_len = 0;
        if (!dv_server_attach(s, &h->pipe)) {
            static const uint8_t busy = 2;
            c->hdr_len = 0; c->body_len = 0;
            reply(h, i, "200 OK", "application/octet-stream", &busy, 1); // the unread body is dropped with the socket
            c->since = 0;
            return;
        }
        strcpy(h->session, c->session);
        h->open = true;
    }
    h->active = i; c->stage = 2;
    h->pipe.in_len = h->pipe.in_pos = 0;
    uint32_t extra = c->hdr_len - c->body_start; // body bytes that came with the headers
    if (extra > c->body_len) extra = c->body_len;
    memcpy(h->pipe.in, c->hdr + c->body_start, extra);
    c->got = extra; c->hdr_len = 0;
    if (c->got == c->body_len) { h->pipe.in_len = c->got; c->stage = 3; }
}

static void serve(dv_http *h, int i, dv_server *s) {
    dv_http_client *c = &h->cl[i];
    uint64_t now = dv_now_ms();
    for (int k = 0; k < 64 && c->fd >= 0 && (c->stage == 0 || c->stage == 2) && dv_readable(c->fd); k++) {
        uint8_t *dst = c->stage ? h->pipe.in + c->got : (uint8_t *)c->hdr + c->hdr_len;
        uint32_t room = c->stage ? c->body_len - c->got : (uint32_t)sizeof c->hdr - 1 - c->hdr_len;
        if (!room) { hang_up(h, i); return; }
        if (room > 8192) room = 8192;
        ssize_t n = recv(c->fd, dst, room, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        if (n <= 0) { hang_up(h, i); return; }
        c->since = now;
        if (c->stage == 2) {
            c->got += (uint32_t)n;
            if (c->got == c->body_len) { h->pipe.in_len = c->got; c->stage = 3; }
        } else {
            c->hdr_len += (uint32_t)n; c->hdr[c->hdr_len] = 0;
            char *end = strstr(c->hdr, "\r\n\r\n");
            if (end) { c->body_start = (uint32_t)(end + 4 - c->hdr); parse(h, i, s); }
        }
    }
    if (c->fd < 0) return;
    if (c->stage == 1 && h->active < 0) begin(h, i, s);
    bool mine = s->c.pipe == &h->pipe;
    // answer once the viewer has read everything, with whatever it wants to say
    if (c->stage == 3 && (h->pipe.in_pos == h->pipe.in_len || !mine)) {
        static uint8_t b[sizeof h->pipe.out + 1];
        uint32_t n = h->pipe.out_len;
        b[0] = !mine; // 1 = this was the last of it
        memcpy(b + 1, h->pipe.out, n);
        h->pipe.out_len = 0;
        if (!mine) h->open = false;
        reply(h, i, "200 OK", "application/octet-stream", b, n + 1);
    }
    while (c->stage == 4) {
        ssize_t n = send(c->fd, c->reply + c->sent, c->reply_len - c->sent, MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        if (n <= 0) { hang_up(h, i); return; }
        c->sent += (uint32_t)n;
        if (c->sent == c->reply_len) { c->stage = 0; if (c->since) c->since = now; }
    }
    // half a request, or one whose turn never came, must not block the next
    if (now - c->since > (c->stage == 0 && !c->hdr_len ? 20000 : 2500)) hang_up(h, i);
}

void dv_http_tick(dv_http *h, dv_server *s) {
    if (h->listen_fd < 0) return;
    for (int k = 0; k < DV_HTTP_CLIENTS && dv_readable(h->listen_fd); k++) {
        int fd = accept(h->listen_fd, NULL, NULL), use = -1;
        if (fd < 0) break;
        for (int i = 0; i < DV_HTTP_CLIENTS && use < 0; i++) if (h->cl[i].fd < 0) use = i;
        for (int i = 0; i < DV_HTTP_CLIENTS && use < 0; i++) // browsers keep spare idle connections
            if (h->cl[i].stage == 0 && !h->cl[i].hdr_len) { hang_up(h, i); use = i; }
        if (use < 0) { close(fd); break; }
        dv_set_nonblocking(fd);
        dv_http_client *c = &h->cl[use];
        c->fd = fd; c->stage = 0; c->hdr_len = 0; c->since = dv_now_ms();
    }
    for (int i = 0; i < DV_HTTP_CLIENTS; i++) if (h->cl[i].fd >= 0) serve(h, i, s);
}
