#include "dv_core.h"
#include "vendor/monocypher.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#ifdef __3DS__
#include <3ds.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#else
#include <sys/random.h>
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

uint64_t dv_now_ms(void) {
#ifdef __3DS__
    return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}

void dv_sleep_ms(int ms) {
#ifdef __3DS__
    svcSleepThread((s64)ms * 1000000);
#else
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
#endif
}

bool dv_random(void *out, size_t n) {
#ifdef __3DS__
    bool ok = false;
    if (R_SUCCEEDED(psInit())) { ok = R_SUCCEEDED(PS_GenerateRandomBytes(out, n)); psExit(); }
    if (!ok && R_SUCCEEDED(sslcInit(0))) { ok = R_SUCCEEDED(sslcGenerateRandomData(out, n)); sslcExit(); }
    return ok;
#elif defined(__APPLE__)
    arc4random_buf(out, n);
    return true;
#else
    return getrandom(out, n, 0) == (ssize_t)n;
#endif
}

// ---- connection
bool dv_set_nonblocking(int fd) {
    int f = fcntl(fd, F_GETFL, 0);
    return fcntl(fd, F_SETFL, (f < 0 ? 0 : f) | O_NONBLOCK) >= 0;
}
bool dv_readable(int fd) {
    struct pollfd p = { fd, POLLIN, 0 };
    return poll(&p, 1, 0) > 0 && p.revents != 0;
}
void dv_conn_init(dv_conn *c, int fd, uint8_t *rx) {
    memset(c, 0, sizeof *c);
    c->fd = fd; c->rx = rx; c->last_rx = dv_now_ms();
}
void dv_conn_close(dv_conn *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1; c->pipe = NULL;
    crypto_wipe(c->tx_key, 32); crypto_wipe(c->rx_key, 32);
    c->sealed = false;
}
void dv_conn_seal(dv_conn *c, const uint8_t tx[32], const uint8_t rx[32]) {
    memcpy(c->tx_key, tx, 32); memcpy(c->rx_key, rx, 32);
    c->sealed = true;
}
static void make_nonce(uint8_t n[24], uint32_t seq) { memset(n, 0, 24); dv_put32(n, seq); }

int dv_conn_recv(dv_conn *c) {
    for (;;) {
        uint32_t need; uint8_t *dst;
        if (c->have < DV_HEADER_SIZE) { need = DV_HEADER_SIZE - c->have; dst = c->hdr + c->have; }
        else { need = DV_HEADER_SIZE + c->msg.length - c->have; dst = c->rx + (c->have - DV_HEADER_SIZE); }
        if (need) {
            ssize_t n;
            if (c->pipe) {
                dv_pipe *p = c->pipe;
                if (p->in_pos == p->in_len) return 0;
                n = (ssize_t)(p->in_len - p->in_pos < need ? p->in_len - p->in_pos : need);
                memcpy(dst, p->in + p->in_pos, (size_t)n);
                p->in_pos += (uint32_t)n;
            } else {
                if (!dv_readable(c->fd)) return 0;
                n = recv(c->fd, dst, need, MSG_DONTWAIT);
            }
            if (n == 0) return -DV_E_LOST;
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
                return -DV_E_LOST;
            }
            c->have += (uint32_t)n; c->rx_bytes += (uint32_t)n; c->last_rx = dv_now_ms();
            if ((uint32_t)n < need) continue;
        }
        if (c->have == DV_HEADER_SIZE) {
            dv_status s = dv_header_read(&c->msg, c->hdr);
            if (s != DV_OK) return -(int)s;
            bool sealed = (c->msg.flags & DV_FLAG_SEALED) != 0;
            if (sealed != c->sealed || c->msg.seq != c->rx_seq) return -DV_E_PROTOCOL;
            if (sealed ? c->msg.length < DV_TAG_SIZE : c->msg.length > DV_MAX_SMALL) return -DV_E_PROTOCOL;
            if (c->msg.length) continue;
        }
        c->msg_len = c->msg.length;
        if (c->sealed) {
            uint8_t nonce[24];
            make_nonce(nonce, c->rx_seq);
            c->msg_len -= DV_TAG_SIZE;
            if (crypto_aead_unlock(c->rx, c->rx + c->msg_len, c->rx_key, nonce,
                                   c->hdr, DV_HEADER_SIZE, c->rx, c->msg_len)) return -DV_E_PROTOCOL;
        }
        if (++c->rx_seq == 0) return -DV_E_PROTOCOL; // never reuse a nonce
        c->have = 0;
        return 1;
    }
}

static bool send_all(dv_conn *c, const uint8_t *p, uint32_t n) {
    if (c->pipe) {
        if (n > sizeof c->pipe->out - c->pipe->out_len) return false; // nobody is collecting it
        memcpy(c->pipe->out + c->pipe->out_len, p, n);
        c->pipe->out_len += n; c->tx_bytes += n;
        return true;
    }
    uint64_t deadline = dv_now_ms() + 4000;
    while (n) {
        ssize_t r = send(c->fd, p, n, MSG_NOSIGNAL);
        if (r > 0) { p += r; n -= (uint32_t)r; c->tx_bytes += (uint32_t)r; continue; }
        if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (dv_now_ms() > deadline) return false;
        dv_sleep_ms(1);
    }
    return true;
}

bool dv_conn_send(dv_conn *c, int type, uint16_t flags, uint32_t ts, uint8_t *buf, uint32_t len) {
    if ((c->fd < 0 && !c->pipe) || c->tx_seq == 0xFFFFFFFFu) return false;
    dv_header h = { DV_VERSION, (uint8_t)type, flags, c->tx_seq, ts, len };
    if (c->sealed) { h.flags |= DV_FLAG_SEALED; h.length += DV_TAG_SIZE; }
    uint8_t hdr[DV_HEADER_SIZE + DV_MAX_SMALL];
    dv_header_write(hdr, &h);
    if (c->sealed) {
        uint8_t nonce[24];
        make_nonce(nonce, c->tx_seq);
        crypto_aead_lock(buf, buf + len, c->tx_key, nonce, hdr, DV_HEADER_SIZE, buf, len);
    }
    c->tx_seq++;
    if (h.length <= DV_MAX_SMALL) { // one packet for small messages
        if (h.length) memcpy(hdr + DV_HEADER_SIZE, buf, h.length);
        return send_all(c, hdr, DV_HEADER_SIZE + h.length);
    }
    return send_all(c, hdr, DV_HEADER_SIZE) && send_all(c, buf, h.length);
}

