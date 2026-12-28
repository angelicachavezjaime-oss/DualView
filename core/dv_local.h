// Tiny request/reply link over 127.0.0.1, for passing a few KB between the app
// and its broadcast extension when the installer removed the App Group.
#ifndef DV_LOCAL_H
#define DV_LOCAL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DV_LOCAL_PORT 50551
#define DV_LOCAL_MAX  16384
typedef struct dv_local dv_local;
// Fills reply and returns its length. Runs on the link's own thread.
typedef size_t (*dv_local_handler)(void *ctx, const uint8_t *request, size_t len, uint8_t *reply, size_t cap);
dv_local *dv_local_start(uint16_t port, dv_local_handler handler, void *ctx); // NULL if the port is taken
void dv_local_stop(dv_local *l);
// Returns the reply length, or -1 if nobody answered in time.
long dv_local_request(uint16_t port, const uint8_t *request, size_t len, uint8_t *reply, size_t cap, int timeout_ms);
#ifdef __cplusplus
}
#endif
#endif
