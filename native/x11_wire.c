#include "x11_wire.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>

enum { SYNC_CREATE_FENCE = 14, SYNC_TRIGGER_FENCE = 15, SYNC_RESET_FENCE = 16, SYNC_DESTROY_FENCE = 17 };
enum { MAX_PRESENT_FENCES = 3 };
typedef struct {
    uint32_t id;
    void* egl;
} PendingFence;

struct GDWire {
    int fd;
    atomic_bool failed, worker_failed;
    pthread_mutex_t write_mutex, fence_mutex;
    pthread_cond_t fence_ready;
    pthread_t fence_worker;
    bool worker_started, worker_stop;
    PendingFence fences[MAX_PRESENT_FENCES];
    unsigned fence_head, fence_count;
    uint16_t sequence;
    uint32_t base, mask, next;
    unsigned dri3, present, sync;
    bool present_fence_fd;
    GDVisual visuals[16];
    unsigned nvisual;
    GDWireEvent events[256];
    unsigned first, count;
    char error[192];
};
static uint16_t r16(const unsigned char* p) {
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}
static uint32_t r32(const unsigned char* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t r64(const unsigned char* p) {
    return r32(p) | (uint64_t)r32(p + 4) << 32;
}
static void w16(unsigned char* p, uint16_t n) {
    p[0] = n;
    p[1] = n >> 8;
}
static void w32(unsigned char* p, uint32_t n) {
    for (int i = 0; i < 4; i++)
        p[i] = n >> (i * 8);
}
static void w64(unsigned char* p, uint64_t n) {
    w32(p, n);
    w32(p + 4, n >> 32);
}
static int fail(GDWire* w, const char* reason) {
    w->failed = 1;
    snprintf(w->error, sizeof(w->error), "%s", reason);
    return 0;
}
const char* gd_wire_error(GDWire* w) {
    return !w                 ? "Cannot connect to the local Xserver"
           : w->worker_failed ? "EGL fence wait or X Sync trigger failed"
                              : w->error;
}
static int exact(GDWire* w, void* data, size_t size, int write_data) {
    unsigned char* p = data;
    while (size) {
        ssize_t n = write_data ? send(w->fd, p, size, MSG_NOSIGNAL) : recv(w->fd, p, size, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return write_data ? 0 : fail(w, "X11 socket closed or timed out");
        p += n;
        size -= n;
    }
    return 1;
}
static int send_request_locked(GDWire* w, unsigned char* p, unsigned bytes, int fd) {
    if (w->failed || bytes % 4 || bytes > 262140)
        return 0;
    w16(p + 2, bytes / 4);
    ++w->sequence;
    if (fd < 0)
        return exact(w, p, bytes, 1);
    union {
        struct cmsghdr alignment;
        char data[CMSG_SPACE(sizeof(int))];
    } ancillary = {0};
    struct iovec iov = {p, bytes};
    struct msghdr m = {0};
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ancillary.data;
    m.msg_controllen = sizeof(ancillary.data);
    struct cmsghdr* c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    ssize_t n;
    do {
        n = sendmsg(w->fd, &m, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    if (n <= 0)
        return 0;
    return (unsigned)n == bytes || exact(w, p + n, bytes - n, 1);
}
/* Both the application and the fence worker send requests. Keep complete
   packets and capture the sequence for reply-bearing requests under one lock. */
static int send_request(GDWire* w, unsigned char* p, unsigned bytes, int fd) {
    pthread_mutex_lock(&w->write_mutex);
    int ok = send_request_locked(w, p, bytes, fd);
    int sequence = ok ? (int)w->sequence + 1 : 0;
    pthread_mutex_unlock(&w->write_mutex);
    return sequence;
}
static int fence_request(GDWire* w, unsigned minor, uint32_t id) {
    unsigned char request[8] = {w->sync, minor};
    w32(request + 4, id);
    return send_request(w, request, sizeof(request), -1) != 0;
}
static void* signal_fences(void* data) {
    GDWire* w = data;
    pthread_mutex_lock(&w->fence_mutex);
    for (;;) {
        while (!w->fence_count && !w->worker_stop)
            pthread_cond_wait(&w->fence_ready, &w->fence_mutex);
        if (!w->fence_count)
            break;
        PendingFence fence = w->fences[w->fence_head];
        pthread_mutex_unlock(&w->fence_mutex);
        if (!w->worker_failed &&
            (!gd_present_wait_fence(fence.egl) || !fence_request(w, SYNC_TRIGGER_FENCE, fence.id))) {
            w->worker_failed = true;
            w->failed = true;
            shutdown(w->fd, SHUT_RDWR);
        }
        gd_present_destroy_fence(fence.egl);
        pthread_mutex_lock(&w->fence_mutex);
        w->fence_head = (w->fence_head + 1) % MAX_PRESENT_FENCES;
        --w->fence_count;
        pthread_cond_broadcast(&w->fence_ready);
    }
    pthread_mutex_unlock(&w->fence_mutex);
    return NULL;
}
static int queue_event(GDWire* w, const unsigned char* p, unsigned bytes) {
    if (p[0] != 35 || p[1] != w->present)
        return 1;
    GDWireEvent e = {.type = r16(p + 8), .window = r32(p + 16)};
    if (e.type == 0 && bytes >= 40) {
        e.width = r16(p + 24);
        e.height = r16(p + 26);
    } else if (e.type == 1 && bytes >= 40) {
        e.serial = r32(p + 20);
        e.ust = r64(p + 24);
        e.msc = r64(p + 32);
    } else if (e.type == 2 && bytes >= 32) {
        e.serial = r32(p + 20);
        e.pixmap = r32(p + 24);
    } else
        return fail(w, "Malformed Present event");
    if (w->count == 256)
        return fail(w, "Present event queue overflow");
    w->events[(w->first + w->count++) % 256] = e;
    return 1;
}
static unsigned char* packet(GDWire* w, unsigned* length) {
    unsigned char head[32];
    if (!exact(w, head, 32, 0))
        return NULL;
    unsigned extra = (head[0] == 1 || head[0] == 35) ? r32(head + 4) : 0;
    if (extra > 2 * 1024 * 1024) {
        fail(w, "Oversized X11 reply");
        return NULL;
    }
    unsigned size = 32 + extra * 4;
    unsigned char* p = malloc(size);
    if (!p)
        return NULL;
    memcpy(p, head, 32);
    if (extra && !exact(w, p + 32, extra * 4, 0)) {
        free(p);
        return NULL;
    }
    if (!p[0]) {
        snprintf(w->error, sizeof(w->error), "X11 error %u, opcode %u.%u, sequence %u", p[1], p[10],
                 r16(p + 8), r16(p + 2));
        w->failed = 1;
        free(p);
        return NULL;
    }
    *length = size;
    return p;
}
static unsigned char* reply(GDWire* w, uint16_t seq, unsigned* bytes) {
    while (!w->failed) {
        unsigned n;
        unsigned char* p = packet(w, &n);
        if (!p)
            return NULL;
        if (p[0] == 1 && r16(p + 2) == seq) {
            *bytes = n;
            return p;
        }
        if (p[0] == 1) {
            free(p);
            fail(w, "Unexpected X11 reply sequence");
            return NULL;
        }
        int ok = queue_event(w, p, n);
        free(p);
        if (!ok)
            return NULL;
    }
    return NULL;
}
int gd_wire_barrier(GDWire* w) {
    unsigned char req[4] = {43};
    int seq = send_request(w, req, 4, -1);
    if (!seq)
        return 0;
    unsigned n;
    unsigned char* p = reply(w, seq - 1, &n);
    if (!p)
        return 0;
    free(p);
    return 1;
}
static uint32_t intern_atom(GDWire* wire, const char* name) {
    size_t length = strlen(name);
    unsigned char request[128] = {16};
    if (length > sizeof(request) - 8)
        return 0;
    w16(request + 4, length);
    memcpy(request + 8, name, length);
    int sequence = send_request(wire, request, 8 + ((length + 3) & ~3), -1);
    if (!sequence)
        return 0;
    unsigned size;
    unsigned char* response = reply(wire, sequence - 1, &size);
    if (!response)
        return 0;
    uint32_t atom = r32(response + 8);
    free(response);
    return atom;
}

static int string_property(GDWire* wire, uint32_t window, uint32_t atom, const char* value) {
    unsigned char request[280] = {18};
    size_t length = strlen(value);
    if (length > 256)
        length = 256;
    w32(request + 4, window);
    w32(request + 8, atom);
    w32(request + 12, 31); /* XA_STRING */
    request[16] = 8;
    w32(request + 20, length);
    memcpy(request + 24, value, length);
    return send_request(wire, request, 24 + ((length + 3) & ~3), -1) != 0;
}

int gd_wire_publish_driver(GDWire* wire, uint32_t window, const char* gpu) {
    uint32_t engine = intern_atom(wire, "_MESA_DRV_ENGINE_NAME");
    uint32_t device = intern_atom(wire, "_MESA_DRV_GPU_NAME");
    uint32_t marker = intern_atom(wire, "_MESA_DRV");
    return engine && device && marker && string_property(wire, window, engine, "Gladio") &&
           (!gpu || string_property(wire, window, device, gpu)) &&
           string_property(wire, window, marker, "0") && gd_wire_barrier(wire);
}

static unsigned extension(GDWire* w, const char* name) {
    size_t len = strlen(name), size = 8 + ((len + 3) & ~3);
    unsigned char req[128] = {98};
    if (size > sizeof(req))
        return 0;
    w16(req + 4, len);
    memcpy(req + 8, name, len);
    int seq = send_request(w, req, size, -1);
    if (!seq)
        return 0;
    unsigned n;
    unsigned char* p = reply(w, seq - 1, &n);
    if (!p)
        return 0;
    unsigned op = p[8] ? p[9] : 0;
    free(p);
    return op;
}
GDWire* gd_wire_open(const char* display_name) {
    GDWire* w = calloc(1, sizeof(*w));
    if (!w)
        return NULL;
    w->fd = -1;
    pthread_mutex_init(&w->write_mutex, NULL);
    pthread_mutex_init(&w->fence_mutex, NULL);
    pthread_cond_init(&w->fence_ready, NULL);
    const char* path = getenv("GLADIO_X11_SOCKET");
    char computed[108];
    if (!path) {
        const char* name = display_name ? display_name : getenv("DISPLAY");
        if (!name)
            name = ":0";
        if (strncmp(name, "unix:", 5) == 0)
            name += 4;
        if (*name != ':')
            goto bad;
        char* end;
        long number = strtol(name + 1, &end, 10);
        if (end == name + 1 || number < 0 || number > 65535 || (*end && *end != '.'))
            goto bad;
        const char* tmp = getenv("TMPDIR");
        if (!tmp)
            tmp = "/tmp";
        if (snprintf(computed, sizeof(computed), "%s/.X11-unix/X%ld", tmp, number) >= (int)sizeof(computed))
            goto bad;
        path = computed;
    }
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(addr.sun_path))
        goto bad;
    strcpy(addr.sun_path, path);
    w->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (w->fd < 0)
        goto bad;
    struct timeval timeout = {5, 0};
    setsockopt(w->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(w->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (connect(w->fd, (void*)&addr, sizeof(addr)))
        goto bad;
    unsigned char setup[12] = {'l', 0, 11};
    if (!exact(w, setup, 12, 1))
        goto bad;
    unsigned char prefix[8];
    if (!exact(w, prefix, 8, 0) || prefix[0] != 1)
        goto bad;
    unsigned size = r16(prefix + 6) * 4;
    if (size < 32 || size > 1024 * 1024)
        goto bad;
    unsigned char* data = malloc(size);
    if (!data)
        goto bad;
    if (!exact(w, data, size, 0)) {
        free(data);
        goto bad;
    }
    w->base = r32(data + 4);
    w->mask = r32(data + 8);
    w->next = 1;
    unsigned off = 32 + ((r16(data + 16) + 3) & ~3) + data[21] * 8;
    if (off + 40 > size) {
        free(data);
        goto bad;
    }
    uint32_t root = r32(data + off);
    unsigned depths = data[off + 39];
    off += 40;
    for (unsigned d = 0; d < depths && off + 8 <= size; d++) {
        unsigned depth = data[off], count = r16(data + off + 2);
        off += 8;
        for (unsigned v = 0; v < count && off + 24 <= size; v++, off += 24) {
            if ((depth == 24 || depth == 32) && data[off + 4] == 4 && w->nvisual < 16)
                w->visuals[w->nvisual++] = (GDVisual){r32(data + off), r32(data + off + 8),
                                                      r32(data + off + 12), r32(data + off + 16), depth};
        }
    }
    free(data);
    w->dri3 = extension(w, "DRI3");
    w->present = extension(w, "Present");
    if (!w->dri3 || !w->present || !w->nvisual)
        goto bad;
    unsigned char version[12] = {0};
    version[0] = w->dri3;
    w32(version + 4, 1);
    w32(version + 8, 2);
    int seq = send_request(w, version, 12, -1);
    if (!seq)
        goto bad;
    unsigned n;
    data = reply(w, seq - 1, &n);
    if (!data)
        goto bad;
    free(data);
    version[0] = w->present;
    seq = send_request(w, version, 12, -1);
    if (!seq)
        goto bad;
    data = reply(w, seq - 1, &n);
    if (!data)
        goto bad;
    free(data);
    /* Safely probe X++ private acquire-fence fd capability (PresentQueryCapabilities bit 16).
       Java XServer does not implement minor opcode 4 and replies with an X11 error, which we ignore. */
    {
        unsigned char caps[8] = {w->present, 4};
        w32(caps + 4, root);
        int cseq = send_request(w, caps, sizeof(caps), -1);
        if (cseq) {
            unsigned char head[32];
            if (exact(w, head, sizeof(head), 0)) {
                unsigned extra = (head[0] == 1 || head[0] == 35) ? r32(head + 4) : 0;
                if (extra && extra <= 1024) {
                    unsigned char* skip = malloc(extra * 4);
                    if (skip) {
                        exact(w, skip, extra * 4, 0);
                        free(skip);
                    }
                }
                if (head[0] == 1 && r16(head + 2) == (uint16_t)(cseq - 1)) {
                    w->present_fence_fd = (r32(head + 8) & (1u << 16)) != 0;
                }
            }
        }
    }
    w->sync = extension(w, "SYNC");
    if (w->sync) {
        unsigned char init[8] = {w->sync, 0, 0, 0, 3, 1};
        seq = send_request(w, init, sizeof(init), -1);
        if (!seq)
            goto bad;
        data = reply(w, seq - 1, &n);
        if (!data)
            goto bad;
        if (data[8] < 3 || (data[8] == 3 && data[9] < 1))
            w->sync = 0;
        free(data);
    }
    return w;
bad:
    gd_wire_close(w);
    return NULL;
}
void gd_wire_close(GDWire* w) {
    if (!w)
        return;
    if (w->worker_started) {
        pthread_mutex_lock(&w->fence_mutex);
        w->worker_stop = true;
        pthread_cond_signal(&w->fence_ready);
        pthread_mutex_unlock(&w->fence_mutex);
        pthread_join(w->fence_worker, NULL);
    }
    if (w->fd >= 0)
        close(w->fd);
    pthread_cond_destroy(&w->fence_ready);
    pthread_mutex_destroy(&w->fence_mutex);
    pthread_mutex_destroy(&w->write_mutex);
    free(w);
}
unsigned gd_wire_visuals(GDWire* w, GDVisual* out, unsigned count) {
    unsigned n = w->nvisual < count ? w->nvisual : count;
    memcpy(out, w->visuals, n * sizeof(*out));
    return n;
}
uint32_t gd_wire_id(GDWire* w) {
    if (w->next > w->mask) {
        fail(w, "X11 resource IDs exhausted");
        return 0;
    }
    return w->base | w->next++;
}
int gd_wire_geometry(GDWire* w, uint32_t drawable, unsigned* width, unsigned* height, unsigned* depth) {
    unsigned char req[8] = {14};
    w32(req + 4, drawable);
    int seq = send_request(w, req, 8, -1);
    if (!seq)
        return 0;
    unsigned n;
    unsigned char* p = reply(w, seq - 1, &n);
    if (!p)
        return 0;
    *depth = p[1];
    *width = r16(p + 16);
    *height = r16(p + 18);
    free(p);
    return *width && *height;
}
int gd_wire_select(GDWire* w, uint32_t window, uint32_t eid) {
    unsigned char req[16] = {0, 3};
    req[0] = w->present;
    w32(req + 4, eid);
    w32(req + 8, window);
    w32(req + 12, 7);
    return send_request(w, req, 16, -1) && gd_wire_barrier(w);
}
int gd_wire_import(GDWire* w, uint32_t window, uint32_t pixmap, unsigned width, unsigned height,
                   unsigned depth, GDTarget* target) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
        return 0;
    struct timeval timeout = {5, 0};
    setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(pair[0], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    int ok = gd_target_send(target, pair[0]) == 0;
    unsigned char req[24] = {0, 2};
    req[0] = w->dri3;
    w32(req + 4, pixmap);
    w32(req + 8, window);
    w32(req + 12, width * height * 4);
    w16(req + 16, width);
    w16(req + 18, height);
    w16(req + 20, width * 4);
    req[22] = depth;
    req[23] = 32;
    if (ok)
        ok = send_request(w, req, 24, pair[1]);
    close(pair[1]);
    unsigned char ready;
    ssize_t n = 0;
    if (ok) {
        do {
            n = recv(pair[0], &ready, 1, 0);
        } while (n < 0 && errno == EINTR);
        ok = n == 1 && ready == 1;
    }
    close(pair[0]);
    return ok && gd_wire_barrier(w);
}
uint32_t gd_wire_create_fence(GDWire* w, uint32_t window) {
    if (!w->sync || !gd_present_can_fence())
        return 0;
    if (!w->worker_started) {
        if (pthread_create(&w->fence_worker, NULL, signal_fences, w) != 0)
            return 0;
        w->worker_started = true;
    }
    uint32_t id = gd_wire_id(w);
    if (!id)
        return 0;
    unsigned char req[16] = {w->sync, SYNC_CREATE_FENCE};
    w32(req + 4, window);
    w32(req + 8, id);
    req[12] = 1; /* initially_triggered = true */
    return send_request(w, req, sizeof(req), -1) && gd_wire_barrier(w) ? id : 0;
}
void gd_wire_destroy_fence(GDWire* w, uint32_t id) {
    if (id)
        fence_request(w, SYNC_DESTROY_FENCE, id);
}
int gd_wire_present(GDWire* w, uint32_t window, uint32_t pixmap, uint32_t serial, int interval, uint64_t msc,
                    uint32_t sync_id, void* egl_fence) {
    unsigned char req[72] = {w->present, 1};
    w32(req + 4, window);
    w32(req + 8, pixmap);
    w32(req + 12, serial);
    w32(req + 32, sync_id);
    if (interval > 0)
        w64(req + 48, msc + interval);
    else
        w32(req + 40, 1); /* PresentOptionAsync */
    if (!sync_id) {
        gd_present_destroy_fence(egl_fence);
        return send_request(w, req, sizeof(req), -1) != 0;
    }
    pthread_mutex_lock(&w->fence_mutex);
    while (w->fence_count == MAX_PRESENT_FENCES && !w->worker_failed)
        pthread_cond_wait(&w->fence_ready, &w->fence_mutex);
    int ok = !w->worker_failed && fence_request(w, SYNC_RESET_FENCE, sync_id) &&
             send_request(w, req, sizeof(req), -1);
    if (ok) {
        unsigned i = (w->fence_head + w->fence_count++) % MAX_PRESENT_FENCES;
        w->fences[i] = (PendingFence){sync_id, egl_fence};
        pthread_cond_signal(&w->fence_ready);
    }
    pthread_mutex_unlock(&w->fence_mutex);
    if (!ok)
        gd_present_destroy_fence(egl_fence);
    return ok;
}
bool gd_wire_supports_fence_fd(GDWire* w) {
    return w && w->present_fence_fd;
}
int gd_wire_present_fd(GDWire* w, uint32_t window, uint32_t pixmap, uint32_t serial, int interval, int fence_fd) {
    unsigned char req[32] = {w->present, 0x70};
    w32(req + 4, window);
    w32(req + 8, pixmap);
    w32(req + 12, serial);
    if (interval <= 0)
        w32(req + 20, 1); /* PresentOptionAsync */
    int ok = send_request(w, req, sizeof(req), fence_fd) != 0;
    if (fence_fd >= 0)
        close(fence_fd);
    return ok;
}
int gd_wire_free_pixmap(GDWire* w, uint32_t pixmap) {
    unsigned char req[8] = {54};
    w32(req + 4, pixmap);
    return send_request(w, req, 8, -1);
}
int gd_wire_event(GDWire* w, GDWireEvent* e, int timeout) {
    if (w->count) {
        *e = w->events[w->first++ % 256];
        --w->count;
        return 1;
    }
    if (w->failed)
        return -1;
    struct pollfd p = {w->fd, POLLIN, 0};
    int result;
    do {
        result = poll(&p, 1, timeout);
    } while (result < 0 && errno == EINTR);
    if (!result)
        return 0;
    if (result < 0 || !(p.revents & POLLIN)) {
        fail(w, "X11 event socket closed or poll failed");
        return -1;
    }
    unsigned n;
    unsigned char* data = packet(w, &n);
    if (!data)
        return -1;
    result = queue_event(w, data, n);
    free(data);
    if (!result)
        return -1;
    if (w->count) {
        *e = w->events[w->first++ % 256];
        --w->count;
        return 1;
    }
    return 0;
}
