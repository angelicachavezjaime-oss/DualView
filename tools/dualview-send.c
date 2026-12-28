// Desktop test sender: stands in for the iPhone. Needs no libraries beyond libc.
#include "../core/dv_sender.h"
#include "scene.h"
#include <signal.h>
#include <stdio.h>
#include <math.h>
static volatile sig_atomic_t quit; static volatile int ended;
static void on_int(int s) { (void)s; quit = 1; }
static void on_state(void *c, dv_sender_state s, dv_status e, int left) {
    static const char *n[] = { "Connecting", "Approve on the 3DS", "Streaming", "Paused", "Reconnecting", "Ended" };
    (void)c; printf("\n%s", n[s]); if (s == DV_S_ENDED) { printf(": %s %s", dv_status_text(e), dv_status_fix(e)); if (left > 0) printf(" (%d %s left)", left, left == 1 ? "try" : "tries"); ended = 1; }
    printf("\n"); fflush(stdout);
}
static bool load_ppm(const char *path, scene_t *s) { // binary P6, converted to full-range BT.601
    FILE *f = fopen(path, "rb"); int w, h, m;
    if (!f || fscanf(f, "P6 %d %d %d", &w, &h, &m) != 3 || m != 255 || w < 16 || h < 16 || w > 8192 || h > 8192) { if (f) fclose(f); return false; }
    fgetc(f); int W = w & ~1, H = h & ~1; *s = sc_new(W, H); uint8_t *rgb = malloc((size_t)(w * h * 3));
    bool ok = fread(rgb, 3, (size_t)(w * h), f) == (size_t)(w * h); fclose(f);
    for (int y = 0; ok && y < H; y++) for (int x = 0; x < W; x++) {
        const uint8_t *p = rgb + (y * w + x) * 3; double r = p[0], g = p[1], b = p[2], l = .299*r + .587*g + .114*b;
        s->mem[y * W + x] = (uint8_t)lrint(l);
        if (!((x | y) & 1)) { uint8_t *c = s->mem + W * H + y / 2 * W + x; c[0] = (uint8_t)lrint(fmin(255, 128 + (b-l)*.564)); c[1] = (uint8_t)lrint(fmin(255, 128 + (r-l)*.713)); }
    }
    free(rgb); return ok;
}
int main(int n, char **a) {
    const char *image = NULL; int fps = 30, secs = 0, w = 1290, h = 2796, rot = 0, tone = 0; dv_sender_config c = { .port = DV_PORT, .on_state = on_state };
    for (int i = 1; i + 1 < n; i += 2) {
        if (!strcmp(a[i], "--host")) snprintf(c.host, sizeof c.host, "%s", a[i+1]); else if (!strcmp(a[i], "--code")) snprintf(c.code, sizeof c.code, "%s", a[i+1]);
        else if (!strcmp(a[i], "--port")) c.port = (uint16_t)atoi(a[i+1]); else if (!strcmp(a[i], "--image")) image = a[i+1];
        else if (!strcmp(a[i], "--fps")) fps = atoi(a[i+1]); else if (!strcmp(a[i], "--seconds")) secs = atoi(a[i+1]);
        else if (!strcmp(a[i], "--size")) sscanf(a[i+1], "%dx%d", &w, &h); else if (!strcmp(a[i], "--tone")) tone = atoi(a[i+1]); else if (!strcmp(a[i], "--rotate-every")) rot = atoi(a[i+1]);
    }
    if (!c.host[0] || strlen(c.code) != 6 || fps < 1 || fps > 60 || w < 64 || h < 64 || w > 8192 || h > 8192) {
        fprintf(stderr, "usage: dualview-send --host 192.168.1.20 --code 123456 [--image pic.ppm] [--size 1290x2796] [--fps 30] [--seconds 60] [--rotate-every 10] [--tone 440]\n"
                        "Without --image it sends an animated test screen.\n"); return 2; }
    dv_random(c.client_id, 16); dv_copy_name(c.name, "Test computer"); signal(SIGINT, on_int);
    scene_t s, t; if (image) { if (!load_ppm(image, &s)) { fprintf(stderr, "Could not read %s (needs a binary PPM).\n", image); return 2; } }
    else { s = sc_new(w & ~1, h & ~1); sc_draw(&s, 0); } t = sc_new(h & ~1, w & ~1);
    dv_sender *d = dv_sender_start(&c); if (!d) return 1;
    double ph = 0; uint64_t heard = dv_now_ms();
    uint64_t start = dv_now_ms(), rep = start; dv_sender_stats o, q; dv_sender_get_stats(d, &o);
    for (int i = 0; !quit && !ended && (!secs || dv_now_ms() - start < (uint64_t)secs * 1000); i++) {
        scene_t *u = !image && rot && (dv_now_ms() - start) / 1000 / (uint64_t)rot % 2 ? &t : &s;
        if (!image) sc_draw(u, i);
        dv_sender_submit(d, &u->img);
        if (tone) { // stands in for a 48 kHz stereo microphone
            static int16_t pcm[48000 * 2]; int n = (int)(dv_now_ms() - heard) * 48; if (n > 48000) n = 48000; heard += (uint64_t)(n / 48);
            for (int k = 0; k < n; k++) { pcm[k*2] = pcm[k*2+1] = (int16_t)(9000 * sin(ph)); ph += 6.283185307 * tone / 48000; }
            dv_pcm m = { (uint8_t *)pcm, (size_t)n * 4, 48000, 2, 16, false, false }; dv_sender_submit_audio(d, &m);
        }
        dv_sleep_ms(1000 / fps);
        uint64_t now = dv_now_ms();
        if (now - rep >= 2000) { dv_sender_get_stats(d, &q); double k = (double)(now - rep) / 1000;
            printf("%.1f fps shown, %d ms latency, quality %d, %.0f KB/s\n", (q.acked - o.acked) / k, q.latency_ms, q.quality, (double)(q.bytes - o.bytes) / k / 1024); fflush(stdout); o = q; rep = now; }
    }
    dv_sender_stop(d); return 0;
}
