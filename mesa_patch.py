#!/usr/bin/env python3
"""Patch JimVulkan/mali-panfrost for stock Ludashi AHB presentation on Android."""
import sys
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else "mesa-src")

def edit(rel, pairs):
    p = root / rel
    s = p.read_text()
    for old, new in pairs:
        if old not in s:
            raise SystemExit(f"missing pattern in {rel}: {old[:80]!r}")
        s = s.replace(old, new, 1)
    p.write_text(s)

edit("src/android_stub/meson.build", [(
"""if with_android_stub
  stub_libs = []
  lib_names = ['hardware', 'log', 'nativewindow', 'sync']

  if with_libbacktrace
    lib_names += ['backtrace']
  endif

  foreach lib : lib_names
    stub_libs += shared_library(
      lib,
      files(lib + '_stub.cpp'),
      include_directories : inc_include,
      install : false,
    )
  endforeach

  dep_android = declare_dependency(
    link_with : stub_libs,
  )
endif
""",
"""if with_android_stub
  # Only gralloc module lookup is stubbed; nativewindow and log come from
  # the public Android system libraries so AHardwareBuffer calls are real.
  stub_hardware = static_library(
    'hardware_stub',
    files('hardware_stub.cpp'),
    include_directories : inc_include,
    install : false,
  )

  dep_android = declare_dependency(
    link_with : stub_hardware,
    link_args : ['-lnativewindow', '-llog', '-landroid'],
  )
endif
""")])

edit("src/android_stub/hardware_stub.cpp", [(
"""#include <hardware/hardware.h>

extern "C" {

int hw_get_module(const char *id, const struct hw_module_t **module)
{
   return 0;
}

}
""",
"""#include <hardware/hardware.h>
#include <vndk/window.h>
#include <errno.h>

extern "C" {

int hw_get_module(const char *id, const struct hw_module_t **module)
{
   (void)id;
   if (module)
      *module = nullptr;
   return -1;
}

/* VNDK ANativeWindow hooks are not in the public NDK stub libraries.
 * Gladio uses the AHardwareBuffer EGLImage path, so these are fallbacks. */
int ANativeWindow_dequeueBuffer(ANativeWindow *window, ANativeWindowBuffer **buffer, int *fenceFd)
{
   (void)window; (void)buffer; (void)fenceFd;
   return -ENOSYS;
}

int ANativeWindow_queueBuffer(ANativeWindow *window, ANativeWindowBuffer *buffer, int fenceFd)
{
   (void)window; (void)buffer; (void)fenceFd;
   return -ENOSYS;
}

int ANativeWindow_cancelBuffer(ANativeWindow *window, ANativeWindowBuffer *buffer, int fenceFd)
{
   (void)window; (void)buffer; (void)fenceFd;
   return -ENOSYS;
}

int ANativeWindow_setSwapInterval(ANativeWindow *window, int interval)
{
   (void)window; (void)interval;
   return -ENOSYS;
}

int ANativeWindow_query(const ANativeWindow *window, ANativeWindowQuery query, int *value)
{
   (void)window; (void)query; (void)value;
   return -ENOSYS;
}

int ANativeWindow_setSharedBufferMode(ANativeWindow *window, bool sharedBufferMode)
{
   (void)window; (void)sharedBufferMode;
   return -ENOSYS;
}

int ANativeWindow_setUsage(ANativeWindow *window, uint64_t usage)
{
   (void)window; (void)usage;
   return -ENOSYS;
}

}
""")])

edit("src/util/libsync.h", [
("#if DETECT_OS_ANDROID\n", "#if 0 /* use generic poll/ioctl sync path; no libsync dependency */\n"),
("(poll_end.tv_nsec - poll_end.tv_nsec)", "(poll_end.tv_nsec - poll_start.tv_nsec)"),
])

edit("src/egl/main/eglentrypoint.h", [(
"EGL_ENTRYPOINT(eglGetMscRateANGLE)\nEGL_ENTRYPOINT(eglGetPlatformDisplay)\n",
"EGL_ENTRYPOINT(eglGetMscRateANGLE)\n#ifdef HAVE_ANDROID_PLATFORM\nEGL_ENTRYPOINT(eglGetNativeClientBufferANDROID)\n#endif\nEGL_ENTRYPOINT(eglGetPlatformDisplay)\n",
)])

edit("src/egl/main/eglapi.c", [(
"""static EGLBoolean EGLAPIENTRY
eglGetMscRateANGLE(EGLDisplay dpy, EGLSurface surface, EGLint *numerator,
                   EGLint *denominator)
{
   _EGLDisplay *disp = _eglLockDisplay(dpy);
   _EGLSurface *surf = _eglLookupSurface(surface, disp);
   EGLBoolean ret;

   _EGL_FUNC_START(disp, EGL_OBJECT_SURFACE_KHR, surf);

   _EGL_CHECK_SURFACE(disp, surf, EGL_FALSE);
   if (!disp->Extensions.ANGLE_sync_control_rate)
      RETURN_EGL_EVAL(disp, EGL_FALSE);

   if (!numerator || !denominator)
      RETURN_EGL_ERROR(disp, EGL_BAD_PARAMETER, EGL_FALSE);

   ret = disp->Driver->GetMscRateANGLE(disp, surf, numerator, denominator);

   RETURN_EGL_EVAL(disp, ret);
}
""",
"""static EGLBoolean EGLAPIENTRY
eglGetMscRateANGLE(EGLDisplay dpy, EGLSurface surface, EGLint *numerator,
                   EGLint *denominator)
{
   _EGLDisplay *disp = _eglLockDisplay(dpy);
   _EGLSurface *surf = _eglLookupSurface(surface, disp);
   EGLBoolean ret;

   _EGL_FUNC_START(disp, EGL_OBJECT_SURFACE_KHR, surf);

   _EGL_CHECK_SURFACE(disp, surf, EGL_FALSE);
   if (!disp->Extensions.ANGLE_sync_control_rate)
      RETURN_EGL_EVAL(disp, EGL_FALSE);

   if (!numerator || !denominator)
      RETURN_EGL_ERROR(disp, EGL_BAD_PARAMETER, EGL_FALSE);

   ret = disp->Driver->GetMscRateANGLE(disp, surf, numerator, denominator);

   RETURN_EGL_EVAL(disp, ret);
}

#ifdef HAVE_ANDROID_PLATFORM
static EGLClientBuffer EGLAPIENTRY
eglGetNativeClientBufferANDROID(const struct AHardwareBuffer *buffer)
{
   if (!buffer)
      return NULL;
   return (EGLClientBuffer)(void *)buffer;
}
#endif
""")])

p = root / "src/egl/drivers/dri2/platform_android.c"
s = p.read_text()
marker = '#include "platform_android.h"\n'
assert marker in s
s = s.replace(marker, marker + '#include <vndk/hardware_buffer.h>\n', 1)
# util/libsync.h supplies static inline sync helpers; the Android stub header
# would clash with them, so do not include it here.
s = s.replace('#include <sync/sync.h>\n', '', 1)

marker = "static struct dri_image *\ndroid_create_image_from_native_buffer("
assert marker in s
helper = """static const native_handle_t *
ahb_get_native_handle(const struct AHardwareBuffer *ahb)
{
   typedef const native_handle_t *(*get_handle_fn)(const struct AHardwareBuffer *);
   static get_handle_fn fn;
   static void *nw_handle;
   if (!fn) {
      fn = (get_handle_fn)dlsym(RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");
      if (!fn) {
         if (!nw_handle)
            nw_handle = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
         if (nw_handle)
            fn = (get_handle_fn)dlsym(nw_handle, "AHardwareBuffer_getNativeHandle");
      }
   }
   return fn ? fn(ahb) : NULL;
}

"""
s = s.replace(marker, helper + marker, 1)

start = s.index("static _EGLImage *\ndri2_create_image_android_native_buffer(")
end = s.index("static _EGLImage *\ndroid_create_image_khr(", start)
new_fn = """static _EGLImage *
dri2_create_image_android_native_buffer(_EGLDisplay *disp, _EGLContext *ctx,
                                        struct ANativeWindowBuffer *buf)
{
   if (ctx != NULL) {
      /* From the EGL_ANDROID_image_native_buffer spec:
       *
       *     * If <target> is EGL_NATIVE_BUFFER_ANDROID and <ctx> is not
       *       EGL_NO_CONTEXT, the error EGL_BAD_CONTEXT is generated.
       */
      _eglError(EGL_BAD_CONTEXT,
                "eglCreateEGLImageKHR: for "
                "EGL_NATIVE_BUFFER_ANDROID, the context must be "
                "EGL_NO_CONTEXT");
      return NULL;
   }

   if (!buf) {
      _eglError(EGL_BAD_PARAMETER, "eglCreateEGLImageKHR");
      return NULL;
   }

   /* Gladio passes the AHardwareBuffer* straight from
    * eglGetNativeClientBufferANDROID as the native client buffer. */
   struct AHardwareBuffer *ahb = (struct AHardwareBuffer *)buf;
   struct AHardwareBuffer_Desc desc;
   AHardwareBuffer_describe(ahb, &desc);
   const native_handle_t *handle = ahb_get_native_handle(ahb);
   if (!handle || handle->numFds <= 0 || desc.width == 0 || desc.height == 0) {
      _eglLog(_EGL_WARNING,
              "android: invalid AHardwareBuffer (handle %p fds %d, %ux%u fmt 0x%x)",
              handle, handle ? handle->numFds : -1, desc.width, desc.height,
              desc.format);
      _eglError(EGL_BAD_PARAMETER, "eglCreateEGLImageKHR");
      return NULL;
   }

   struct dri2_egl_display *dri2_dpy = dri2_egl_display(disp);
   struct u_gralloc_buffer_basic_info buf_info;
   struct u_gralloc_buffer_color_info color_info;
   struct u_gralloc_buffer_handle gr_handle = {
      .handle = (native_handle_t *)handle,
      .hal_format = desc.format,
      .pixel_stride = desc.stride,
   };
   struct dri_image *dri_image = NULL;

   u_gralloc_xclipse_dump("egl", (native_handle_t *)handle);

   if (u_gralloc_get_buffer_basic_info(dri2_dpy->gralloc, &gr_handle,
                                       &buf_info)) {
      _eglLog(_EGL_WARNING, "android: AHardwareBuffer basic info failed");
      return NULL;
   }
   if (u_gralloc_get_buffer_color_info(dri2_dpy->gralloc, &gr_handle,
                                       &color_info)) {
      _eglLog(_EGL_WARNING, "android: AHardwareBuffer color info failed");
      return NULL;
   }

   dri_image = droid_create_image_from_buffer_info(dri2_dpy, desc.width, desc.height,
                                                 &buf_info, &color_info, ahb);
   if (!dri_image) {
      buf_info.modifier = DRM_FORMAT_MOD_INVALID;
      dri_image = droid_create_image_from_buffer_info(
         dri2_dpy, desc.width, desc.height, &buf_info, &color_info, ahb);
   }

   if (dri_image) {
#if ANDROID_API_LEVEL >= 26
      AHardwareBuffer_acquire(ahb);
#endif
      return dri2_create_image_from_dri(disp, dri_image);
   }

   return NULL;
}

"""
s = s[:start] + new_fn + s[end:]
s = s.replace("      AHardwareBuffer_release(\n         ANativeWindowBuffer_getHardwareBuffer(loaderPrivate));",
              "      AHardwareBuffer_release((AHardwareBuffer *)loaderPrivate);", 1)
p.write_text(s)
print("patched", root)

# Load optional diagnostics patch kept next to this script
_diag = Path(__file__).with_name("diag_patch.py")
if _diag.exists():
    exec(compile(_diag.read_text(), str(_diag), "exec"), globals())
