#include "native_bridge_part1.inc"
#include "native_bridge_part2.inc"
#include "native_bridge_debug.inc"
#include "native_bridge_probe.inc"

/* Rename the original GLX/GL entry points so the wrappers below can trace them. */
extern __GLXextFuncPtr dbg_orig_glXGetProcAddress(const GLubyte* procName);
#define glBindFramebuffer dbg_orig_glBindFramebuffer
#include "native_bridge_part3.inc"
#undef glBindFramebuffer
#define glXSwapBuffers dbg_orig_glXSwapBuffers
#define glXGetProcAddress dbg_orig_glXGetProcAddress
#define glXGetProcAddressARB dbg_orig_glXGetProcAddressARB
#define glXMakeCurrent dbg_orig_glXMakeCurrent
#define glXMakeContextCurrent dbg_orig_glXMakeContextCurrent
#define glXCreatePbuffer dbg_orig_glXCreatePbuffer
#include "native_bridge_tail.inc"
#undef glXSwapBuffers
#undef glXGetProcAddress
#undef glXGetProcAddressARB
#undef glXMakeCurrent
#undef glXMakeContextCurrent
#undef glXCreatePbuffer
#undef glBindFramebuffer

GD_PUBLIC void GL_APIENTRY glBindFramebuffer(GLenum target, GLuint framebuffer);

/* Winlator's default env turns Mesa's GL thread on. Our swap path calls Mesa
 * directly for the blit and fence, so disable it before Mesa loads. */
__attribute__((constructor)) static void native_bridge_no_glthread(void) {
    setenv("mesa_glthread", "false", 1);
}

static void dbg_mc_log(const char* what, Display* dpy, GLXDrawable draw, GLXDrawable read) {
    GLXContext cur = current_locked();
    int tid = (int)gettid();
    char key[160];
    snprintf(key, sizeof(key), "%s %d %u %lu %lu", what, tid, cur ? cur->token : 0,
             (unsigned long)draw, (unsigned long)read);
    static char last[160];
    static unsigned changes;
    if (strcmp(key, last) == 0) return;
    strncpy(last, key, sizeof(last) - 1);
    last[sizeof(last) - 1] = 0;
    changes++;
    nlog("diag: mc #%u %s tid=%d ctx=%s token=%u draw=%lu read=%lu dpyok=%d",
         changes, what, tid, cur ? "yes" : "no", cur ? cur->token : 0,
         (unsigned long)draw, (unsigned long)read, cur && dpy && cur->display->dpy == dpy);
}

GD_PUBLIC Bool glXMakeContextCurrent(Display* dpy, GLXDrawable draw, GLXDrawable read, GLXContext c) {
    Bool ok = dbg_orig_glXMakeContextCurrent(dpy, draw, read, c);
    dbg_mc_log(ok ? "ctxcur:ok" : "ctxcur:fail", dpy, draw, read);
    return ok;
}

GD_PUBLIC Bool glXMakeCurrent(Display* dpy, GLXDrawable draw, GLXContext c) {
    Bool ok = dbg_orig_glXMakeContextCurrent(dpy, draw, draw, c);
    dbg_mc_log(ok ? "current:ok" : "current:fail", dpy, draw, draw);
    return ok;
}

GD_PUBLIC GLXPbuffer glXCreatePbuffer(Display* dpy, GLXFBConfig config, const int* attrs) {
    GLXPbuffer r = dbg_orig_glXCreatePbuffer(dpy, config, attrs);
    nlog("diag: createPbuffer tid=%d id=%lu attrs0=%d", (int)gettid(), (unsigned long)r, attrs ? attrs[0] : 0);
    return r;
}

GD_PUBLIC void GL_APIENTRY glBindFramebuffer(GLenum target, GLuint framebuffer) {
    static char seen[64][96];
    static unsigned nseen, calls;
    calls++;
    int tid = (int)gettid();
    GLXContext c = current_locked();
    char key[96];
    snprintf(key, sizeof(key), "%d/%u/%u/%x", tid, c ? c->token : 0, framebuffer, (unsigned)target);
    int known = 0;
    for (unsigned i = 0; i < nseen; i++) if (strcmp(seen[i], key) == 0) { known = 1; break; }
    if (!known && nseen < 64) {
        strncpy(seen[nseen], key, sizeof(seen[0]) - 1);
        seen[nseen][sizeof(seen[0]) - 1] = 0;
        nseen++;
        nlog("diag: bindfb new #%u tid=%d ctx=%u target=0x%x fb=%u draw=%dx%d appfbo=%u",
             calls, tid, c ? c->token : 0, (unsigned)target, framebuffer,
             c && c->draw ? (int)c->draw->width : 0, c && c->draw ? (int)c->draw->height : 0,
             c ? c->app_draw_fbo : 0);
    } else if (!known) {
        nlog("diag: bindfb other #%u tid=%d ctx=%u target=0x%x fb=%u", calls, tid,
             c ? c->token : 0, (unsigned)target, framebuffer);
    } else if ((calls % 3000) == 0) {
        nlog("diag: bindfb tick #%u tid=%d ctx=%u target=0x%x fb=%u appfbo=%u", calls, tid,
             c ? c->token : 0, (unsigned)target, framebuffer, c ? c->app_draw_fbo : 0);
    }
    dbg_orig_glBindFramebuffer(target, framebuffer);
}

GD_PUBLIC void glXSwapBuffers(Display* dpy, GLXDrawable drawable) {
    dbg_start();
    dbg_swaps = dbg_swaps + 1;
    unsigned swaps = dbg_swaps;
    int tid = (int)gettid();
    {
        GLXContext c = current_locked();
        if (!c || c->draw_id != drawable) {
            static unsigned mism;
            mism++;
            if (mism <= 5 || (mism % 200) == 0)
                nlog("diag: swap mismatch #%u ctx=%s draw=%lu want=%lu tid=%d",
                     mism, c ? "yes" : "no", c ? (unsigned long)c->draw_id : 0ul,
                     (unsigned long)drawable, tid);
        }
    }
    uint64_t start = dbg_ns();
    dbg_set_stage("swap:run");
    dbg_orig_glXSwapBuffers(dpy, drawable);
    uint64_t ms = (dbg_ns() - start) / 1000000ull;
    if (ms > 300)
        nlog("diag: slow swap #%u took %llu ms", swaps, (unsigned long long)ms);
    if (swaps == 1 || (swaps % 20) == 0)
        dbg_probe_now(swaps, tid);
    dbg_last_swap_ns = dbg_ns();
    dbg_set_stage("swap:idle");
}

GD_PUBLIC void GL_APIENTRY glBindFramebufferEXT(GLenum target, GLuint framebuffer) {
    glBindFramebuffer(target, framebuffer);
}

GD_PUBLIC void GL_APIENTRY glBindFramebufferARB(GLenum target, GLuint framebuffer) {
    glBindFramebuffer(target, framebuffer);
}

GD_PUBLIC __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName) {
    if (!procName) return NULL;
    dbg_start();
    if (strcmp((const char*)procName, "glBindFramebuffer") == 0 ||
        strcmp((const char*)procName, "glBindFramebufferEXT") == 0 ||
        strcmp((const char*)procName, "glBindFramebufferARB") == 0)
        return (__GLXextFuncPtr)glBindFramebuffer;
    void* traced = dbg_gl_proc((const char*)procName);
    __GLXextFuncPtr r = traced ? (__GLXextFuncPtr)traced : dbg_orig_glXGetProcAddress(procName);
    const char* nm = (const char*)procName;
    if (strncmp(nm, "gl", 2) == 0 || strncmp(nm, "egl", 3) == 0) {
        static char seen[400][64];
        static unsigned nseen, calls;
        calls++;
        char key[64];
        snprintf(key, sizeof(key), "%s", nm);
        int known = 0;
        for (unsigned i = 0; i < nseen; i++) if (strcmp(seen[i], key) == 0) { known = 1; break; }
        if (!known && nseen < 400) {
            strncpy(seen[nseen], key, sizeof(seen[0]) - 1);
            seen[nseen][sizeof(seen[0]) - 1] = 0;
            nseen++;
            nlog("diag: glproc #%u %s -> %s", calls, key, r ? "ok" : "NULL");
        }
    }
    return r;
}

GD_PUBLIC __GLXextFuncPtr glXGetProcAddressARB(const GLubyte* procName) {
    return glXGetProcAddress(procName);
}
