#include "app.h"
#include <malloc.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>

#define NBUF 4   // one receiving, up to two queued, one decoding
#define NLIN 3   // one being written, one ready, one uploading
typedef struct { uint8_t *buf; uint32_t len, ts; dv_frame_meta m; } job;
typedef struct { uint32_t id, ts; int ms; bool ok; } ack;

static LightLock lock;
static LightEvent wake;
static Thread thread;
static volatile bool quit;
static uint8_t *freebuf[NBUF]; static int nfree;
static job jobs[NBUF]; static int njobs;
static ack acks[8]; static int nacks;
static u16 *lin[NLIN]; static bool used[NLIN];
static picture ready; static int ready_i = -1, taken_i = -1;
static u16 *over_pix; static picture over; static bool over_ready;
static int last_ms;

struct jerr { struct jpeg_error_mgr mgr; jmp_buf jb; };
static void on_error(j_common_ptr c) { longjmp(((struct jerr *)c->err)->jb, 1); }
static void on_message(j_common_ptr c, int level) { (void)c; (void)level; }

static bool decode(const uint8_t *j, uint32_t n, int w, int h, u16 *out, int stride) {
    static struct jpeg_decompress_struct d;
    struct jerr e;
    d.err = jpeg_std_error(&e.mgr);
    e.mgr.error_exit = on_error; e.mgr.emit_message = on_message;
    if (setjmp(e.jb)) { jpeg_destroy_decompress(&d); return false; }
    jpeg_create_decompress(&d);
    jpeg_mem_src(&d, j, n);
    jpeg_read_header(&d, TRUE);
    // the header must agree with the checked metadata, and only baseline is accepted
    if ((int)d.image_width != w || (int)d.image_height != h || d.num_components != 3 || d.progressive_mode) {
        jpeg_destroy_decompress(&d);
        return false;
    }
    d.out_color_space = JCS_RGB565;
    d.dct_method = JDCT_IFAST;
    d.do_fancy_upsampling = FALSE; // merged upsampling + colour conversion
    d.dither_mode = JDITHER_NONE;
    jpeg_start_decompress(&d);
    while (d.output_scanline < d.output_height) {
        JSAMPROW r[2] = { (JSAMPROW)(out + d.output_scanline * stride), (JSAMPROW)(out + (d.output_scanline + 1) * stride) };
        jpeg_read_scanlines(&d, r, d.output_scanline + 1 < d.output_height ? 2 : 1);
    }
    jpeg_finish_decompress(&d);
    jpeg_destroy_decompress(&d);
    return true;
}

static void worker(void *arg) {
    (void)arg;
    while (!quit) {
        LightLock_Lock(&lock);
        bool have = njobs > 0;
        job j; int slot = -1;
        if (have) {
            j = jobs[0];
            memmove(jobs, jobs + 1, sizeof(job) * --njobs);
            if (!j.m.overview) for (slot = 0; slot < NLIN - 1 && used[slot]; slot++) {}
            if (slot >= 0) used[slot] = true;
        }
        LightLock_Unlock(&lock);
        if (!have) { LightEvent_WaitTimeout(&wake, 100000000LL); continue; }

        int w = j.m.crop.out_w, h = j.m.crop.out_h;
        picture p = { j.m, over_pix, 128, 128 };
        if (!j.m.overview) { p.pix = lin[slot]; p.tw = h > 256 ? 256 : 512; p.th = h > 256 ? 1024 : 256; }
        u64 t = svcGetSystemTick();
        bool ok = !(j.m.overview && over_ready) &&
                  decode(j.buf + DV_FRAME_META, j.len - DV_FRAME_META, w, h, p.pix, p.tw);
        if (ok) GSPGPU_FlushDataCache(p.pix, p.tw * p.th * 2);
        int ms = (int)((svcGetSystemTick() - t) / (SYSCLOCK_ARM11 / 1000));

        LightLock_Lock(&lock);
        if (j.m.overview) { if (ok) { over = p; over_ready = true; } }
        else {
            last_ms = ms;
            if (ok) {
                if (ready_i >= 0) used[ready_i] = false; // never shown, a newer one is here
                ready = p; ready_i = slot;
            } else used[slot] = false;
        }
        freebuf[nfree++] = j.buf;
        if (nacks < 8) acks[nacks++] = (ack){ j.m.id, j.ts, ms, ok };
        LightLock_Unlock(&lock);
    }
}

bool decode_start(bool new3ds) {
    LightLock_Init(&lock);
    LightEvent_Init(&wake, RESET_ONESHOT);
    for (int i = 0; i < NBUF; i++) if (!(freebuf[nfree++] = memalign(16, DV_MAX_FRAME))) return false;
    for (int i = 0; i < NLIN; i++) if (!(lin[i] = linearAlloc(256 * 1024 * 2))) return false;
    if (!(over_pix = linearAlloc(128 * 128 * 2))) return false;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    if (new3ds) thread = threadCreate(worker, NULL, 32 * 1024, prio, 2, false); // extra core
    if (!thread) thread = threadCreate(worker, NULL, 32 * 1024, prio + 1, -2, false);
    return thread != NULL;
}
void decode_stop(void) {
    quit = true;
    LightEvent_Signal(&wake);
    if (thread) { threadJoin(thread, 2000000000ULL); threadFree(thread); }
}
uint8_t *decode_spare(void) { return freebuf[--nfree]; }

uint8_t *decode_push(void *ctx, const dv_frame_meta *m, uint32_t ts, uint8_t *buf, uint32_t len) {
    (void)ctx;
    uint8_t *next = NULL;
    LightLock_Lock(&lock);
    if (nfree) {
        next = freebuf[--nfree];
        jobs[njobs++] = (job){ buf, len, ts, *m };
    }
    LightLock_Unlock(&lock);
    if (next) LightEvent_Signal(&wake);
    return next;
}
bool decode_pop_ack(uint32_t *id, uint32_t *ts, int *ms, bool *ok) {
    LightLock_Lock(&lock);
    bool r = nacks > 0;
    if (r) { *id = acks[0].id; *ts = acks[0].ts; *ms = acks[0].ms; *ok = acks[0].ok; memmove(acks, acks + 1, sizeof(ack) * --nacks); }
    LightLock_Unlock(&lock);
    return r;
}
bool decode_take(picture *o) {
    LightLock_Lock(&lock);
    bool r = ready_i >= 0 && taken_i < 0;
    if (r) { *o = ready; taken_i = ready_i; ready_i = -1; }
    LightLock_Unlock(&lock);
    return r;
}
void decode_give_back(void) {
    LightLock_Lock(&lock);
    if (taken_i >= 0) used[taken_i] = false;
    taken_i = -1;
    LightLock_Unlock(&lock);
}
bool decode_take_overview(picture *o) { // cleared by the caller's next take
    LightLock_Lock(&lock);
    bool r = over_ready;
    if (r) *o = over;
    LightLock_Unlock(&lock);
    return r;
}
void decode_overview_done(void) { LightLock_Lock(&lock); over_ready = false; LightLock_Unlock(&lock); }
int decode_last_ms(void) { return last_ms; }
