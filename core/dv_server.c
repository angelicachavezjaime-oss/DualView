#include "dv_server.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void go(dv_server *s, dv_viewer_state st) { s->state = st; s->state_since = dv_now_ms(); }

bool dv_server_new_code(dv_server *s) {
    uint32_t r;
    do { if (!dv_random(&r, 4)) return false; } while (r >= 4294000000u); // no modulo bias
    r %= 1000000;
    for (int i = 5; i >= 0; i--, r /= 10) s->code[i] = (char)('0' + r % 10);
    s->code[6] = 0;
    return true;
}

bool dv_server_init(dv_server *s, uint8_t *rx, const char *name, bool n3ds) {
    memset(s, 0, sizeof *s);
    s->listen_fd = s->spare_fd = -1;
    dv_conn_init(&s->c, -1, rx);
    dv_copy_name(s->name, name);
    s->is_new3ds = n3ds;
    s->view = (dv_view){ DV_FIT, DV_BALANCED, 256, 32768, 32768 };
    go(s, DV_V_WAITING);
    return dv_server_new_code(s);
}

int dv_listen(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1, buf = 64 * 1024;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port);
#ifdef __3DS__
    a.sin_addr.s_addr = (in_addr_t)gethostid();
#else
    a.sin_addr.s_addr = htonl(INADDR_ANY);
#endif
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 4) || !dv_set_nonblocking(fd)) { close(fd); return -1; }
    return fd;
}
bool dv_server_listen(dv_server *s, uint16_t port) {
    if (s->listen_fd >= 0) close(s->listen_fd);
    s->port = port;
    s->listen_fd = dv_listen(port);
    return s->listen_fd >= 0;
}
bool dv_server_attach(dv_server *s, dv_pipe *pipe) {
    if (s->step) return false;
    dv_conn_init(&s->c, -1, s->c.rx);
    s->c.pipe = pipe;
    s->step = 1; s->step_since = dv_now_ms();
    return true;
}

// Closing with unread data resets the connection, which can destroy our last
// message on its way out. Finish sending, then keep draining for a moment.
static void linger(dv_server *s, int fd) {
    if (s->spare_fd >= 0) close(s->spare_fd);
    shutdown(fd, SHUT_WR);
    s->spare_fd = fd; s->spare_since = dv_now_ms();
}
static void drop(dv_server *s) {
    if (s->c.fd >= 0) { linger(s, s->c.fd); s->c.fd = -1; }
    dv_conn_close(&s->c);
    s->step = 0;
    dv_wipe(&s->kx, sizeof s->kx);
}

static void end(dv_server *s, dv_status why) {
    drop(s);
    if (why == DV_E_LOST && s->state == DV_V_CONNECTED) { go(s, DV_V_RECONNECTING); return; }
    if (s->state == DV_V_WAITING || s->state == DV_V_RECONNECTING || s->state == DV_V_ENDED) return; // only a failed handshake
    s->reason = why;
    go(s, DV_V_ENDED);
}
static void goodbye(dv_server *s, dv_status why) {
    uint8_t b[1 + DV_TAG_SIZE] = { (uint8_t)why };
    if (s->step == 3) dv_conn_send(&s->c, DV_DISCONNECT, 0, 0, b, 1);
}

static bool send_hello(dv_server *s, dv_conn *c, dv_status st, int retry) {
    uint8_t b[DV_HELLO_S_SIZE];
    memset(s->hs, 0, sizeof s->hs);
    s->hs[0] = (uint8_t)st; s->hs[1] = s->is_new3ds;
    dv_put16(s->hs + 2, (uint16_t)retry);
    memcpy(s->hs + 4, s->name, DV_NAME_SIZE);
    if (st == DV_OK) {
        memcpy(s->hs + 36, s->kx.pub, 32);
        if (!dv_random(s->hs + 68, 16)) return false;
    }
    memcpy(b, s->hs, sizeof b);
    return dv_conn_send(c, DV_HELLO, 0, 0, b, DV_HELLO_S_SIZE);
}
static bool send_result(dv_server *s, dv_status st, int left, const uint8_t *data) {
    uint8_t b[DV_RESULT_SIZE + DV_TAG_SIZE] = { (uint8_t)st, (uint8_t)left };
    dv_put16(b + 2, st == DV_E_LOCKED ? DV_LOCK_MS / 1000 : 0);
    if (data) memcpy(b + 4, data, 32);
    return dv_conn_send(&s->c, DV_AUTH_RESULT, 0, 0, b, DV_RESULT_SIZE);
}

static dv_paired *find(dv_server *s, const uint8_t id[16]) {
    for (int i = 0; i < s->paired_count; i++) if (!memcmp(s->paired[i].id, id, 16)) return &s->paired[i];
    return NULL;
}
static dv_paired *remember(dv_server *s) {
    dv_paired *p = find(s, s->peer_id);
    if (!p) {
        if (s->paired_count == DV_MAX_PAIRED) memmove(s->paired, s->paired + 1, sizeof(dv_paired) * (size_t)--s->paired_count);
        p = &s->paired[s->paired_count];
        memcpy(p->id, s->peer_id, 16);
        if (!dv_random(p->key, 32)) return NULL;
        s->paired_count++;
    }
    memcpy(p->name, s->hc + 20, DV_NAME_SIZE);
    s->paired_dirty = true;
    return p;
}

static void begin_session(dv_server *s) {
    dv_paired *p = remember(s);
    if (!p || !send_result(s, DV_APPROVED, 0, p->key)) { end(s, DV_E_LOST); return; }
    uint8_t b[4 + DV_TAG_SIZE] = { s->is_new3ds, s->view.preset, 30, s->on_audio ? DV_CAN_AUDIO : 0 };
    dv_conn_send(&s->c, DV_CONFIG, 0, 0, b, 4);
    s->view_dirty = true; s->peer_paused = false; s->paused_sent = false;
    s->last_view = s->last_ping = 0;
    go(s, DV_V_CONNECTED);
}

static void on_hello(dv_server *s) {
    uint64_t now = dv_now_ms();
    memcpy(s->hc, s->c.rx, DV_HELLO_C_SIZE);
    int mode = s->hc[0];
    if (s->c.msg_len != DV_HELLO_C_SIZE || mode > 1 || s->hc[1] > 1) { drop(s); return; }
    dv_paired *p = mode == DV_AUTH_PAIRED ? find(s, s->hc + 4) : NULL;
    dv_status st = DV_OK;
    if (mode == DV_AUTH_PAIRED && !p) st = DV_E_NOT_PAIRED;
    else if (mode == DV_AUTH_CODE && now < s->lock_until) st = DV_E_LOCKED;
    else if (s->state == DV_V_RECONNECTING && (!p || memcmp(s->peer_id, s->hc + 4, 16))) st = DV_E_BUSY;
    if (st == DV_OK && !dv_kx_start(&s->kx, mode, p ? p->key : (const uint8_t *)s->code, p ? 32 : 6)) st = DV_E_INTERNAL;
    bool ok = send_hello(s, &s->c, st, st == DV_E_LOCKED ? (int)((s->lock_until - now) / 1000) + 1 : 0);
    if (st != DV_OK || !ok) { drop(s); return; }
    s->step = 2;
}

static void on_auth(dv_server *s) {
    dv_keys k;
    uint8_t tag[32];
    if (s->c.msg_len != 32) { drop(s); return; }
    memcpy(tag, s->c.rx, 32);
    bool code = s->hc[0] == DV_AUTH_CODE;
    if (!dv_kx_finish(&s->kx, s->hc + 52, s->hc, s->hs, &k) || !dv_equal32(tag, k.mac_c)) {
        dv_status st = code ? DV_E_WRONG_CODE : DV_E_NOT_PAIRED;
        if (code && ++s->wrong >= DV_MAX_WRONG) {
            s->wrong = 0; s->lock_until = dv_now_ms() + DV_LOCK_MS;
            dv_server_new_code(s);
            st = DV_E_LOCKED;
        }
        send_result(s, st, code && st != DV_E_LOCKED ? DV_MAX_WRONG - s->wrong : 0, NULL);
        drop(s);
        return;
    }
    if (code) s->wrong = 0;
    bool resume = s->state == DV_V_RECONNECTING && !code && s->hc[2];
    if (!send_result(s, DV_PENDING, 0, k.mac_s)) { drop(s); return; }
    dv_conn_seal(&s->c, k.s2c, k.c2s);
    dv_wipe(&k, sizeof k);
    memcpy(s->peer_id, s->hc + 4, 16);
    dv_copy_name(s->peer, "Unnamed device");
    if (s->hc[20]) { char n[33]; memcpy(n, s->hc + 20, 32); n[32] = 0; dv_copy_name(s->peer, n); }
    if (s->hc[1] == DV_PURPOSE_PAIR) { // the code itself is the consent to be remembered
        dv_paired *p = remember(s);
        if (p) { send_result(s, DV_PAIRED_OK, 0, p->key); s->just_paired = true; }
        drop(s);
        return;
    }
    s->step = 3;
    if (resume) begin_session(s); else go(s, DV_V_APPROVE);
}

static void on_message(dv_server *s) {
    const uint8_t *p = s->c.rx; uint32_t n = s->c.msg_len; int type = s->c.msg.type;
    uint64_t now = dv_now_ms();
    if (s->step == 1) { if (type == DV_HELLO) on_hello(s); else drop(s); return; }
    if (s->step == 2) { if (type == DV_AUTH) on_auth(s); else drop(s); return; }
    bool live = s->state == DV_V_CONNECTED;
    if (type == DV_PING && n == 4) {
        if (s->c.msg.flags & DV_FLAG_REPLY) { s->rtt = (int)((uint32_t)now - dv_get32(p)); return; }
        uint8_t b[4 + DV_TAG_SIZE];
        memcpy(b, p, 4);
        if (!dv_conn_send(&s->c, DV_PING, DV_FLAG_REPLY, (uint32_t)now, b, 4)) end(s, DV_E_LOST);
    } else if (type == DV_DISCONNECT) {
        end(s, DV_E_USER_STOPPED);
    } else if (live && type == DV_PAUSE && n == 1) {
        s->peer_paused = p[0] != 0;
    } else if (live && type == DV_AUDIO && n == DV_AUDIO_SIZE) {
        if (s->on_audio) s->on_audio(s->ctx, p, n);
    } else if (live && type == DV_FRAME) {
        dv_frame_meta m;
        if (!dv_meta_read(&m, p, n)) { goodbye(s, DV_E_PROTOCOL); end(s, DV_E_PROTOCOL); return; }
        uint8_t *next = s->on_frame ? s->on_frame(s->ctx, &m, s->c.msg.timestamp, s->c.rx, n) : NULL;
        if (next) s->c.rx = next;
        else dv_server_ack(s, m.id, s->c.msg.timestamp, 0, false);
    } else { goodbye(s, DV_E_PROTOCOL); end(s, DV_E_PROTOCOL); }
}

static void accept_new(dv_server *s) {
    if (s->spare_fd >= 0) {
        uint8_t junk[512];
        ssize_t n = 1;
        for (int i = 0; i < 64 && n > 0; i++) n = dv_readable(s->spare_fd) ? recv(s->spare_fd, junk, sizeof junk, MSG_DONTWAIT) : -1;
        if (n == 0 || dv_now_ms() - s->spare_since > 1000) { close(s->spare_fd); s->spare_fd = -1; }
    }
    if (s->listen_fd < 0 || !dv_readable(s->listen_fd)) return;
    int fd = accept(s->listen_fd, NULL, NULL);
    if (fd < 0) return;
    dv_set_nonblocking(fd);
    if (s->step == 0) {
        dv_conn_init(&s->c, fd, s->c.rx);
        s->step = 1; s->step_since = dv_now_ms();
        return;
    }
    dv_conn t; // someone else is connected: say so, then close shortly after
    dv_conn_init(&t, fd, NULL);
    uint8_t b[DV_HELLO_S_SIZE] = { DV_E_BUSY, s->is_new3ds };
    memcpy(b + 4, s->name, DV_NAME_SIZE);
    dv_conn_send(&t, DV_HELLO, 0, 0, b, DV_HELLO_S_SIZE);
    linger(s, fd);
}

void dv_server_tick(dv_server *s) {
    accept_new(s);
    for (int i = 0; i < 16 && s->step; i++) {
        int r = dv_conn_recv(&s->c);
        if (r == 0) break;
        if (r < 0) { if (r != -DV_E_LOST) goodbye(s, (dv_status)-r); end(s, (dv_status)-r); break; }
        on_message(s);
    }
    uint64_t now = dv_now_ms();
    if ((s->step == 1 || s->step == 2) && now - s->step_since > 8000) drop(s);
    if (s->step == 3 && now - s->c.last_rx > 4000) end(s, DV_E_LOST);
    if (s->state == DV_V_APPROVE && now - s->state_since > DV_APPROVE_MS) {
        send_result(s, DV_E_APPROVAL_TIMEOUT, 0, NULL);
        end(s, DV_E_APPROVAL_TIMEOUT);
    }
    if (s->state == DV_V_RECONNECTING && now - s->state_since > DV_RESUME_MS) { drop(s); s->reason = DV_E_LOST; go(s, DV_V_ENDED); }
    if (s->step != 3) return;
    if (now - s->last_ping >= 1000) {
        uint8_t b[4 + DV_TAG_SIZE];
        dv_put32(b, (uint32_t)now);
        s->last_ping = now;
        if (!dv_conn_send(&s->c, DV_PING, 0, (uint32_t)now, b, 4)) { end(s, DV_E_LOST); return; }
    }
    if (s->state != DV_V_CONNECTED) return;
    if (s->paused != s->paused_sent) {
        uint8_t b[1 + DV_TAG_SIZE] = { s->paused };
        s->paused_sent = s->paused;
        if (!dv_conn_send(&s->c, DV_PAUSE, 0, (uint32_t)now, b, 1)) { end(s, DV_E_LOST); return; }
    }
    if (s->view_dirty && now - s->last_view >= 50) {
        uint8_t b[8 + DV_TAG_SIZE] = { s->view.mode, s->view.preset };
        dv_put16(b + 2, s->view.zoom_q8); dv_put16(b + 4, s->view.cx); dv_put16(b + 6, s->view.cy);
        s->view_dirty = false; s->last_view = now;
        if (!dv_conn_send(&s->c, DV_VIEW_CHANGE, 0, (uint32_t)now, b, 8)) end(s, DV_E_LOST);
    }
}

void dv_server_lost(dv_server *s) { if (s->step) end(s, DV_E_LOST); }
void dv_server_net_down(dv_server *s) {
    if (s->step) end(s, DV_E_LOST);
    if (s->spare_fd >= 0) close(s->spare_fd);
    if (s->listen_fd >= 0) close(s->listen_fd);
    s->spare_fd = s->listen_fd = -1;
}
void dv_server_approve(dv_server *s, bool yes) {
    if (s->state != DV_V_APPROVE) return;
    if (yes) { begin_session(s); return; }
    send_result(s, DV_E_DENIED, 0, NULL);
    drop(s); go(s, DV_V_WAITING);
}
void dv_server_set_view(dv_server *s, const dv_view *v) {
    if (memcmp(&s->view, v, sizeof *v)) { s->view = *v; s->view_dirty = true; }
}
void dv_server_pause(dv_server *s, bool p) { s->paused = p; }
void dv_server_ack(dv_server *s, uint32_t id, uint32_t ts, int ms, bool shown) {
    if (s->state != DV_V_CONNECTED) return;
    uint8_t b[12 + DV_TAG_SIZE];
    dv_put32(b, id); dv_put32(b + 4, ts); dv_put16(b + 8, (uint16_t)ms); dv_put16(b + 10, shown);
    if (!dv_conn_send(&s->c, DV_ACK, 0, (uint32_t)dv_now_ms(), b, 12)) end(s, DV_E_LOST);
}
void dv_server_disconnect(dv_server *s) {
    goodbye(s, DV_E_VIEWER_STOPPED);
    drop(s); go(s, DV_V_WAITING);
}
void dv_server_dismiss(dv_server *s) { if (s->state == DV_V_ENDED) go(s, DV_V_WAITING); }
void dv_server_forget(dv_server *s) {
    dv_wipe(s->paired, sizeof s->paired);
    s->paired_count = 0; s->paired_dirty = true;
}
