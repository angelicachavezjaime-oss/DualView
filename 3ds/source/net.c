#include "app.h"
#include "../../core/dv_http.h"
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
static dv_http web;              // connections from the website
// The network thread is the only one that touches srv. The screen thread reads
// a copy and leaves commands, so a slow network can never freeze the buttons.
static LightLock lock;           // guards info, view_cmd and cmds, held only briefly
static net_info info;
static dv_view view_cmd;
static bool have_view;
enum { CMD_ALLOW = 1, CMD_DENY = 2, CMD_DISCONNECT = 4, CMD_DISMISS = 8, CMD_FORGET = 16, CMD_NOTE = 32 };
static u32 cmds;
static volatile u64 beat;        // last time the network thread came round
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

static void check_network(void) {
    u64 now = dv_now_ms();
    if (now < next_check) return;
    next_check = now + 1000;
    u32 wifi = 0;
    ACU_GetWifiStatus(&wifi);
    if (!wifi) { if (ip.s_addr) { { dv_server_net_down(&srv); dv_http_down(&web); } ip.s_addr = 0; } return; }
    if (!soc_up) { soc_up = R_SUCCEEDED(socInit(soc, SOC_SIZE)); if (!soc_up) return; }
    struct in_addr a;
    a.s_addr = (in_addr_t)gethostid();
    if (a.s_addr == INADDR_NONE || a.s_addr == htonl(INADDR_LOOPBACK)) a.s_addr = 0;
    if (a.s_addr != ip.s_addr || (a.s_addr && srv.listen_fd < 0)) {
        { dv_server_net_down(&srv); dv_http_down(&web); }
        ip = a;
        if (ip.s_addr && (!dv_server_listen(&srv, DV_PORT) || !dv_http_listen(&web, DV_WEB_PORT))) ip.s_addr = 0;
    }
}

static void publish(void) {
    net_info o;
    memset(&o, 0, sizeof o);
    u64 now = dv_now_ms();
    o.state = srv.state; o.reason = srv.reason;
    memcpy(o.code, srv.code, 7); memcpy(o.peer, srv.peer, DV_NAME_SIZE);
    o.online = ip.s_addr != 0;
    if (o.online) { u32 a = ip.s_addr; snprintf(o.ip, 16, "%lu.%lu.%lu.%lu", a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24); }
    o.peer_paused = srv.peer_paused; o.just_paired = srv.just_paired;
    o.lock_secs = srv.lock_until > now ? (int)((srv.lock_until - now) / 1000) + 1 : 0;
    o.state_since = srv.state_since;
    o.rtt = srv.rtt; o.paired_count = srv.paired_count; o.rx_bytes = srv.c.rx_bytes;
    LightLock_Lock(&lock);
    info = o;
    LightLock_Unlock(&lock);
}
static void obey(void) {
    LightLock_Lock(&lock);
    u32 c = cmds;
    dv_view v = view_cmd;
    bool hv = have_view;
    cmds = 0; have_view = false;
    LightLock_Unlock(&lock);
    if (hv) dv_server_set_view(&srv, &v);
    if (c & CMD_DENY) dv_server_approve(&srv, false);
    else if (c & CMD_ALLOW) dv_server_approve(&srv, true);
    if (c & CMD_DISCONNECT) dv_server_disconnect(&srv);
    if (c & CMD_DISMISS) dv_server_dismiss(&srv);
    if (c & CMD_FORGET) dv_server_forget(&srv);
    if (c & CMD_NOTE) srv.just_paired = false;
}

static void loop(void *arg) {
    (void)arg;
    while (!quit) {
        beat = dv_now_ms();
        if (sleeping) {
            if (soc_up) { dv_server_net_down(&srv); dv_http_down(&web); socExit(); soc_up = false; ip.s_addr = 0; }
            LightEvent_Signal(&asleep);
            svcSleepThread(100000000LL);
            continue;
        }
        check_network();
        obey();
        if (soc_up) {
            dv_server_pause(&srv, frozen || suspended);
            uint32_t id, ts; int ms; bool ok;
            while (decode_pop_ack(&id, &ts, &ms, &ok)) dv_server_ack(&srv, id, ts, ms, ok);
            dv_http_tick(&web, &srv);
            dv_server_tick(&srv);
        }
        publish();
        if (srv.paired_dirty) { srv.paired_dirty = false; save_paired(srv.paired, srv.paired_count); }
        svcSleepThread(srv.state == DV_V_CONNECTED ? 1000000LL : 5000000LL);
    }
}

bool net_start(bool new3ds, bool sound, char *err, size_t n) {
    LightLock_Init(&lock);
    LightEvent_Init(&asleep, RESET_ONESHOT);
    acInit();
    soc = memalign(0x1000, SOC_SIZE);
    uint8_t *body = memalign(16, DV_HTTP_BODY);
    if (!soc || !body) { snprintf(err, n, "Not enough memory. Restart the console."); return false; }
    if (!dv_server_init(&srv, decode_spare(), new3ds ? "New Nintendo 3DS" : "Nintendo 3DS", new3ds)) {
        snprintf(err, n, "No secure random numbers available.\nUpdate Luma3DS and reinstall DualView.");
        return false;
    }
    dv_http_init(&web, body);
    srv.on_frame = decode_push;
    if (sound) srv.on_audio = audio_packet;
    load_paired();
    publish();
    beat = dv_now_ms();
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
    { dv_server_net_down(&srv); dv_http_down(&web); }
    if (soc_up) socExit();
    acExit();
}

void net_get(net_info *o) {
    u64 now = dv_now_ms(), last = beat;
    LightLock_Lock(&lock);
    *o = info;
    LightLock_Unlock(&lock);
    o->state_secs = now > o->state_since ? (int)((now - o->state_since) / 1000) : 0;
    o->stuck_secs = now > last ? (int)((now - last) / 1000) : 0;
}
static void command(u32 c) { LightLock_Lock(&lock); cmds |= c; LightLock_Unlock(&lock); }
void net_view(const dv_view *v) { LightLock_Lock(&lock); view_cmd = *v; have_view = true; LightLock_Unlock(&lock); }
void net_freeze(bool on) { frozen = on; }
void net_approve(bool yes) { command(yes ? CMD_ALLOW : CMD_DENY); }
void net_disconnect(void) { command(CMD_DISCONNECT); }
void net_dismiss(void) { command(CMD_DISMISS); }
void net_forget(void) { command(CMD_FORGET); }
void net_clear_paired_note(void) { command(CMD_NOTE); }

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
