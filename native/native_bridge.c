#include "native_bridge_part1.inc"
#include "native_bridge_part2.inc"
#include "native_bridge_part3.inc"
#include "native_bridge_debug.inc"
#include "native_bridge_probe.inc"

/* Rename the original GLX entry points so the wrappers below can trace them. */
extern __GLXextFuncPtr dbg_orig_glXGetProcAddress(const GLubyte* procName);
#define glXSwapBuffers dbg_orig_glXSwapBuffers
#define glXGetProcAddress dbg_orig_glXGetProcAddress
#define glXGetProcAddressARB dbg_orig_glXGetProcAddressARB
#include "native_bridge_tail.inc"
#undef glXSwapBuffers
#undef glXGetProcAddress
#undef glXGetProcAddressARB

/* Winlator's default env turns Mesa's GL thread on. Our swap path calls Mesa
 * directly for the blit and fence, so disable it before Mesa loads. */
__attribute__((constructor)) static void native_bridge_no_glthread(void) {
    setenv("mesa_glthread", "false", 1);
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

GD_PUBLIC __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName) {
    if (!procName) return NULL;
    dbg_start();
    void* traced = dbg_gl_proc((const char*)procName);
    if (traced) return (__GLXextFuncPtr)traced;
    return dbg_orig_glXGetProcAddress(procName);
}

GD_PUBLIC __GLXextFuncPtr glXGetProcAddressARB(const GLubyte* procName) {
    return glXGetProcAddress(procName);
}
