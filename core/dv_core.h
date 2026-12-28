// DualView shared core: protocol, crypto, view maths, image pipeline.
// Portable C99. Used by the 3DS viewer, the iOS sender and the desktop test tools.
#ifndef DV_CORE_H
#define DV_CORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------- protocol
#define DV_MAGIC        0x31565644u   // "DVV1" on the wire (little-endian)
#define DV_VERSION      1
#define DV_PORT         5050
#define DV_WEB_PORT     5051
#define DV_HEADER_SIZE  20
#define DV_TAG_SIZE     16
#define DV_MAX_FRAME    (160 * 1024)  // largest FRAME payload including tag
#define DV_MAX_SMALL    256           // largest payload of any other message
#define DV_MAX_AUDIO    512
#define DV_CAN_AUDIO    0x01          // CONFIG capability bit from the 3DS
#define DV_NAME_SIZE    32
#define DV_WINDOW       2             // frames in flight

enum { DV_HELLO = 1, DV_AUTH, DV_AUTH_RESULT, DV_CONFIG, DV_FRAME, DV_ACK,
       DV_VIEW_CHANGE, DV_PAUSE, DV_PING, DV_DISCONNECT, DV_AUDIO, DV_TYPE_END };

#define DV_FLAG_SEALED  0x0001        // payload is encrypted and authenticated
#define DV_FLAG_REPLY   0x0002        // PING answer

enum { DV_AUTH_CODE = 0, DV_AUTH_PAIRED = 1 };
enum { DV_PURPOSE_STREAM = 0, DV_PURPOSE_PAIR = 1 };

// Shared by AUTH_RESULT.status, HELLO.status and DISCONNECT.reason.
typedef enum {
    DV_OK = 0, DV_PENDING, DV_APPROVED, DV_PAIRED_OK,
    DV_E_WRONG_CODE, DV_E_LOCKED, DV_E_DENIED, DV_E_NOT_PAIRED, DV_E_BUSY,
    DV_E_APPROVAL_TIMEOUT, DV_E_VERSION, DV_E_PROTOCOL, DV_E_LOST,
    DV_E_UNREACHABLE, DV_E_USER_STOPPED, DV_E_VIEWER_STOPPED, DV_E_INTERNAL
} dv_status;
const char *dv_status_text(dv_status s);   // plain-language problem
const char *dv_status_fix(dv_status s);    // what to try

typedef struct { uint8_t version, type; uint16_t flags; uint32_t seq, timestamp, length; } dv_header;
void dv_header_write(uint8_t out[DV_HEADER_SIZE], const dv_header *h);
dv_status dv_header_read(dv_header *h, const uint8_t in[DV_HEADER_SIZE]);

void     dv_put16(uint8_t *p, uint16_t v);
void     dv_put32(uint8_t *p, uint32_t v);
uint16_t dv_get16(const uint8_t *p);
uint32_t dv_get32(const uint8_t *p);
uint64_t dv_now_ms(void);
void     dv_sleep_ms(int ms);
bool     dv_random(void *out, size_t n);   // false if no secure source
void     dv_copy_name(char out[DV_NAME_SIZE], const char *in); // safe UTF-8 cut

// ---------------------------------------------------------------- handshake
#define DV_HELLO_C_SIZE 100
#define DV_HELLO_S_SIZE 84
#define DV_RESULT_SIZE  36
typedef struct { uint8_t c2s[32], s2c[32], mac_c[32], mac_s[32]; } dv_keys;
typedef struct { uint8_t secret[32], pub[32]; } dv_kx;
// Password-authenticated key exchange (CPace construction on X25519).
bool dv_kx_start(dv_kx *kx, int auth_mode, const uint8_t *secret, size_t secret_len);
bool dv_kx_finish(dv_kx *kx, const uint8_t peer_pub[32],
                  const uint8_t hello_c[DV_HELLO_C_SIZE],
                  const uint8_t hello_s[DV_HELLO_S_SIZE], dv_keys *out);
bool dv_equal32(const uint8_t a[32], const uint8_t b[32]);
void dv_wipe(void *p, size_t n);

// ---------------------------------------------------------------- connection
// In-memory transport, used when messages travel inside HTTP requests.
typedef struct { uint8_t *in; uint32_t in_cap, in_len, in_pos; uint8_t out[4096]; uint32_t out_len; } dv_pipe;
typedef struct {
    int       fd;
    dv_pipe  *pipe;           // used instead of fd when set
    bool      sealed;
    uint8_t   tx_key[32], rx_key[32];
    uint32_t  tx_seq, rx_seq;
    uint8_t  *rx;             // DV_MAX_FRAME bytes, may be swapped by the owner
    uint8_t   hdr[DV_HEADER_SIZE];
    uint32_t  have;           // bytes received of the current message
    dv_header msg;
    uint32_t  msg_len;        // plaintext length once a message is complete
    uint64_t  last_rx;
    uint64_t  rx_bytes, tx_bytes;
} dv_conn;
void dv_conn_init(dv_conn *c, int fd, uint8_t *rxbuf);
void dv_conn_close(dv_conn *c);
// 1 = one message ready in c->msg / c->rx, 0 = nothing yet, <0 = -(dv_status)
int  dv_conn_recv(dv_conn *c);
// buf holds the plaintext and must have DV_TAG_SIZE spare bytes after len
bool dv_conn_send(dv_conn *c, int type, uint16_t flags, uint32_t ts, uint8_t *buf, uint32_t len);
void dv_conn_seal(dv_conn *c, const uint8_t tx[32], const uint8_t rx[32]);
bool dv_set_nonblocking(int fd);
// True if recv or accept would return at once. Checked first because a 3DS
// socket can block even when it was asked not to.
bool dv_readable(int fd);

// ---------------------------------------------------------------- view maths
typedef enum { DV_FIT = 0, DV_FILL, DV_ZOOM, DV_SIDEWAYS, DV_MODE_END } dv_mode;
typedef enum { DV_SMOOTH = 0, DV_BALANCED, DV_SHARP, DV_PRESET_END } dv_preset;
int dv_preset_quality(int preset);
typedef struct {
    uint8_t  mode, preset;
    uint16_t zoom_q8;     // 256 = 1x .. 1024 = 4x, used in DV_ZOOM only
    uint16_t cx, cy;      // centre, 0..65535 across the oriented source
} dv_view;
typedef struct { uint16_t x, y, w, h, out_w, out_h; } dv_crop;
// Same function on both ends. Clamps the centre so the crop stays inside.
dv_crop dv_view_compute(dv_view *v, int src_w, int src_h);
dv_crop dv_overview_compute(int src_w, int src_h);
#define DV_OVERVIEW_MAX 128

#define DV_FRAME_META 28
typedef struct {
    uint32_t id;
    uint16_t src_w, src_h;
    dv_crop  crop;
    uint8_t  mode, overview, quality, fps;
    uint16_t latency_ms;
} dv_frame_meta;
void dv_meta_write(uint8_t out[DV_FRAME_META], const dv_frame_meta *m);
bool dv_meta_read(dv_frame_meta *m, const uint8_t *in, uint32_t len); // validates

// ---------------------------------------------------------------- image pipeline
typedef struct {
    const uint8_t *y, *uv;        // NV12
    int  y_stride, uv_stride;
    int  w, h;                    // buffer size, before orientation
    int  orientation;             // EXIF / CGImagePropertyOrientation: 1, 3, 6 or 8
    bool full_range, bt709;
} dv_nv12;
typedef struct { int w, h; uint8_t *y, *cb, *cr; } dv_yuv; // 4:2:0, tightly packed
void dv_oriented_size(const dv_nv12 *src, int *w, int *h);
// Crops (in oriented coordinates), scales, rotates and converts to JPEG colour.
// work grows as needed and is reused between calls.
typedef struct { uint8_t *mem; size_t cap; } dv_work;
bool dv_render(const dv_nv12 *src, const dv_crop *crop, dv_yuv *dst, dv_work *work);
// Baseline 4:2:0 JPEG. Returns size, or 0 if it does not fit in cap.
size_t dv_jpeg_encode(const dv_yuv *img, int quality, uint8_t *out, size_t cap);

// ---------------------------------------------------------------- microphone
#define DV_AUDIO_RATE    16000
#define DV_AUDIO_SAMPLES 640          // 40 ms
#define DV_AUDIO_SIZE    (4 + DV_AUDIO_SAMPLES / 2)
typedef struct { const uint8_t *data; size_t bytes; int rate, channels, bits; bool is_float, big_endian; } dv_pcm; // interleaved
typedef struct { int rate; float sum, weight; } dv_resampler;
typedef struct { int pred, index; } dv_adpcm;
size_t dv_resample(dv_resampler *s, const dv_pcm *in, int16_t *out, size_t cap); // to 16 kHz mono
void dv_adpcm_encode(dv_adpcm *s, const int16_t in[DV_AUDIO_SAMPLES], uint8_t out[DV_AUDIO_SIZE]);
bool dv_adpcm_decode(const uint8_t *in, uint32_t len, int16_t out[DV_AUDIO_SAMPLES]);

// ---------------------------------------------------------------- rate control
typedef struct { int quality, q_max, q_min, fps, fps_max, since; float avg_ms; } dv_rate;
void dv_rate_init(dv_rate *r, int preset, int fps_max);
void dv_rate_ack(dv_rate *r, int ack_ms);

#ifdef __cplusplus
}
#endif
#endif
