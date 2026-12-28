#include "dv_local.h"
#include "dv_core.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

struct dv_local { int fd, wake[2]; pthread_t thread; dv_local_handler handler; void *ctx; };

static struct sockaddr_in loopback(uint16_t port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}
static int new_socket(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0) return -1;
    dv_set_nonblocking(fd);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    (void)one;
    return fd;
}
static int wait_for(int fd, short events, uint64_t end) {
    uint64_t now = dv_now_ms();
    struct pollfd p = { fd, events, 0 };
    return now < end && poll(&p, 1, (int)(end - now)) > 0;
}
static int write_all(int fd, const uint8_t *p, size_t n, uint64_t end) {
    while (n) {
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
        if (r > 0) { p += r; n -= (size_t)r; }
        else if (r < 0 && errno != EAGAIN && errno != EINTR) return 0;
        else if (!wait_for(fd, POLLOUT, end)) return 0;
    }
    return 1;
}
static long read_all(int fd, uint8_t *p, size_t cap, uint64_t end) { // until the other side is done
    size_t n = 0;
    for (;;) {
        uint8_t extra;
        ssize_t r = n < cap ? recv(fd, p + n, cap - n, 0) : recv(fd, &extra, 1, 0);
        if (r == 0) return (long)n;
        if (r > 0) { if (n == cap) return -1; n += (size_t)r; }
        else if (errno != EAGAIN && errno != EINTR) return -1;
        else if (!wait_for(fd, POLLIN, end)) return -1;
    }
}

static void *serve(void *arg) {
    dv_local *l = arg;
    uint8_t *in = malloc(DV_LOCAL_MAX), *out = malloc(DV_LOCAL_MAX);
    while (in && out) {
        struct pollfd p[2] = { { l->fd, POLLIN, 0 }, { l->wake[0], POLLIN, 0 } };
        poll(p, 2, -1);
        if (p[1].revents) break;
        if (p[0].revents & (POLLERR | POLLNVAL | POLLHUP)) break; // iOS closed it while suspended
        int c = accept(l->fd, NULL, NULL);
        if (c < 0) continue;
        dv_set_nonblocking(c);
        uint64_t end = dv_now_ms() + 1000;
        long n = read_all(c, in, DV_LOCAL_MAX, end);
        if (n > 0) write_all(c, out, l->handler(l->ctx, in, (size_t)n, out, DV_LOCAL_MAX), end);
        close(c);
    }
    free(in); free(out);
    return NULL;
}

dv_local *dv_local_start(uint16_t port, dv_local_handler handler, void *ctx) {
    dv_local *l = calloc(1, sizeof *l);
    struct sockaddr_in a = loopback(port);
    int one = 1;
    if (!l) return NULL;
    l->handler = handler; l->ctx = ctx;
    l->fd = new_socket();
    if (l->fd < 0) { free(l); return NULL; }
    setsockopt(l->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(l->fd, (struct sockaddr *)&a, sizeof a) || listen(l->fd, 4) || pipe(l->wake)) { close(l->fd); free(l); return NULL; }
    if (pthread_create(&l->thread, NULL, serve, l)) { close(l->fd); close(l->wake[0]); close(l->wake[1]); free(l); return NULL; }
    return l;
}
void dv_local_stop(dv_local *l) {
    ssize_t r = write(l->wake[1], "x", 1);
    (void)r;
    pthread_join(l->thread, NULL);
    close(l->fd); close(l->wake[0]); close(l->wake[1]);
    free(l);
}
long dv_local_request(uint16_t port, const uint8_t *req, size_t len, uint8_t *reply, size_t cap, int timeout) {
    uint64_t end = dv_now_ms() + (uint64_t)timeout;
    struct sockaddr_in a = loopback(port);
    int fd = new_socket(), err = 0;
    socklen_t el = sizeof err;
    long n = -1;
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0 || (errno == EINPROGRESS && wait_for(fd, POLLOUT, end))) {
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        if (!err && write_all(fd, req, len, end) && shutdown(fd, SHUT_WR) == 0) n = read_all(fd, reply, cap, end);
    }
    close(fd);
    return n;
}
