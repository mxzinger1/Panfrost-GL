/*
 * Native desktop OpenGL bridge for Panfrost on Winlator-Ludashi.
 *
 * This keeps the Gladio/GLX presentation path (X11 wire + DisplayX + AHB)
 * but lets Mesa/Panfrost create a desktop OpenGL context directly. There is
 * no GL-to-GLES translator and no shader conversion here.
 */
#define _GNU_SOURCE
#include "glx_client.h"
#include "x11_wire.h"
#include "displayx_wire.h"
#include "target.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Defined by panfrost_bundle.c in the packaged libGL.so.1. */
extern void* gd_panfrost_egl(void) __attribute__((weak));

#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_READ_FRAMEBUFFER_BINDING
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#endif
#ifndef GL_DRAW_BUFFER0
#define GL_DRAW_BUFFER0 0x8825
#endif
#ifndef GL_LEFT
#define GL_LEFT 0x0406
#endif
#ifndef GL_RIGHT
#define GL_RIGHT 0x0407
#endif
#ifndef GL_FRONT
#define GL_FRONT 0x0404
#endif
#ifndef GL_BACK
#define GL_BACK 0x0405
#endif
#ifndef GL_FRONT_LEFT
#define GL_FRONT_LEFT 0x0400
#endif
#ifndef GL_FRONT_RIGHT
#define GL_FRONT_RIGHT 0x0401
#endif
#ifndef GL_BACK_LEFT
#define GL_BACK_LEFT 0x0402
#endif
#ifndef GL_BACK_RIGHT
#define GL_BACK_RIGHT 0x0403
#endif
#ifndef EGL_CONTEXT_OPENGL_DEBUG
#define EGL_CONTEXT_OPENGL_DEBUG 0x31B0
#endif
#ifndef EGL_SYNC_NATIVE_FENCE_ANDROID
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144
#endif

#define LOG_PATH "/storage/emulated/0/winlator/panfrost_bridge.log"
#define DEBUG_LOG_PATH "/storage/emulated/0/Winlator/Pan_Debug.txt"

/* When PAN_MESA_DEBUG is set, all bridge and Mesa logs go to Pan_Debug.txt
 * (fresh file per process) instead of logcat and panfrost_bridge.log. */
static int debug_log_state = -1;
static bool debug_log_on(void) {
    if (debug_log_state < 0) {
        const char* e = getenv("PAN_MESA_DEBUG");
        debug_log_state = (e && e[0]) ? 1 : 0;
        if (debug_log_state) {
            FILE* t = fopen(DEBUG_LOG_PATH, "w");
            if (t) fclose(t);
            setenv("MESA_LOG_FILE", DEBUG_LOG_PATH, 1);
            setenv("MESA_LOG", "file", 1);
        }
    }
    return debug_log_state == 1;
}

static void __attribute__((constructor)) debug_log_init(void) {
    if (!getenv("PAN_NO_GLTHREAD")) setenv("mesa_glthread", "true", 0);
    debug_log_on();
}

static void nlog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void nlog(const char* fmt, ...) {
    char buf[768];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (debug_log_on()) {
        FILE* f = fopen(DEBUG_LOG_PATH, "a");
        if (f) { fprintf(f, "%s\n", buf); fclose(f); }
        return;
    }
    __android_log_print(ANDROID_LOG_INFO, "PanfrostBridge", "%s", buf);
    FILE* f = fopen(LOG_PATH, "a");
    if (f) { fprintf(f, "%s\n", buf); fclose(f); }
}

/* ------------------------------------------------------------------ */
/* EGL and desktop GL entry points                                    */
/* ------------------------------------------------------------------ */

#define EGL_API_LIST(X) \
    X(GetDisplay, PFNEGLGETDISPLAYPROC) \
    X(Initialize, PFNEGLINITIALIZEPROC) \
    X(Terminate, PFNEGLTERMINATEPROC) \
    X(ChooseConfig, PFNEGLCHOOSECONFIGPROC) \
    X(BindAPI, PFNEGLBINDAPIPROC) \
    X(CreateContext, PFNEGLCREATECONTEXTPROC) \
    X(DestroyContext, PFNEGLDESTROYCONTEXTPROC) \
    X(CreatePbufferSurface, PFNEGLCREATEPBUFFERSURFACEPROC) \
    X(DestroySurface, PFNEGLDESTROYSURFACEPROC) \
    X(MakeCurrent, PFNEGLMAKECURRENTPROC) \
    X(GetError, PFNEGLGETERRORPROC) \
    X(GetProcAddress, PFNEGLGETPROCADDRESSPROC) \
    X(QueryString, PFNEGLQUERYSTRINGPROC)

#define EGL_DECL(name, type) static type egl_##name;
EGL_API_LIST(EGL_DECL)

typedef EGLSyncKHR (*GD_CreateSync)(EGLDisplay, EGLenum, const EGLint*);
typedef EGLBoolean (*GD_DupFence)(EGLDisplay, EGLSyncKHR, int*);
typedef EGLBoolean (*GD_DestroySync)(EGLDisplay, EGLSyncKHR);
typedef EGLBoolean (*GD_ClientWaitSync)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR);
typedef EGLClientBuffer (*GD_GetNativeClientBuffer)(const struct AHardwareBuffer*);
typedef EGLImageKHR (*GD_CreateImage)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint*);
typedef EGLBoolean (*GD_DestroyImage)(EGLDisplay, EGLImageKHR);
typedef void (*GD_ImageTargetTexture2D)(GLenum, EGLImageKHR);

static GD_CreateSync egl_create_sync;
static GD_DupFence egl_dup_fence_fd;
static GD_DestroySync egl_destroy_sync;
static GD_ClientWaitSync egl_client_wait_sync;
static GD_GetNativeClientBuffer egl_get_native_client_buffer;
static GD_CreateImage egl_create_image;
static GD_DestroyImage egl_destroy_image;

static bool egl_ready;
static EGLDisplay egl_dpy;
static EGLConfig egl_config;
static bool native_fence_sync;

typedef const GLubyte* (*PFN_GS)(GLenum);
typedef const GLubyte* (*PFN_GSI)(GLenum, GLuint);
typedef GLenum (*PFN_GE)(void);
typedef void (*PFN_GIV)(GLenum, GLint*);
typedef GLboolean (*PFN_GIE)(GLenum);
typedef void (*PFN_GE2)(GLenum);
typedef void (*PFN_GV)(GLint, GLint, GLsizei, GLsizei);
typedef void (*PFN_GST)(GLenum, GLint);
typedef void (*PFN_GTEX)(GLsizei, GLuint*);
typedef void (*PFN_GDELTEX)(GLsizei, const GLuint*);
typedef void (*PFN_GBT)(GLenum, GLuint);
typedef void (*PFN_GTI)(GLenum, GLenum, GLint);
typedef void (*PFN_GTE2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void (*PFN_GGENFB)(GLsizei, GLuint*);
typedef void (*PFN_GDELFB)(GLsizei, const GLuint*);
typedef void (*PFN_GBFB)(GLenum, GLuint);
typedef void (*PFN_GFBT2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void (*PFN_GFBRB)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum (*PFN_GCFS)(GLenum);
typedef void (*PFN_GDB)(GLenum);
typedef void (*PFN_GDBS)(GLsizei, const GLenum*);
typedef void (*PFN_GRB)(GLenum);
typedef void (*PFN_GGENRB)(GLsizei, GLuint*);
typedef void (*PFN_GDELRB)(GLsizei, const GLuint*);
typedef void (*PFN_GBRB)(GLenum, GLuint);
typedef void (*PFN_GRBS)(GLenum, GLenum, GLsizei, GLsizei);
typedef void (*PFN_GBLIT)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
typedef void (*PFN_GFLUSH)(void);
typedef void (*PFN_GFINISH)(void);

struct NativeGL {
    PFN_GS GetString;
    PFN_GSI GetStringi;
    PFN_GE GetError;
    PFN_GIV GetIntegerv;
    PFN_GIE IsEnabled;
    PFN_GE2 Enable;
    PFN_GE2 Disable;
    PFN_GV Viewport;
    PFN_GV Scissor;
    PFN_GST PixelStorei;
    PFN_GTEX GenTextures;
    PFN_GDELTEX DeleteTextures;
    PFN_GBT BindTexture;
    PFN_GTI TexParameteri;
    PFN_GTE2D TexImage2D;
    PFN_GGENFB GenFramebuffers;
    PFN_GDELFB DeleteFramebuffers;
    PFN_GBFB BindFramebuffer;
    PFN_GFBT2D FramebufferTexture2D;
    PFN_GFBRB FramebufferRenderbuffer;
    PFN_GCFS CheckFramebufferStatus;
    PFN_GDB DrawBuffer;
    PFN_GDBS DrawBuffers;
    PFN_GRB ReadBuffer;
    PFN_GGENRB GenRenderbuffers;
    PFN_GDELRB DeleteRenderbuffers;
    PFN_GBRB BindRenderbuffer;
    PFN_GRBS RenderbufferStorage;
    PFN_GBLIT BlitFramebuffer;
    PFN_GFLUSH Flush;
    PFN_GFINISH Finish;
    GD_ImageTargetTexture2D EGLImageTargetTexture2D;
};
static struct NativeGL ngl;

static EGLDisplay load_egl_handle(void) {
    void* handle = NULL;
    if (gd_panfrost_egl) handle = gd_panfrost_egl();
    if (!handle) {
        const char* path = getenv("GLADIO_EGL_LIBRARY");
        if (!path || !path[0]) path = "/system/lib64/libEGL.so";
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    }
    if (!handle) {
        nlog("native: cannot load EGL: %s", dlerror());
        return NULL;
    }
#define EGL_LOAD(name, type) do { \
        egl_##name = (type)dlsym(handle, "egl" #name); \
        if (!egl_##name) { nlog("native: missing egl%s", #name); return false; } \
    } while (0);
    EGL_API_LIST(EGL_LOAD)
#undef EGL_LOAD
    return handle;
}

static bool initialize_egl_locked(void) {
    if (egl_ready) return true;
    debug_log_on();
    void* handle = load_egl_handle();
    if (!handle) return false;
    EGLDisplay dpy = egl_GetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    if (!dpy || !egl_Initialize(dpy, &major, &minor)) {
        nlog("native: eglInitialize failed 0x%x", egl_GetError());
        return false;
    }
    if (!egl_BindAPI(EGL_OPENGL_API)) {
        nlog("native: eglBindAPI(OpenGL) failed 0x%x", egl_GetError());
        return false;
    }
    const EGLint attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8,
        EGL_NONE
    };
    EGLint count = 0;
    if (!egl_ChooseConfig(dpy, attrs, &egl_config, 1, &count) || count < 1) {
        nlog("native: no desktop OpenGL pbuffer config, err=0x%x count=%d", egl_GetError(), count);
        return false;
    }
    egl_dpy = dpy;
    const char* ext = egl_QueryString(dpy, EGL_EXTENSIONS);
    egl_create_sync = (GD_CreateSync)egl_GetProcAddress("eglCreateSyncKHR");
    egl_dup_fence_fd = (GD_DupFence)egl_GetProcAddress("eglDupNativeFenceFDANDROID");
    egl_destroy_sync = (GD_DestroySync)egl_GetProcAddress("eglDestroySyncKHR");
    egl_client_wait_sync = (GD_ClientWaitSync)egl_GetProcAddress("eglClientWaitSyncKHR");
    static const char nf[] = "EGL_ANDROID_native_fence_sync";
    const char* p = ext ? strstr(ext, nf) : NULL;
    native_fence_sync = p && (p == ext || p[-1] == ' ') &&
        (p[sizeof(nf) - 1] == ' ' || p[sizeof(nf) - 1] == '\0') &&
        egl_create_sync && egl_dup_fence_fd && egl_destroy_sync;
    egl_get_native_client_buffer = (GD_GetNativeClientBuffer)egl_GetProcAddress("eglGetNativeClientBufferANDROID");
    egl_create_image = (GD_CreateImage)egl_GetProcAddress("eglCreateImageKHR");
    egl_destroy_image = (GD_DestroyImage)egl_GetProcAddress("eglDestroyImageKHR");

#define GL_LOAD(field, type, name) do { \
        ngl.field = (type)egl_GetProcAddress(name); \
        if (!ngl.field) { nlog("native: missing %s", name); return false; } \
    } while (0);
    GL_LOAD(GetString, PFN_GS, "glGetString");
    GL_LOAD(GetStringi, PFN_GSI, "glGetStringi");
    GL_LOAD(GetError, PFN_GE, "glGetError");
    GL_LOAD(GetIntegerv, PFN_GIV, "glGetIntegerv");
    GL_LOAD(IsEnabled, PFN_GIE, "glIsEnabled");
    GL_LOAD(Enable, PFN_GE2, "glEnable");
    GL_LOAD(Disable, PFN_GE2, "glDisable");
    GL_LOAD(Viewport, PFN_GV, "glViewport");
    GL_LOAD(Scissor, PFN_GV, "glScissor");
    GL_LOAD(PixelStorei, PFN_GST, "glPixelStorei");
    GL_LOAD(GenTextures, PFN_GTEX, "glGenTextures");
    GL_LOAD(DeleteTextures, PFN_GDELTEX, "glDeleteTextures");
    GL_LOAD(BindTexture, PFN_GBT, "glBindTexture");
    GL_LOAD(TexParameteri, PFN_GTI, "glTexParameteri");
    GL_LOAD(TexImage2D, PFN_GTE2D, "glTexImage2D");
    GL_LOAD(GenFramebuffers, PFN_GGENFB, "glGenFramebuffers");
    GL_LOAD(DeleteFramebuffers, PFN_GDELFB, "glDeleteFramebuffers");
    GL_LOAD(BindFramebuffer, PFN_GBFB, "glBindFramebuffer");
    GL_LOAD(FramebufferTexture2D, PFN_GFBT2D, "glFramebufferTexture2D");
    GL_LOAD(FramebufferRenderbuffer, PFN_GFBRB, "glFramebufferRenderbuffer");
    GL_LOAD(CheckFramebufferStatus, PFN_GCFS, "glCheckFramebufferStatus");
    GL_LOAD(DrawBuffer, PFN_GDB, "glDrawBuffer");
    GL_LOAD(DrawBuffers, PFN_GDBS, "glDrawBuffers");
    GL_LOAD(ReadBuffer, PFN_GRB, "glReadBuffer");
    GL_LOAD(GenRenderbuffers, PFN_GGENRB, "glGenRenderbuffers");
    GL_LOAD(DeleteRenderbuffers, PFN_GDELRB, "glDeleteRenderbuffers");
    GL_LOAD(BindRenderbuffer, PFN_GBRB, "glBindRenderbuffer");
    GL_LOAD(RenderbufferStorage, PFN_GRBS, "glRenderbufferStorage");
    GL_LOAD(BlitFramebuffer, PFN_GBLIT, "glBlitFramebuffer");
    GL_LOAD(Flush, PFN_GFLUSH, "glFlush");
    GL_LOAD(Finish, PFN_GFINISH, "glFinish");
    ngl.EGLImageTargetTexture2D = (GD_ImageTargetTexture2D)egl_GetProcAddress("glEGLImageTargetTexture2DOES");
    if (!ngl.EGLImageTargetTexture2D) {
        nlog("native: missing glEGLImageTargetTexture2DOES");
        return false;
    }
#undef GL_LOAD
    egl_ready = true;
    nlog("native: EGL %d.%d ready; desktop GL entry points loaded; fence_sync=%d",
         major, minor, native_fence_sync);
    return true;
}
