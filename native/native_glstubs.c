/*
 * Desktop OpenGL entry points for the native Gladio bridge.
 *
 * These wrappers forward to Mesa's shared glapi dispatch table, which lives
 * in the embedded libgallium_dri.so. Overridden entry points (FBO 0 mapping,
 * Panfrost GL strings) are renamed so native_bridge.c can provide them.
 */
#include <dlfcn.h>
#include "glapi/glapi_priv.h"

#undef GET_DISPATCH
static struct _glapi_table* native_get_dispatch(void) {
    static struct _glapi_table* (*fn)(void);
    if (!fn) fn = (struct _glapi_table* (*)(void))dlsym(RTLD_DEFAULT, "_mesa_glapi_get_dispatch");
    return fn ? fn() : NULL;
}
#define GET_DISPATCH() native_get_dispatch()

#define glBindFramebuffer native_generated_glBindFramebuffer
#define glGetIntegerv native_generated_glGetIntegerv
#define glDrawBuffer native_generated_glDrawBuffer
#define glDrawBuffers native_generated_glDrawBuffers
#define glReadBuffer native_generated_glReadBuffer
#define glGetString native_generated_glGetString

#define MAPI_TMP_DEFINES
#define MAPI_TMP_PUBLIC_ENTRIES_NO_HIDDEN
#include "glapi_mapi_tmp.h"
