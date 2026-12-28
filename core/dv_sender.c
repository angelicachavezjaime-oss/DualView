#include "dv_sender.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define RECONNECT_MS 30000
#define PING_MS      1000
#define DEAD_MS      4000

typedef struct { uint8_t *mem; size_t cap; dv_nv12 img; uint64_t ts; bool full; } slot_t;
typedef struct { uint32_t id; uint64_t sent, captured; } flight_t;

struct dv_sender {
    dv_sender_config cfg;
    pthread_t thread;
    pthread_mutex_t mx;           // guards pending, stop, paused, stats
    int wake[2];
    bool stop, paused, running;
    slot_t pending, cur;
    dv_sender_stats st;
    int16_t mic[DV_AUDIO_SAMPLES * 5]; // under mx: at most 200 ms waiting
    size_t mic_n;
    dv_resampler resample;
    bool can_audio;
    // worker only from here on
    dv_conn c;
    uint8_t *rx, *tx, *prev;
    size_t prev_cap;
    dv_work work;
    dv_view view;
    bool view_dirty, viewer_paused, have_key;
    dv_rate rate;
    dv_adpcm adpcm;
    flight_t fly[DV_WINDOW];
    int inflight, last_q, rtt, latency;
    uint32_t next_id;
    dv_crop last_crop;
    uint64_t next_due, last_ping, last_change, last_overview, src_changed;
    dv_sender_state state;
};

static bool stopping(dv_sender *s) {
    pthread_mutex_lock(&s->mx); bool r = s->stop; pthread_mutex_unlock(&s->mx);
    return r;
}
static void set_state(dv_sender *s, dv_sender_state st, dv_status why, int left) {
    s->state = st;
    if (s->cfg.on_state) s->cfg.on_state(s->cfg.ctx, st, why, left);
}
static void poke(dv_sender *s) { ssize_t r = write(s->wake[1], "x", 1); (void)r; }
static void drain(dv_sender *s) { char b[64]; while (read(s->wake[0], b, sizeof b) > 0) {} }
static void wait_ms(dv_sender *s, int ms) {
    struct pollfd p = { s->wake[0], POLLIN, 0 };
    uint64_t end = dv_now_ms() + (uint64_t)ms, now;
    while (!stopping(s) && (now = dv_now_ms()) < end) { poll(&p, 1, (int)(end - now)); drain(s); }
}

static dv_status open_socket(dv_sender *s) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(s->cfg.port);
    if (inet_pton(AF_INET, s->cfg.host, &a.sin_addr) != 1) return DV_E_UNREACHABLE;
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1, buf = 64 * 1024;
    if (fd < 0) return DV_E_INTERNAL;
    dv_set_nonblocking(fd);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf); // short queue = low latency
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS) { close(fd); return DV_E_UNREACHABLE; }
    uint64_t end = dv_now_ms() + 4000;
    for (;;) {
        struct pollfd p[2] = { { fd, POLLOUT, 0 }, { s->wake[0], POLLIN, 0 } };
        poll(p, 2, 200);
        drain(s);
        if (p[0].revents) break;
        if (stopping(s) || dv_now_ms() > end) { close(fd); return stopping(s) ? DV_E_USER_STOPPED : DV_E_UNREACHABLE; }
    }
    int err = 0; socklen_t l = sizeof err;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l);
    if (err) { close(fd); return DV_E_UNREACHABLE; }
    dv_conn_init(&s->c, fd, s->rx);
    return DV_OK;
}

// Waits for one message; skips PING and answers it. timeout 0 = until stopped.
static dv_status wait_msg(dv_sender *s, int type, int timeout) {
    uint64_t start = dv_now_ms(), ping = start;
    for (;;) {
        int r = dv_conn_recv(&s->c);
        if (r < 0) return (dv_status)-r;
        if (r == 1) {
            if (s->c.msg.type == type) return DV_OK;
            if (s->c.msg.type == DV_DISCONNECT && s->c.sealed && s->c.msg_len == 1) return (dv_status)s->rx[0];
            if (s->c.msg.type != DV_PING || !s->c.sealed) return DV_E_PROTOCOL;
            continue;
        }
        if (stopping(s)) return DV_E_USER_STOPPED;
        uint64_t now = dv_now_ms();
        if (timeout && now - start > (uint64_t)timeout) return DV_E_LOST;
        if (s->c.sealed && now - ping >= PING_MS) {
            uint8_t b[4 + DV_TAG_SIZE] = {0};
            ping = now;
            if (!dv_conn_send(&s->c, DV_PING, 0, (uint32_t)now, b, 4)) return DV_E_LOST;
        }
        struct pollfd p[2] = { { s->c.fd, POLLIN, 0 }, { s->wake[0], POLLIN, 0 } };
        poll(p, 2, 200);
        drain(s);
    }
}

static dv_status handshake(dv_sender *s, bool resume, int *left) {
    uint8_t hc[DV_HELLO_C_SIZE + DV_TAG_SIZE] = {0}, hs[DV_HELLO_S_SIZE], b[64];
    dv_kx kx; dv_keys k;
    bool paired = s->have_key;
    const uint8_t *secret = paired ? s->cfg.pair_key : (const uint8_t *)s->cfg.code;
    *left = -1;
    if (!dv_kx_start(&kx, paired ? DV_AUTH_PAIRED : DV_AUTH_CODE, secret, paired ? 32 : 6)) return DV_E_INTERNAL;
    hc[0] = paired ? DV_AUTH_PAIRED : DV_AUTH_CODE; hc[1] = (uint8_t)s->cfg.purpose; hc[2] = resume;
    memcpy(hc + 4, s->cfg.client_id, 16);
    memcpy(hc + 20, s->cfg.name, 32);
    memcpy(hc + 52, kx.pub, 32);
    if (!dv_random(hc + 84, 16)) return DV_E_INTERNAL;
    if (!dv_conn_send(&s->c, DV_HELLO, 0, (uint32_t)dv_now_ms(), hc, DV_HELLO_C_SIZE)) return DV_E_LOST;
    dv_status r = wait_msg(s, DV_HELLO, 10000);
    if (r != DV_OK) return r;
    if (s->c.msg_len != DV_HELLO_S_SIZE) return DV_E_PROTOCOL;
    memcpy(hs, s->rx, DV_HELLO_S_SIZE);
    if (hs[0] != DV_OK) return (dv_status)hs[0];
    if (!dv_kx_finish(&kx, hs + 36, hc, hs, &k)) return DV_E_PROTOCOL;
    memcpy(b, k.mac_c, 32);
    if (!dv_conn_send(&s->c, DV_AUTH, 0, (uint32_t)dv_now_ms(), b, 32)) return DV_E_LOST;
    if ((r = wait_msg(s, DV_AUTH_RESULT, 10000)) != DV_OK) return r;
    if (s->c.msg_len != DV_RESULT_SIZE) return DV_E_PROTOCOL;
    if (s->rx[0] != DV_PENDING) { *left = s->rx[1]; return s->rx[0] >= DV_E_WRONG_CODE ? (dv_status)s->rx[0] : DV_E_PROTOCOL; }
    if (!dv_equal32(s->rx + 4, k.mac_s)) return DV_E_PROTOCOL; // not the 3DS we paired with
    dv_conn_seal(&s->c, k.c2s, k.s2c);
    dv_wipe(&k, sizeof k);
    if (!resume && s->cfg.purpose == DV_PURPOSE_STREAM) set_state(s, DV_S_APPROVAL, DV_PENDING, -1);
    if ((r = wait_msg(s, DV_AUTH_RESULT, 70000)) != DV_OK) return r;
    if (s->c.msg_len != DV_RESULT_SIZE) return DV_E_PROTOCOL;
    r = (dv_status)s->rx[0];
    if (r != DV_APPROVED && r != DV_PAIRED_OK) return r >= DV_E_WRONG_CODE ? r : DV_E_PROTOCOL;
    memcpy(s->cfg.pair_key, s->rx + 4, 32);
    s->have_key = true;
    char name[DV_NAME_SIZE];
    memcpy(name, hs + 4, DV_NAME_SIZE); name[DV_NAME_SIZE - 1] = 0;
    if (s->cfg.on_paired) s->cfg.on_paired(s->cfg.ctx, s->cfg.pair_key, name);
    return r;
}

// true if any pixel moved by more than sensor-free compression noise
static bool changed(dv_sender *s, const dv_yuv *im) {
    size_t n = (size_t)im->w * (size_t)im->h * 3 / 2;
    if (s->prev_cap < n) {
        uint8_t *m = realloc(s->prev, n);
        if (!m) return true;
        s->prev = m; s->prev_cap = n;
        memcpy(m, im->y, n);
        return true;
    }
    bool diff = memcmp(s->prev, im->y, n) != 0;
    if (diff) memcpy(s->prev, im->y, n);
    return diff;
}

static bool send_frame(dv_sender *s, const dv_yuv *im, const dv_crop *crop, bool overview, int q, uint64_t captured) {
    size_t room = DV_MAX_FRAME - DV_FRAME_META - DV_TAG_SIZE, n = 0;
    for (; q >= 10; q -= 10) if ((n = dv_jpeg_encode(im, q, s->tx + DV_FRAME_META, room))) break;
    if (!n) return true; // cannot happen at these sizes, but never fatal
    int w, h;
    dv_oriented_size(&s->cur.img, &w, &h);
    dv_frame_meta m = { ++s->next_id, (uint16_t)w, (uint16_t)h, *crop, s->view.mode, overview, (uint8_t)q,
                        (uint8_t)s->rate.fps, (uint16_t)(s->latency > 65535 ? 65535 : s->latency) };
    dv_meta_write(s->tx, &m);
    uint64_t now = dv_now_ms(), before = s->c.tx_bytes;
    if (!dv_conn_send(&s->c, DV_FRAME, 0, (uint32_t)captured, s->tx, (uint32_t)(DV_FRAME_META + n))) return false;
    s->fly[s->inflight++] = (flight_t){ m.id, now, captured };
    pthread_mutex_lock(&s->mx);
    s->st.sent++; s->st.quality = q; s->st.fps_cap = s->rate.fps; s->st.bytes += s->c.tx_bytes - before;
    pthread_mutex_unlock(&s->mx);
    return true;
}

static dv_status handle(dv_sender *s) {
    const uint8_t *p = s->rx; uint32_t n = s->c.msg_len; uint64_t now = dv_now_ms();
    switch (s->c.msg.type) {
    case DV_ACK:
        if (n != 12) return DV_E_PROTOCOL;
        for (int i = 0; i < s->inflight; i++) if (s->fly[i].id == dv_get32(p)) {
            int ms = (int)(now - s->fly[i].sent);
            s->latency = (int)(now - s->fly[i].captured) - s->rtt / 2;
            if (s->latency < 0) s->latency = 0;
            dv_rate_ack(&s->rate, ms);
            s->fly[i] = s->fly[--s->inflight];
            pthread_mutex_lock(&s->mx);
            s->st.acked++; s->st.ack_ms = (int)s->rate.avg_ms; s->st.latency_ms = s->latency;
            pthread_mutex_unlock(&s->mx);
            break;
        }
        return DV_OK;
    case DV_VIEW_CHANGE:
        if (n != 8 || p[0] >= DV_MODE_END || p[1] >= DV_PRESET_END) return DV_E_PROTOCOL;
        if (p[1] != s->view.preset) dv_rate_init(&s->rate, p[1], s->rate.fps_max);
        s->view = (dv_view){ p[0], p[1], dv_get16(p + 2), dv_get16(p + 4), dv_get16(p + 6) };
        s->view_dirty = true;
        return DV_OK;
    case DV_CONFIG:
        if (n != 4) return DV_E_PROTOCOL;
        pthread_mutex_lock(&s->mx); s->can_audio = p[3] & DV_CAN_AUDIO; pthread_mutex_unlock(&s->mx);
        if (p[2] >= 5 && p[2] < s->rate.fps_max) { s->rate.fps_max = p[2]; if (s->rate.fps > p[2]) s->rate.fps = p[2]; }
        return DV_OK;
    case DV_PAUSE:
        if (n != 1) return DV_E_PROTOCOL;
        s->viewer_paused = p[0] != 0;
        s->view_dirty = true;
        set_state(s, s->viewer_paused ? DV_S_PAUSED : DV_S_STREAMING, DV_OK, -1);
        return DV_OK;
    case DV_PING:
        if (n != 4) return DV_E_PROTOCOL;
        if (s->c.msg.flags & DV_FLAG_REPLY) { s->rtt = (int)((uint32_t)now - dv_get32(p)); return DV_OK; }
        uint8_t b[4 + DV_TAG_SIZE];
        memcpy(b, p, 4);
        return dv_conn_send(&s->c, DV_PING, DV_FLAG_REPLY, (uint32_t)now, b, 4) ? DV_OK : DV_E_LOST;
    case DV_DISCONNECT:
        return n == 1 && p[0] >= DV_E_WRONG_CODE && p[0] <= DV_E_INTERNAL ? (dv_status)p[0] : DV_E_VIEWER_STOPPED;
    default: return DV_E_PROTOCOL;
    }
}

static bool send_audio(dv_sender *s, bool wanted) {
    int16_t pcm[DV_AUDIO_SAMPLES];
    for (;;) {
        pthread_mutex_lock(&s->mx);
        if (!wanted) s->mic_n = 0;
        bool have = s->mic_n >= DV_AUDIO_SAMPLES;
        if (have) {
            memcpy(pcm, s->mic, sizeof pcm);
            s->mic_n -= DV_AUDIO_SAMPLES;
            memmove(s->mic, s->mic + DV_AUDIO_SAMPLES, s->mic_n * 2);
        }
        pthread_mutex_unlock(&s->mx);
        if (!have) return true;
        uint8_t b[DV_AUDIO_SIZE + DV_TAG_SIZE];
        dv_adpcm_encode(&s->adpcm, pcm, b);
        if (!dv_conn_send(&s->c, DV_AUDIO, 0, (uint32_t)dv_now_ms(), b, DV_AUDIO_SIZE)) return false;
    }
}

static dv_status stream(dv_sender *s) {
    bool sent_pause = false;
    pthread_mutex_lock(&s->mx); s->mic_n = 0; s->can_audio = false; pthread_mutex_unlock(&s->mx);
    s->inflight = 0; s->view_dirty = true; s->viewer_paused = false; s->rtt = 0;
    s->last_overview = 0; s->src_changed = dv_now_ms(); s->last_ping = 0; s->next_due = 0;
    dv_rate_init(&s->rate, s->view.preset, s->cfg.fps_max ? s->cfg.fps_max : 30);
    set_state(s, DV_S_STREAMING, DV_OK, -1);
    for (;;) {
        int r;
        while ((r = dv_conn_recv(&s->c)) == 1) { dv_status e = handle(s); if (e != DV_OK) return e; }
        if (r < 0) return (dv_status)-r;
        uint64_t now = dv_now_ms();
        if (now - s->c.last_rx > DEAD_MS) return DV_E_LOST;
        pthread_mutex_lock(&s->mx);
        bool stop = s->stop, paused = s->paused, fresh = false;
        pthread_mutex_unlock(&s->mx);
        if (stop) return DV_E_USER_STOPPED;
        if (paused != sent_pause) {
            uint8_t b[1 + DV_TAG_SIZE] = { paused };
            if (!dv_conn_send(&s->c, DV_PAUSE, 0, (uint32_t)now, b, 1)) return DV_E_LOST;
            sent_pause = paused;
            set_state(s, paused || s->viewer_paused ? DV_S_PAUSED : DV_S_STREAMING, DV_OK, -1);
        }
        if (now - s->last_ping >= PING_MS) {
            uint8_t b[4 + DV_TAG_SIZE];
            dv_put32(b, (uint32_t)now);
            if (!dv_conn_send(&s->c, DV_PING, 0, (uint32_t)now, b, 4)) return DV_E_LOST;
            s->last_ping = now;
        }
        if (!send_audio(s, !paused && !s->viewer_paused)) return DV_E_LOST;
        int timeout = (int)(s->last_ping + PING_MS - now);
        bool can = !paused && !s->viewer_paused && s->inflight < DV_WINDOW;
        if (can && now < s->next_due) { can = false; if ((int)(s->next_due - now) < timeout) timeout = (int)(s->next_due - now); }
        if (can) {
            pthread_mutex_lock(&s->mx);
            if (s->pending.full) { slot_t t = s->cur; s->cur = s->pending; s->pending = t; s->pending.full = false; fresh = true; }
            pthread_mutex_unlock(&s->mx);
        }
        if (can && s->cur.full) {
            int w, h; dv_yuv im;
            dv_oriented_size(&s->cur.img, &w, &h);
            bool refine = !fresh && !s->view_dirty && s->last_q < s->rate.q_max && now - s->last_change > 400;
            if (fresh || s->view_dirty || refine) {
                dv_crop c = dv_view_compute(&s->view, w, h);
                bool moved = memcmp(&c, &s->last_crop, sizeof c) != 0;
                if (!dv_render(&s->cur.img, &c, &im, &s->work)) return DV_E_INTERNAL;
                bool diff = changed(s, &im);
                if (fresh && diff) s->src_changed = now;
                if (diff || moved || s->view_dirty || refine) {
                    int q = refine ? s->rate.q_max : s->rate.quality;
                    if (!send_frame(s, &im, &c, false, q, fresh ? s->cur.ts : now)) return DV_E_LOST;
                    s->last_q = q; s->last_crop = c; s->view_dirty = false;
                    if (!refine) s->last_change = now;
                    uint64_t base = s->next_due + 50 > now ? s->next_due : now;
                    s->next_due = base + (uint64_t)(1000 / s->rate.fps);
                } else {
                    pthread_mutex_lock(&s->mx); s->st.skipped++; pthread_mutex_unlock(&s->mx);
                    s->next_due = now + 1000 / 30;
                }
            }
            // minimap picture while zoomed in
            bool cropped = s->last_crop.w < w || s->last_crop.h < h;
            if (cropped && s->inflight < DV_WINDOW && (!s->last_overview || (now - s->last_overview > 2000 && s->src_changed > s->last_overview))) {
                dv_crop c = dv_overview_compute(w, h);
                if (!dv_render(&s->cur.img, &c, &im, &s->work)) return DV_E_INTERNAL;
                if (!send_frame(s, &im, &c, true, 40, now)) return DV_E_LOST;
                s->last_overview = now;
            }
            if (s->last_q < s->rate.q_max && timeout > 100) timeout = 100;
        }
        struct pollfd p[2] = { { s->c.fd, POLLIN, 0 }, { s->wake[0], POLLIN, 0 } };
        poll(p, 2, timeout < 0 ? 0 : !can && timeout > 100 ? 100 : timeout);
        drain(s);
    }
}

static void *worker(void *arg) {
    dv_sender *s = arg;
    dv_status r;
    int left = -1;
    bool resume = false;
    uint64_t lost_at = 0;
    set_state(s, DV_S_CONNECTING, DV_OK, -1);
    for (;;) {
        r = open_socket(s);
        if (r == DV_OK) r = handshake(s, resume, &left);
        if (r == DV_PAIRED_OK) break;
        if (r == DV_APPROVED) { r = stream(s); if (r == DV_E_LOST) lost_at = dv_now_ms(); resume = true; }
        if (s->c.fd >= 0) {
            if (r == DV_E_USER_STOPPED && s->c.sealed) {
                uint8_t b[1 + DV_TAG_SIZE] = { DV_E_USER_STOPPED };
                dv_conn_send(&s->c, DV_DISCONNECT, 0, 0, b, 1);
            }
            dv_conn_close(&s->c);
        }
        bool retry = resume && (r == DV_E_LOST || r == DV_E_UNREACHABLE || r == DV_E_BUSY);
        if (!retry) break;
        if (dv_now_ms() - lost_at > RECONNECT_MS) { r = DV_E_LOST; break; }
        set_state(s, DV_S_RECONNECTING, DV_E_LOST, -1);
        wait_ms(s, 1000);
        if (stopping(s)) { r = DV_E_USER_STOPPED; break; }
    }
    dv_conn_close(&s->c);
    pthread_mutex_lock(&s->mx); s->running = false; pthread_mutex_unlock(&s->mx);
    set_state(s, DV_S_ENDED, r, left);
    return NULL;
}

dv_sender *dv_sender_start(const dv_sender_config *cfg) {
    dv_sender *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->cfg = *cfg;
    s->c.fd = -1;
    s->have_key = cfg->auth_mode == DV_AUTH_PAIRED;
    s->rx = malloc(DV_MAX_FRAME); s->tx = malloc(DV_MAX_FRAME);
    s->view = (dv_view){ DV_FIT, DV_BALANCED, 256, 32768, 32768 };
    s->running = true;
    if (!s->rx || !s->tx || pipe(s->wake)) { free(s->rx); free(s->tx); free(s); return NULL; }
    dv_set_nonblocking(s->wake[0]); dv_set_nonblocking(s->wake[1]);
    pthread_mutex_init(&s->mx, NULL);
    if (pthread_create(&s->thread, NULL, worker, s)) {
        close(s->wake[0]); close(s->wake[1]); free(s->rx); free(s->tx); free(s);
        return NULL;
    }
    return s;
}

bool dv_sender_submit(dv_sender *s, const dv_nv12 *im) {
    if (!im->y || !im->uv || im->w < 16 || im->h < 16 || im->w > 8192 || im->h > 8192) return false;
    size_t rows = (size_t)im->h, crow = (size_t)(im->h / 2), w = (size_t)(im->w & ~1), need = w * (rows + crow);
    pthread_mutex_lock(&s->mx);
    slot_t *p = &s->pending;
    if (!s->running || s->paused) { pthread_mutex_unlock(&s->mx); return false; }
    if (p->cap < need) {
        free(p->mem); // rotation or a new device size: never hold both
        p->mem = malloc(need); p->cap = p->mem ? need : 0; p->full = false;
        if (!p->mem) { pthread_mutex_unlock(&s->mx); return false; }
    }
    if (p->full) s->st.replaced++;
    for (size_t i = 0; i < rows; i++) memcpy(p->mem + i * w, im->y + i * (size_t)im->y_stride, w);
    for (size_t i = 0; i < crow; i++) memcpy(p->mem + (rows + i) * w, im->uv + i * (size_t)im->uv_stride, w);
    p->img = *im;
    p->img.w = (int)w; p->img.y = p->mem; p->img.uv = p->mem + rows * w;
    p->img.y_stride = p->img.uv_stride = (int)w;
    p->ts = dv_now_ms(); p->full = true;
    pthread_mutex_unlock(&s->mx);
    poke(s);
    return true;
}

void dv_sender_submit_audio(dv_sender *s, const dv_pcm *pcm) {
    int16_t out[2048];
    size_t frame = (size_t)(pcm->bits / 8 * pcm->channels), bytes = pcm->bytes;
    if (!frame) return;
    bool full = false;
    pthread_mutex_lock(&s->mx);
    for (const uint8_t *d = pcm->data; s->can_audio && bytes >= frame;) {
        dv_pcm part = *pcm;
        part.data = d;
        part.bytes = bytes > frame * 1000 ? frame * 1000 : bytes; // at most 4000 out from 4 kHz
        if (pcm->rate < 8000) part.bytes = bytes > frame * 500 ? frame * 500 : bytes;
        size_t n = dv_resample(&s->resample, &part, out, 2048), room = sizeof s->mic / 2;
        if (s->mic_n + n > room) { // too far behind: keep the newest sound
            size_t drop = s->mic_n + n - room;
            memmove(s->mic, s->mic + drop, (s->mic_n - drop) * 2);
            s->mic_n -= drop;
        }
        memcpy(s->mic + s->mic_n, out, n * 2);
        s->mic_n += n; d += part.bytes; bytes -= part.bytes;
    }
    full = s->mic_n >= DV_AUDIO_SAMPLES;
    pthread_mutex_unlock(&s->mx);
    if (full) poke(s);
}

void dv_sender_pause(dv_sender *s, bool v) {
    pthread_mutex_lock(&s->mx); s->paused = v; pthread_mutex_unlock(&s->mx);
    poke(s);
}
void dv_sender_get_stats(dv_sender *s, dv_sender_stats *o) {
    pthread_mutex_lock(&s->mx); *o = s->st; pthread_mutex_unlock(&s->mx);
}
bool dv_sender_running(dv_sender *s) {
    pthread_mutex_lock(&s->mx); bool r = s->running; pthread_mutex_unlock(&s->mx);
    return r;
}
void dv_sender_stop(dv_sender *s) {
    pthread_mutex_lock(&s->mx); s->stop = true; pthread_mutex_unlock(&s->mx);
    poke(s);
    pthread_join(s->thread, NULL);
    close(s->wake[0]); close(s->wake[1]);
    pthread_mutex_destroy(&s->mx);
    dv_wipe(&s->cfg, sizeof s->cfg);
    free(s->pending.mem); free(s->cur.mem); free(s->work.mem); free(s->prev); free(s->rx); free(s->tx);
    free(s);
}
