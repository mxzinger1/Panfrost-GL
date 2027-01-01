#include "native_bridge_part1.inc"
#include "native_bridge_part2.inc"

/* Keep the real entry points under internal names so the exported wrappers
 * below can remap default-framebuffer binds without bypassing the bridge. */
extern __GLXextFuncPtr dbg_orig_glXGetProcAddress(const GLubyte* procName);
#define glBindFramebuffer dbg_orig_glBindFramebuffer
#include "native_bridge_part3.inc"
#undef glBindFramebuffer
#define glXGetProcAddress dbg_orig_glXGetProcAddress
#define glXGetProcAddressARB dbg_orig_glXGetProcAddressARB
#include "native_bridge_tail.inc"
#undef glXGetProcAddress
#undef glXGetProcAddressARB

GD_PUBLIC void GL_APIENTRY glBindFramebuffer(GLenum target, GLuint framebuffer);

/* Winlator's default env turns Mesa's GL thread on. Our swap path calls Mesa
 * directly for the blit and fence, so disable it before Mesa loads. */
__attribute__((constructor)) static void native_bridge_no_glthread(void) {
    setenv("mesa_glthread", "false", 1);
}

GD_PUBLIC void GL_APIENTRY glBindFramebuffer(GLenum target, GLuint framebuffer) {
    dbg_orig_glBindFramebuffer(target, framebuffer);
}

GD_PUBLIC __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName) {
    if (!procName) return NULL;
    if (strcmp((const char*)procName, "glBindFramebuffer") == 0 ||
        strcmp((const char*)procName, "glBindFramebufferEXT") == 0 ||
        strcmp((const char*)procName, "glBindFramebufferARB") == 0)
        return (__GLXextFuncPtr)glBindFramebuffer;
    return dbg_orig_glXGetProcAddress(procName);
}

GD_PUBLIC __GLXextFuncPtr glXGetProcAddressARB(const GLubyte* procName) {
    return glXGetProcAddress(procName);
}
