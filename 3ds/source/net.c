#include "app.h"
#include <arpa/inet.h>
#include <malloc.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define SOC_SIZE 0x100000
#define DIR  "sdmc:/3ds/DualView"
#define FILE_PAIRED DIR "/paired.bin"
#define PAIR_MAGIC 0x31505644u

static dv_server srv;
static LightLock lock;
static LightEvent asleep;
static Thread thread;
static u32 *soc;
static volatile bool quit, suspended, sleeping, frozen, soc_up;
static struct in_addr ip;
static u64 next_check;

static void load_paired(void) {
    FILE *f = fopen(FILE_PAIRED, "rb");
    u32 h[2];
    if (!f) return;
    if (fread(h, 4, 2, f) == 2 && h[0] == PAIR_MAGIC && h[1] <= DV_MAX_PAIRED &&
        fread(srv.paired, sizeof(dv_paired), h[1], f) == h[1]) srv.paired_count = h[1];
    fclose(f);
}
static void save_paired(const dv_paired *p, int n) {
    mkdir("sdmc:/3ds", 0777); mkdir(DIR, 0777);
    FILE *f = fopen(FILE_PAIRED, "wb");
    if (!f) return; // no SD card: pairing still works until the app closes
    u32 h[2] = { PAIR_MAGIC, n };
    fwrite(h, 4, 2, f);
    fwrite(p, sizeof *p, n, f);
    fclose(f);
}

static void check_network(void) { // called with the lock held
    u64 now = dv_now_ms();
    if (now < next_check) return;
    next_check = now + 1000;
    u32 wifi = 0;
    ACU_GetWifiStatus(&wifi);
    if (!wifi) { if (ip.s_addr) { dv_server_net_down(&srv); ip.s_addr = 0; } return; }
    if (!soc_up) { soc_up = R_SUCCEEDED(socInit(soc, SOC_SIZE)); if (!soc_up) return; }
    struct in_addr a;
    a.s_addr = (in_addr_t)gethostid();
    if (a.s_addr == INADDR_NONE || a.s_addr == htonl(INADDR_LOOPBACK)) a.s_addr = 0;
    if (a.s_addr != ip.s_addr || (a.s_addr && srv.listen_fd < 0)) {
        dv_server_net_down(&srv);
        ip = a;
        if (ip.s_addr && !dv_server_listen(&srv, DV_PORT)) ip.s_addr = 0;
    }
}

static void loop(void *arg) {
    (void)arg;
    static dv_paired copy[DV_MAX_PAIRED];
    while (!quit) {
        if (sleeping) {
            LightLock_Lock(&lock);
            if (soc_up) { dv_server_net_down(&srv); socExit(); soc_up = false; ip.s_addr = 0; }
            LightLock_Unlock(&lock);
            LightEvent_Signal(&asleep);
            svcSleepThread(100000000LL);
            continue;
        }
        int save = -1;
        LightLock_Lock(&lock);
        check_network();
        if (soc_up) {
            dv_server_pause(&srv, frozen || suspended);
            uint32_t id, ts; int ms; bool ok;
            while (decode_pop_ack(&id, &ts, &ms, &ok)) dv_server_ack(&srv, id, ts, ms, ok);
            dv_server_tick(&srv);
        }
        if (srv.paired_dirty) { srv.paired_dirty = false; save = srv.paired_count; memcpy(copy, srv.paired, sizeof copy); }
        LightLock_Unlock(&lock);
        if (save >= 0) save_paired(copy, save);
        svcSleepThread(srv.state == DV_V_CONNECTED ? 1000000LL : 5000000LL);
    }
}

bool net_start(bool new3ds, char *err, size_t n) {
    LightLock_Init(&lock);
    LightEvent_Init(&asleep, RESET_ONESHOT);
    acInit();
    soc = memalign(0x1000, SOC_SIZE);
    if (!soc) { snprintf(err, n, "Not enough memory. Restart the console."); return false; }
    if (!dv_server_init(&srv, decode_spare(), new3ds ? "New Nintendo 3DS" : "Nintendo 3DS", new3ds)) {
        snprintf(err, n, "No secure random numbers available.\nUpdate Luma3DS and reinstall DualView.");
        return false;
    }
    srv.on_frame = decode_push;
    load_paired();
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    thread = threadCreate(loop, NULL, 32 * 1024, prio - 1, -2, false);
    if (!thread) snprintf(err, n, "Could not start networking. Restart the console.");
    return thread != NULL;
}
void net_stop(void) {
    quit = true;
    if (thread) { threadJoin(thread, 6000000000ULL); threadFree(thread); }
    dv_server_disconnect(&srv);
    dv_server_net_down(&srv);
    if (soc_up) socExit();
    acExit();
}

void net_get(net_info *o) {
    memset(o, 0, sizeof *o);
    LightLock_Lock(&lock);
    u64 now = dv_now_ms();
    o->state = srv.state; o->reason = srv.reason;
    memcpy(o->code, srv.code, 7); memcpy(o->peer, srv.peer, DV_NAME_SIZE);
    o->online = ip.s_addr != 0;
    if (o->online) { u32 a = ip.s_addr; snprintf(o->ip, 16, "%lu.%lu.%lu.%lu", a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24); }
    o->peer_paused = srv.peer_paused; o->just_paired = srv.just_paired;
    o->lock_secs = srv.lock_until > now ? (int)((srv.lock_until - now) / 1000) + 1 : 0;
    o->state_secs = (int)((now - srv.state_since) / 1000);
    o->rtt = srv.rtt; o->paired_count = srv.paired_count; o->rx_bytes = srv.c.rx_bytes;
    LightLock_Unlock(&lock);
}
#define LOCKED(x) do { LightLock_Lock(&lock); x; LightLock_Unlock(&lock); } while (0)
void net_view(const dv_view *v) { LOCKED(dv_server_set_view(&srv, v)); }
void net_freeze(bool on) { frozen = on; }
void net_approve(bool yes) { LOCKED(dv_server_approve(&srv, yes)); }
void net_disconnect(void) { LOCKED(dv_server_disconnect(&srv)); }
void net_dismiss(void) { LOCKED(dv_server_dismiss(&srv)); }
void net_forget(void) { LOCKED(dv_server_forget(&srv)); }
void net_clear_paired_note(void) { srv.just_paired = false; }

void net_apt(APT_HookType h) {
    switch (h) {
    case APTHOOK_ONSUSPEND: suspended = true; break;
    case APTHOOK_ONRESTORE: suspended = false; break;
    case APTHOOK_ONSLEEP: // close sockets before the radio goes away
        LightEvent_Clear(&asleep);
        sleeping = true;
        LightEvent_WaitTimeout(&asleep, 800000000LL);
        break;
    case APTHOOK_ONWAKEUP: next_check = 0; sleeping = false; break;
    default: break;
    }
}
