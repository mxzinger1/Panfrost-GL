#include "displayx_wire.h"
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum {
    DX_OP_CREATE = 1,
    DX_OP_DESTROY = 2,
    DX_OP_PRESENT = 3,
    DX_OP_COMPLETE = 4,
    DX_OP_RESET = 5,
    DX_OP_DESTROY_COMPLETE = 7,
};

enum {
    DX_VK_FORMAT_R8G8B8A8_UNORM = 37,
    DX_VK_COLOR_SPACE_SRGB_NONLINEAR = 0,
};

struct GDDisplayX {
    int fd;
    bool failed;
    char error[128];
};

static void dx_fail(GDDisplayX* dx, const char* msg) {
    dx->failed = true;
    snprintf(dx->error, sizeof(dx->error), "%s", msg);
}

static uint32_t dx_r32(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void dx_w32(uint8_t* p, uint32_t v) {
    memcpy(p, &v, sizeof(v));
}

static void dx_w64(uint8_t* p, uint64_t v) {
    memcpy(p, &v, sizeof(v));
}

static int dx_send(GDDisplayX* dx, const void* data, size_t len, int fd) {
    if (!dx || dx->failed) {
        if (fd >= 0) close(fd);
        return 0;
    }
    struct iovec iov = {(void*)data, len};
    struct msghdr msg = {0};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } ctrl = {0};
    if (fd >= 0) {
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = sizeof(ctrl.buf);
        struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    }
    ssize_t n;
    do {
        n = sendmsg(dx->fd, &msg, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    if (fd >= 0) close(fd);
    if (n != (ssize_t)len) {
        dx_fail(dx, "DisplayX socket send failed");
        return 0;
    }
    return 1;
}

GDDisplayX* gd_displayx_open(void) {
    const char* enabled = getenv("GLADIO_DISPLAYX");
    if (!enabled || strcmp(enabled, "1") != 0)
        return NULL;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return NULL;
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path + 1, "displayx", 8);
    socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 9);
    if (connect(fd, (struct sockaddr*)&addr, len) != 0) {
        close(fd);
        return NULL;
    }
    GDDisplayX* dx = calloc(1, sizeof(*dx));
    if (!dx) {
        close(fd);
        return NULL;
    }
    dx->fd = fd;
    return dx;
}

void gd_displayx_close(GDDisplayX* dx) {
    if (!dx)
        return;
    if (dx->fd >= 0)
        close(dx->fd);
    free(dx);
}

int gd_displayx_create(GDDisplayX* dx, uint8_t id, uint32_t window, uint32_t present_mode,
                       GDTarget* const* targets, uint32_t count) {
    if (!dx || dx->failed || !targets || !count || count > 16)
        return 0;
    uint8_t buf[25] = {0};
    dx_w32(buf + 0, DX_OP_CREATE);
    buf[4] = id;
    dx_w32(buf + 5, count);
    dx_w32(buf + 9, window);
    dx_w32(buf + 13, present_mode);
    dx_w32(buf + 17, DX_VK_FORMAT_R8G8B8A8_UNORM);
    dx_w32(buf + 21, DX_VK_COLOR_SPACE_SRGB_NONLINEAR);
    if (!dx_send(dx, buf, sizeof(buf), -1))
        return 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (gd_target_send(targets[i], dx->fd) != 0) {
            dx_fail(dx, "DisplayX AHB export failed");
            return 0;
        }
    }
    return 1;
}

int gd_displayx_present(GDDisplayX* dx, uint8_t id, uint32_t index, uint64_t present_id, int fence_fd) {
    uint8_t buf[17] = {0};
    dx_w32(buf + 0, DX_OP_PRESENT);
    buf[4] = id;
    dx_w32(buf + 5, index);
    dx_w64(buf + 9, present_id);
    return dx_send(dx, buf, sizeof(buf), fence_fd);
}

static int dx_recv_once(GDDisplayX* dx, uint8_t expected_id, uint32_t* completed_mask,
                        bool* reset_requested, uint8_t* destroyed_id) {
    uint8_t buf[256];
    ssize_t n;
    do {
        n = recv(dx->fd, buf, sizeof(buf), 0);
    } while (n < 0 && errno == EINTR);
    if (n < 4) {
        dx_fail(dx, "DisplayX socket closed");
        return -1;
    }
    uint32_t op = dx_r32(buf);
    if (op == DX_OP_COMPLETE && n >= 8) {
        uint32_t groups = dx_r32(buf + 4);
        size_t off = 8;
        for (uint32_t g = 0; g < groups && off + 13 <= (size_t)n; ++g) {
            uint8_t gid = buf[off];
            off += 1 + 8; /* id + presentId */
            uint32_t count = dx_r32(buf + off);
            off += 4;
            for (uint32_t i = 0; i < count && off + 4 <= (size_t)n; ++i, off += 4) {
                uint32_t idx = dx_r32(buf + off);
                if (gid == expected_id && idx < 32 && completed_mask)
                    *completed_mask |= (1u << idx);
            }
        }
        return 1;
    }
    if (op == DX_OP_RESET && n >= 5) {
        if (buf[4] == expected_id && reset_requested)
            *reset_requested = true;
        return 1;
    }
    if (op == DX_OP_DESTROY_COMPLETE && n >= 5) {
        if (destroyed_id)
            *destroyed_id = buf[4];
        return 1;
    }
    return 1;
}

int gd_displayx_poll(GDDisplayX* dx, int timeout_ms, uint8_t expected_id,
                     uint32_t* completed_mask, bool* reset_requested) {
    if (!dx || dx->failed)
        return -1;
    struct pollfd p = {dx->fd, POLLIN, 0};
    int r;
    do {
        r = poll(&p, 1, timeout_ms);
    } while (r < 0 && errno == EINTR);
    if (r == 0)
        return 0;
    if (r < 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) {
        dx_fail(dx, "DisplayX poll failed");
        return -1;
    }
    return dx_recv_once(dx, expected_id, completed_mask, reset_requested, NULL);
}

int gd_displayx_destroy(GDDisplayX* dx, uint8_t id) {
    if (!dx || dx->failed)
        return 0;
    uint8_t buf[5] = {0};
    dx_w32(buf + 0, DX_OP_DESTROY);
    buf[4] = id;
    if (!dx_send(dx, buf, sizeof(buf), -1))
        return 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed_ms = (now.tv_sec - start.tv_sec) * 1000L + (now.tv_nsec - start.tv_nsec) / 1000000L;
        if (elapsed_ms >= 1000)
            return 1;
        struct pollfd p = {dx->fd, POLLIN, 0};
        int r;
        do {
            r = poll(&p, 1, (int)(1000 - elapsed_ms));
        } while (r < 0 && errno == EINTR);
        if (r <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL)))
            return 0;
        uint8_t destroyed = 0;
        if (dx_recv_once(dx, id, NULL, NULL, &destroyed) < 0)
            return 0;
        if (destroyed == id)
            return 1;
    }
}

const char* gd_displayx_error(GDDisplayX* dx) {
    return dx ? dx->error : "";
}
