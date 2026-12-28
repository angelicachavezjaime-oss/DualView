// Unit and loopback tests for the shared core. Build and run: make -C tools test
#include "../core/dv_local.h"
#include "../core/dv_sender.h"
#include "../core/dv_server.h"
#include "scene.h"
#include <arpa/inet.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <jpeglib.h>
#include <sys/socket.h>
#include <unistd.h>
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("  FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint8_t *decode(const uint8_t *j, size_t n, int *w, int *h) {
    struct jpeg_decompress_struct d; struct jpeg_error_mgr e;
    d.err = jpeg_std_error(&e); jpeg_create_decompress(&d);
    jpeg_mem_src(&d, j, n); jpeg_read_header(&d, TRUE); d.out_color_space = JCS_RGB;
    jpeg_start_decompress(&d);
    *w = (int)d.output_width; *h = (int)d.output_height;
    uint8_t *o = malloc((size_t)(*w * *h * 3));
    while (d.output_scanline < d.output_height) { uint8_t *r = o + d.output_scanline * d.output_width * 3; jpeg_read_scanlines(&d, &r, 1); }
    jpeg_finish_decompress(&d); jpeg_destroy_decompress(&d);
    CHECK(e.num_warnings == 0);
    return o;
}
static bool near(const uint8_t *p, int r, int g, int b, int tol) { return abs(p[0]-r) <= tol && abs(p[1]-g) <= tol && abs(p[2]-b) <= tol; }

static void test_image(void) {
    printf("image pipeline\n");
    dv_work wk = {0}; static uint8_t jpg[DV_MAX_FRAME];
    const int orient[4] = { 1, 3, 6, 8 };
    for (int k = 0; k < 4; k++) {
        // build the buffer the way a rotated device would, so the oriented result is always upright
        scene_t up = sc_new(600, 1200); sc_draw(&up, -1);
        int o = orient[k]; scene_t b = o >= 5 ? sc_new(1200, 600) : sc_new(600, 1200);
        for (int y = 0; y < 1200; y++) for (int x = 0; x < 600; x++) {
            int bx = o == 1 ? x : o == 3 ? 599 - x : o == 6 ? y : 1199 - y;
            int by = o == 1 ? y : o == 3 ? 1199 - y : o == 6 ? 599 - x : x;
            b.mem[by * b.w + bx] = up.mem[y * 600 + x];
            memcpy(b.mem + b.w * b.h + by / 2 * b.w + (bx & ~1), up.mem + 600 * 1200 + y / 2 * 600 + (x & ~1), 2);
        }
        b.img.orientation = o;
        int W, H; dv_oriented_size(&b.img, &W, &H); CHECK(W == 600 && H == 1200);
        dv_view v = { DV_FIT, 0, 256, 32768, 32768 }; dv_crop c = dv_view_compute(&v, W, H); dv_yuv im;
        CHECK(c.out_w == 120 && c.out_h == 240 && c.w == 600);
        CHECK(dv_render(&b.img, &c, &im, &wk));
        size_t n = dv_jpeg_encode(&im, 90, jpg, sizeof jpg); int w, h; uint8_t *rgb = decode(jpg, n, &w, &h);
        CHECK(w == 120 && h == 240);
        CHECK(near(rgb + (5 * w + 5) * 3, 254, 0, 0, 12));              // red top left
        CHECK(near(rgb + (5 * w + w - 6) * 3, 0, 255, 2, 14));           // green top right
        // crop keeps orientation: zoom to the top-right corner
        v = (dv_view){ DV_ZOOM, 0, 1024, 65535, 0 }; c = dv_view_compute(&v, W, H);
        CHECK(c.x + c.w == 600 && c.y == 0);
        CHECK(dv_render(&b.img, &c, &im, &wk));
        n = dv_jpeg_encode(&im, 90, jpg, sizeof jpg); free(rgb); rgb = decode(jpg, n, &w, &h);
        CHECK(near(rgb + (8 * w + w - 8) * 3, 0, 255, 2, 14));
        free(rgb); free(b.mem); free(up.mem);
    }
    // video-range BT.709 in, correct colours out
    const int cols[6][3] = { {255,0,0},{0,255,0},{0,0,255},{255,255,255},{128,128,128},{200,120,40} };
    for (int k = 0; k < 6; k++) {
        double r = cols[k][0], g = cols[k][1], b = cols[k][2], y = .2126*r+.7152*g+.0722*b;
        scene_t s = sc_new(320, 320);
        memset(s.mem, (int)lrint(16 + y * 219 / 255), 320 * 320);
        for (int i = 0; i < 320 * 160; i += 2) { s.mem[320*320+i] = (uint8_t)lrint(128 + (b-y)/1.8556*224/255); s.mem[320*320+i+1] = (uint8_t)lrint(128 + (r-y)/1.5748*224/255); }
        s.img.full_range = false; s.img.bt709 = true;
        dv_crop c = { 0, 0, 320, 320, 64, 64 }; dv_yuv im; CHECK(dv_render(&s.img, &c, &im, &wk));
        size_t n = dv_jpeg_encode(&im, 95, jpg, sizeof jpg); int w, h; uint8_t *rgb = decode(jpg, n, &w, &h);
        if (!near(rgb + (20*64+20)*3, cols[k][0], cols[k][1], cols[k][2], 6)) printf("  colour %d gave %d,%d,%d\n", k, rgb[3900], rgb[3901], rgb[3902]);
        CHECK(near(rgb + (20*64+20)*3, cols[k][0], cols[k][1], cols[k][2], 6)); free(rgb); free(s.mem);
    }
    // encoder accuracy on noise-like content and odd MCU sizes
    for (int w = 16; w <= 400; w += 38) {
        int h = 34 + w / 4 * 2; if (h > 240) h = 240;
        uint8_t *m = malloc((size_t)(w*h*3)); dv_yuv im = { w, h, m, m + w*h, m + w*h + w*h/4 };
        srand(1); for (int i = 0; i < w*h; i++) m[i] = (uint8_t)(128 + 60*sin(i*.05) + rand()%30); memset(m + w*h, 128, (size_t)(w*h/2));
        size_t n = dv_jpeg_encode(&im, 95, jpg, sizeof jpg); int dw, dh; uint8_t *rgb = decode(jpg, n, &dw, &dh); double err = 0;
        CHECK(dw == w && dh == h);
        for (int i = 0; i < w*h; i++) { double d = rgb[i*3] - m[i]; err += d*d; }
        CHECK(err / (w*h) < 12); free(rgb); free(m);
    }
    dv_yuv big; uint8_t *m = malloc(400*240*3); for (int i = 0; i < 400*240*3; i++) m[i] = (uint8_t)rand();
    big = (dv_yuv){ 400, 240, m, m + 96000, m + 120000 };
    CHECK(dv_jpeg_encode(&big, 95, jpg, 5000) == 0); free(m); // never writes past cap
    free(wk.mem);
}

static void test_views(void) {
    printf("view maths\n");
    const int sizes[][2] = { {1290,2796},{2796,1290},{1668,2388},{2752,2064},{750,1334},{64,3000},{3000,64} };
    for (int i = 0; i < 7; i++) for (int m = 0; m < DV_MODE_END; m++) for (int z = 0; z <= 2000; z += 90) for (int c = 0; c <= 65535; c += 13107) {
        int W = sizes[i][0], H = sizes[i][1];
        dv_view v = { (uint8_t)m, 0, (uint16_t)z, (uint16_t)c, (uint16_t)(65535 - c) }, a;
        dv_crop r = dv_view_compute(&v, W, H); a = v; dv_crop r2 = dv_view_compute(&a, W, H);
        dv_frame_meta f = { 1, (uint16_t)W, (uint16_t)H, r, (uint8_t)m, 0, 50, 30, 0 }, g; uint8_t b[40] = {0};
        dv_meta_write(b, &f);
        if (!dv_meta_read(&g, b, sizeof b)) { CHECK(!"view gives a frame the viewer accepts"); return; }
        if (abs(r.x - r2.x) > 1 || abs(r.y - r2.y) > 1 || r.w != r2.w) { CHECK(!"stable"); return; }
        if (m != DV_FIT && m != DV_SIDEWAYS && W < 3000 && H < 3000) {
            double asp = (double)r.w / r.h * r.out_h / r.out_w; if (fabs(asp - 1) > .03) { printf("%d %d mode %d %f\n", W, H, m, asp); CHECK(!"aspect kept"); return; }
        }
    }
    CHECK(1);
}

static void test_audio(void) {
    printf("microphone\n");
    for (int kind = 0; kind < 5; kind++) { // same tone in every layout iOS might use
        int rate = kind == 3 ? 44100 : kind == 4 ? 8000 : 48000, ch = kind == 1 ? 2 : 1; bool fl = kind == 2, be = kind == 1 || kind == 3;
        static uint8_t raw[48000 * 4]; size_t bytes = 0;
        for (int i = 0; i < rate; i++) for (int c = 0; c < ch; c++) {
            double v = sin(6.283185307 * 440 * i / rate) * .4; uint32_t u; int sz = fl ? 4 : 2;
            if (fl) { float f = (float)v; memcpy(&u, &f, 4); } else u = (uint16_t)(int16_t)lrint(v * 32767);
            for (int b = 0; b < sz; b++) raw[bytes + (size_t)(be ? sz - 1 - b : b)] = (uint8_t)(u >> (8 * b));
            bytes += (size_t)sz;
        }
        dv_resampler rs = {0}; static int16_t out[17000]; size_t n = 0, fr = (size_t)(ch * (fl ? 4 : 2)) * 480;
        for (size_t o = 0; o < bytes; o += fr) { dv_pcm p = { raw + o, bytes - o < fr ? bytes - o : fr, rate, ch, fl ? 32 : 16, fl, be }; n += dv_resample(&rs, &p, out + n, 17000 - n); }
        CHECK(n >= 15990 && n <= 16010);
        dv_adpcm st = {0}; double sig = 0, err = 0; int cross = 0; int16_t last = 0;
        for (size_t o = 0; o + DV_AUDIO_SAMPLES <= n; o += DV_AUDIO_SAMPLES) { uint8_t b[DV_AUDIO_SIZE]; int16_t d[DV_AUDIO_SAMPLES]; dv_adpcm_encode(&st, out + o, b); CHECK(dv_adpcm_decode(b, sizeof b, d));
            for (int i = 0; i < DV_AUDIO_SAMPLES; i++) { double e = d[i] - out[o + (size_t)i]; if (o) { err += e * e; sig += (double)out[o + (size_t)i] * out[o + (size_t)i]; } if (d[i] > 2000) { cross += last < 0; last = 1; } else if (d[i] < -2000) last = -1; } }
        if (cross < 435 || cross > 445) printf("  kind %d: %d crossings, %.0f:1\n", kind, cross, sig / err); CHECK(cross >= 435 && cross <= 445); CHECK(sig / err > 300); // 440 Hz, better than 25 dB
    }
    uint8_t bad[DV_AUDIO_SIZE] = { 0, 0, 200 }; int16_t d[DV_AUDIO_SAMPLES]; CHECK(!dv_adpcm_decode(bad, sizeof bad, d)); CHECK(!dv_adpcm_decode(bad, 5, d));
    dv_resampler rs = {0}; dv_pcm p = { bad, 100, 48000, 0, 16, false, false }; CHECK(dv_resample(&rs, &p, d, 10) == 0);
}

static void test_rate(void) {
    printf("rate control\n");
    dv_rate r; dv_rate_init(&r, DV_BALANCED, 30);
    int q_floor_at = 0, fps_drop_at = 0;
    for (int i = 1; i < 200; i++) { dv_rate_ack(&r, 300); if (!q_floor_at && r.quality == r.q_min) q_floor_at = i; if (!fps_drop_at && r.fps < 30) fps_drop_at = i; }
    CHECK(q_floor_at && fps_drop_at > q_floor_at && r.fps == 8 && r.quality == 30);
    for (int i = 0; i < 600; i++) dv_rate_ack(&r, 40);
    CHECK(r.fps == 30 && r.quality == 50);
}

// ---- loopback viewer running on its own thread, like the 3DS network thread
typedef struct {
    volatile int sounds; dv_server s; pthread_t th; pthread_mutex_t mx; volatile bool stop, stall;
    volatile int frames, overviews, auto_yes, slow_ms, maxq; dv_frame_meta last; int w, h;
    uint8_t *spare; struct { uint32_t id, ts; uint64_t due; } q[8]; int nq;
} viewer_t;
static uint8_t *got(void *ctx, const dv_frame_meta *m, uint32_t ts, uint8_t *buf, uint32_t len) {
    viewer_t *v = ctx; int w, h; uint8_t *rgb = decode(buf + DV_FRAME_META, len - DV_FRAME_META, &w, &h); free(rgb);
    CHECK(w == m->crop.out_w && h == m->crop.out_h);
    v->w = w; v->h = h; if (m->overview) v->overviews++; else { v->last = *m; v->frames++; }
    v->q[v->nq].id = m->id; v->q[v->nq].ts = ts; v->q[v->nq++].due = dv_now_ms() + (uint64_t)v->slow_ms;
    if (v->nq > v->maxq) v->maxq = v->nq;
    uint8_t *n = v->spare; v->spare = buf; return n;
}
static void got_audio(void *ctx, const uint8_t *d, uint32_t n) { int16_t o[DV_AUDIO_SAMPLES]; CHECK(dv_adpcm_decode(d, n, o)); ((viewer_t *)ctx)->sounds++; }
static void *vloop(void *a) {
    viewer_t *v = a;
    while (!v->stop) {
        pthread_mutex_lock(&v->mx);
        if (!v->stall) {
            dv_server_tick(&v->s);
            if (v->auto_yes && v->s.state == DV_V_APPROVE) dv_server_approve(&v->s, v->auto_yes == 1);
            while (v->nq && dv_now_ms() >= v->q[0].due) { dv_server_ack(&v->s, v->q[0].id, v->q[0].ts, 5, true); memmove(v->q, v->q + 1, sizeof v->q[0] * (size_t)--v->nq); }
        }
        pthread_mutex_unlock(&v->mx); dv_sleep_ms(1);
    }
    return NULL;
}
static viewer_t *viewer(uint16_t port) {
    viewer_t *v = calloc(1, sizeof *v); v->spare = malloc(DV_MAX_FRAME); pthread_mutex_init(&v->mx, NULL);
    CHECK(dv_server_init(&v->s, malloc(DV_MAX_FRAME), "Test 3DS", false)); v->s.on_frame = got; if (port != 5061) v->s.on_audio = got_audio; v->s.ctx = v; v->auto_yes = 1;
    CHECK(dv_server_listen(&v->s, port)); pthread_create(&v->th, NULL, vloop, v); return v;
}
static void viewer_free(viewer_t *v) { v->stop = true; pthread_join(v->th, NULL); dv_server_net_down(&v->s); free(v->s.c.rx); free(v->spare); free(v); }
typedef struct { volatile int state, status, left, approvals, reconnects; uint8_t key[32]; volatile bool paired; } log_t;
static void st(void *c, dv_sender_state s, dv_status e, int left) { log_t *l = c; l->state = s; l->status = e; l->left = left; if (s == DV_S_APPROVAL) l->approvals++; if (s == DV_S_RECONNECTING) l->reconnects++; }
static void pr(void *c, const uint8_t k[32], const char *n) { log_t *l = c; memcpy(l->key, k, 32); l->paired = !strcmp(n, "Test 3DS"); }
static dv_sender_config conf(uint16_t port, const char *code, log_t *l) {
    dv_sender_config c = { .port = port, .ctx = l, .on_state = st, .on_paired = pr };
    strcpy(c.host, "127.0.0.1"); strcpy(c.code, code); memset(c.client_id, 7, 16); dv_copy_name(c.name, "Test iPhone"); memset(l, 0, sizeof *l); return c;
}
static bool until(volatile int *v, int want, int ms) { for (; ms > 0 && *v != want; ms -= 5) dv_sleep_ms(5); return *v == want; }
static dv_status once(dv_sender_config *c, log_t *l) { dv_sender *s = dv_sender_start(c); until(&l->state, DV_S_ENDED, 9000); dv_sender_stop(s); return (dv_status)l->status; }

static void test_auth(void) {
    printf("pairing, wrong codes and lockout\n");
    viewer_t *v = viewer(5061); log_t l; char bad[7]; strcpy(bad, v->s.code); bad[0] = bad[0] == '9' ? '0' : (char)(bad[0] + 1);
    char good[7]; strcpy(good, v->s.code);
    dv_sender_config c = conf(5061, good, &l); c.purpose = DV_PURPOSE_PAIR;
    CHECK(once(&c, &l) == DV_PAIRED_OK && l.paired); uint8_t key[32]; memcpy(key, l.key, 32);
    CHECK(v->s.paired_count == 1 && v->s.state == DV_V_WAITING);
    for (int i = 0; i < 5; i++) { c = conf(5061, bad, &l); dv_status r = once(&c, &l); CHECK(r == (i < 4 ? DV_E_WRONG_CODE : DV_E_LOCKED)); if (i < 4) CHECK(l.left == 4 - i); }
    CHECK(strcmp(good, v->s.code)); // new code after lockout
    c = conf(5061, v->s.code, &l); CHECK(once(&c, &l) == DV_E_LOCKED); // even the right one waits
    pthread_mutex_lock(&v->mx); v->s.lock_until = 0; v->auto_yes = 2; pthread_mutex_unlock(&v->mx);
    c = conf(5061, "", &l); c.auth_mode = DV_AUTH_PAIRED; memcpy(c.pair_key, key, 32);
    CHECK(once(&c, &l) == DV_E_DENIED && l.approvals == 1);
    c = conf(5061, "", &l); c.auth_mode = DV_AUTH_PAIRED; CHECK(once(&c, &l) == DV_E_NOT_PAIRED); // forged key
    c = conf(5061, "", &l); c.auth_mode = DV_AUTH_PAIRED; c.client_id[3] = 9; CHECK(once(&c, &l) == DV_E_NOT_PAIRED);
    viewer_free(v);
    c = conf(5099, "123456", &l); CHECK(once(&c, &l) == DV_E_UNREACHABLE);
}

static int dial(uint16_t port) {
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) }; inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0); CHECK(connect(fd, (struct sockaddr *)&a, sizeof a) == 0); return fd;
}
static void test_hostile(void) {
    printf("malformed and hostile input\n");
    viewer_t *v = viewer(5062); srand(3);
    for (int i = 0; i < 300; i++) {
        int fd = dial(5062); uint8_t b[400]; for (size_t k = 0; k < sizeof b; k++) b[k] = (uint8_t)rand();
        if (i % 3) { dv_header h = { DV_VERSION, (uint8_t)(1 + i % 11), 0, 0, 0, i % 3 == 1 ? 0x7fffffffu : (uint32_t)(rand() % 300) }; dv_header_write(b, &h); }
        ssize_t r = write(fd, b, (size_t)(1 + rand() % 399)); (void)r; if (i % 2) dv_sleep_ms(2); close(fd);
    }
    dv_sleep_ms(100);
    // byte-at-a-time HELLO still works (partial reads)
    int fd = dial(5062); uint8_t m[DV_HEADER_SIZE + DV_HELLO_C_SIZE] = {0}; dv_header h = { DV_VERSION, DV_HELLO, 0, 0, 0, DV_HELLO_C_SIZE }; dv_header_write(m, &h);
    for (size_t i = 0; i < sizeof m; i++) { CHECK(write(fd, m + i, 1) == 1); if (i % 4 == 0) dv_sleep_ms(1); }
    uint8_t r[DV_HEADER_SIZE + DV_HELLO_S_SIZE]; CHECK(recv(fd, r, sizeof r, MSG_WAITALL) == sizeof r && r[5] == DV_HELLO && r[DV_HEADER_SIZE] == DV_OK);
    close(fd); dv_sleep_ms(30);
    // the viewer is still healthy, and random corruption inside a session is caught
    log_t l; dv_sender_config c = conf(5062, v->s.code, &l); dv_sender *s = dv_sender_start(&c); CHECK(until(&l.state, DV_S_STREAMING, 3000));
    int fd2 = dial(5062); uint8_t hs[DV_HEADER_SIZE + DV_HELLO_S_SIZE]; CHECK(recv(fd2, hs, sizeof hs, MSG_WAITALL) == sizeof hs && hs[DV_HEADER_SIZE] == DV_E_BUSY); close(fd2);
    pthread_mutex_lock(&v->mx); v->s.c.rx_key[0] ^= 1; pthread_mutex_unlock(&v->mx);
    until((volatile int *)&v->s.state, DV_V_ENDED, 3000); CHECK(v->s.state == DV_V_ENDED && v->s.reason == DV_E_PROTOCOL && v->frames == 0);
    dv_sender_stop(s); viewer_free(v);
}

static void test_stream(void) {
    printf("streaming, view changes, pause, reconnect\n");
    viewer_t *v = viewer(5063); log_t l; dv_sender_config c = conf(5063, v->s.code, &l); dv_sender *s = dv_sender_start(&c);
    CHECK(until(&l.state, DV_S_STREAMING, 3000));
    scene_t sc = sc_new(1290, 2796);
    for (int i = 0; i < 60; i++) { sc_draw(&sc, i); dv_sender_submit(s, &sc.img); dv_sleep_ms(8); }
    static int16_t mic[48000]; dv_pcm pcm = { (uint8_t *)mic, 960, 48000, 1, 16, false, false };
    for (int i = 0; i < 100; i++) { dv_sender_submit_audio(s, &pcm); dv_sleep_ms(10); }
    CHECK(v->sounds >= 22 && v->sounds <= 25); pcm.bytes = sizeof mic; int had = v->sounds; dv_sender_submit_audio(s, &pcm); dv_sleep_ms(100); CHECK(v->sounds - had <= 5); // late sound is dropped
    dv_sleep_ms(700); int f = v->frames; CHECK(f >= 15); if (v->w != 110) printf("  %d frames %dx%d src %d state %d/%d ack %d\n", f, v->w, v->h, v->last.src_w, l.state, l.status, v->s.state); CHECK(v->last.src_w == 1290 && v->w == 110 && v->h == 240);
    CHECK(v->last.quality == 50);                                  // settled at full quality
    for (int i = 0; i < 20; i++) { dv_sender_submit(s, &sc.img); dv_sleep_ms(20); }
    CHECK(v->frames <= f + 1);                                     // unchanged images are not sent
    dv_view w = { DV_ZOOM, DV_SHARP, 1024, 60000, 9000 };
    pthread_mutex_lock(&v->mx); dv_server_set_view(&v->s, &w); pthread_mutex_unlock(&v->mx); dv_sleep_ms(400);
    CHECK(v->last.mode == DV_ZOOM && v->last.crop.w < 1290 && v->last.crop.out_w == 400 && v->overviews >= 1 && v->last.quality == 70);
    w.mode = DV_SIDEWAYS; pthread_mutex_lock(&v->mx); dv_server_set_view(&v->s, &w); pthread_mutex_unlock(&v->mx); dv_sleep_ms(300);
    CHECK(v->last.crop.out_w == 240 && v->last.crop.out_h == 520);
    scene_t ls = sc_new(2796, 1290); sc_draw(&ls, 1); w.mode = DV_FIT; pthread_mutex_lock(&v->mx); dv_server_set_view(&v->s, &w); pthread_mutex_unlock(&v->mx);
    dv_sender_submit(s, &ls.img); dv_sleep_ms(300); CHECK(v->last.src_w == 2796 && v->last.crop.out_w == 400); // rotation
    pthread_mutex_lock(&v->mx); dv_server_pause(&v->s, true); pthread_mutex_unlock(&v->mx); CHECK(until(&l.state, DV_S_PAUSED, 500)); f = v->frames;
    for (int i = 0; i < 10; i++) { sc_draw(&ls, i + 5); dv_sender_submit(s, &ls.img); dv_sleep_ms(30); } CHECK(v->frames == f);
    pthread_mutex_lock(&v->mx); dv_server_pause(&v->s, false); pthread_mutex_unlock(&v->mx); dv_sleep_ms(200); CHECK(v->frames > f);
    dv_sender_pause(s, true); dv_sleep_ms(100); CHECK(v->s.peer_paused); dv_sender_pause(s, false);
    // Wi-Fi drop: viewer goes silent for 6 s, no second approval afterwards
    pthread_mutex_lock(&v->mx); v->stall = true; dv_server_net_down(&v->s); CHECK(v->s.state == DV_V_RECONNECTING); pthread_mutex_unlock(&v->mx);
    dv_sleep_ms(3000); CHECK(l.state == DV_S_RECONNECTING);
    pthread_mutex_lock(&v->mx); v->auto_yes = 0; CHECK(dv_server_listen(&v->s, 5063)); v->stall = false; pthread_mutex_unlock(&v->mx);
    CHECK(until(&l.state, DV_S_STREAMING, 4000)); CHECK(l.approvals == 1 && l.reconnects > 0);
    f = v->frames; sc_draw(&ls, 40); dv_sender_submit(s, &ls.img); dv_sleep_ms(300); CHECK(v->frames > f);
    // slow viewer: never more than two frames waiting, quality falls first
    v->slow_ms = 200; v->maxq = 0; dv_sender_stats a, b; dv_sender_get_stats(s, &a);
    for (int i = 0; i < 300; i++) { sc_draw(&ls, i); dv_sender_submit(s, &ls.img); dv_sleep_ms(10); }
    dv_sender_get_stats(s, &b); CHECK(v->maxq <= DV_WINDOW); CHECK(b.replaced > a.replaced); CHECK(b.quality < 70 && (b.fps_cap == 30 || b.quality == 50));
    pthread_mutex_lock(&v->mx); dv_server_disconnect(&v->s); pthread_mutex_unlock(&v->mx); CHECK(until(&l.state, DV_S_ENDED, 2000)); CHECK(l.status == DV_E_VIEWER_STOPPED); if (l.status != DV_E_VIEWER_STOPPED) printf("  status %d state %d\n", l.status, l.state);
    dv_sender_stop(s); free(sc.mem); free(ls.mem); viewer_free(v);
}

static size_t echo(void *ctx, const uint8_t *q, size_t n, uint8_t *r, size_t cap) { (*(int *)ctx)++; CHECK(n <= cap); for (size_t i = 0; i < n; i++) r[i] = q[n - 1 - i]; return n; }
static void test_local(void) {
    printf("app to extension link\n");
    int calls = 0; static uint8_t q[DV_LOCAL_MAX + 1], r[DV_LOCAL_MAX]; for (size_t i = 0; i < sizeof q; i++) q[i] = (uint8_t)(i * 7);
    CHECK(dv_local_request(50552, q, 10, r, sizeof r, 300) == -1);
    dv_local *l = dv_local_start(50552, echo, &calls); CHECK(l != NULL); CHECK(dv_local_start(50552, echo, &calls) == NULL);
    CHECK(dv_local_request(50552, q, 10, r, sizeof r, 500) == 10 && r[0] == q[9]);
    CHECK(dv_local_request(50552, q, DV_LOCAL_MAX, r, sizeof r, 500) == DV_LOCAL_MAX && r[0] == q[DV_LOCAL_MAX - 1]);
    CHECK(dv_local_request(50552, q, DV_LOCAL_MAX + 1, r, sizeof r, 500) <= 0 && calls == 2);
    for (int i = 0; i < 20; i++) { dv_local_stop(l); l = dv_local_start(50552, echo, &calls); CHECK(l != NULL); CHECK(dv_local_request(50552, q, 5, r, sizeof r, 500) == 5); }
    dv_local_stop(l);
}

static void bench(void) {
    scene_t s = sc_new(1290, 2796); sc_draw(&s, 3); dv_work wk = {0}; dv_yuv im; static uint8_t j[DV_MAX_FRAME];
    for (int m = 0; m < 4; m++) { dv_view v = { (uint8_t)m, 1, 768, 32768, 20000 }; dv_crop c = dv_view_compute(&v, 1290, 2796); uint64_t t = dv_now_ms(); size_t n = 0;
        for (int i = 0; i < 100; i++) { dv_render(&s.img, &c, &im, &wk); n = dv_jpeg_encode(&im, 50, j, sizeof j); }
        printf("  mode %d: %dx%d, %.1f ms per frame here, %zu bytes, work memory %zu KB\n", m, c.out_w, c.out_h, (double)(dv_now_ms() - t) / 100, n, wk.cap / 1024); }
    free(s.mem); free(wk.mem);
}
int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_image(); test_views(); test_rate(); test_audio(); test_auth(); test_hostile(); test_stream(); test_local(); bench();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
