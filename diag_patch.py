# Diagnostics and AHB fixes for the Panfrost-GL build.
LOG = "/storage/emulated/0/winlator/panfrost_bridge.log"

# --- Malidio runtime ---
rp = root.resolve().parent / "malidio-src/src/direct_runtime.c"
assert rp.exists(), f"Malidio runtime not found: {rp}"
rs = rp.read_text()
rs = rs.replace("#include <unistd.h>\n",
                "#include <unistd.h>\n#include <stdio.h>\n#include <fcntl.h>\n", 1)

old = """static void error(const char* fmt, ...) {
    va_list args; va_start(args, fmt);
    vsnprintf(error_text, sizeof(error_text), fmt, args); va_end(args);
}
"""
new = """void pf_log(const char* fmt, ...) {
    va_list args; va_start(args, fmt);
    FILE* f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");
    if (f) { vfprintf(f, fmt, args); fputc('\\n', f); fclose(f); }
    va_end(args);
}
static void error(const char* fmt, ...) {
    va_list args; va_start(args, fmt);
    vsnprintf(error_text, sizeof(error_text), fmt, args); va_end(args);
    pf_log("runtime error: %s", error_text);
}
"""
assert old in rs
rs = rs.replace(old, new, 1)

old = "static int initialize(void) {\n    if (display) return 1;\n"
new = """static int initialize(void) {
    if (display) return 1;
    static int logged;
    if (!logged) {
        logged = 1;
        pf_log("runtime: init pid=%d uid=%d", (int)getpid(), (int)getuid());
        char cmdline[256]; int cfd = open("/proc/self/cmdline", O_RDONLY);
        int cn = cfd >= 0 ? (int)read(cfd, cmdline, sizeof(cmdline)-1) : -1;
        if (cfd >= 0) close(cfd);
        if (cn > 0) { cmdline[cn] = 0; for (int i=0;i<cn-1;i++) if (!cmdline[i]) cmdline[i]=' '; pf_log("runtime: cmdline=%s", cmdline); }
        const char* e;
#define PFL_ENV(n) e=getenv(n); pf_log("runtime: env " n "=%s", e?e:"(unset)")
        PFL_ENV("GLADIO_DISPLAYX"); PFL_ENV("GLADIO_AHB_MODE");
        PFL_ENV("MESA_KBASE_NODE"); PFL_ENV("MESA_LOADER_DRIVER_OVERRIDE");
        PFL_ENV("PAN_EXPERIMENTAL_KBASE_GL");
        PFL_ENV("GLADIO_SYNC_PRESENT"); PFL_ENV("GLADIO_DIRECT_PRESENT");
        PFL_ENV("GLADIO_PROFILE");
#undef PFL_ENV
    }
"""
assert old in rs
rs = rs.replace(old, new, 1)

rs = rs.replace('    if (!candidate || !host_Initialize(candidate, &major, &minor)) {\n        error("EGL initialization failed: 0x%x", host_GetError()); goto fail;\n    }\n',
                '    if (!candidate || !host_Initialize(candidate, &major, &minor)) {\n        error("EGL initialization failed: 0x%x", host_GetError()); goto fail;\n    }\n    pf_log("runtime: eglInitialize ok %d.%d", major, minor);\n', 1)
rs = rs.replace('    if (!host_ChooseConfig(candidate, attrs, &config, 1, &count) || count != 1) {\n        error("No RGBA8/depth24/stencil8 GLES pbuffer config"); goto fail;\n    }\n',
                '    if (!host_ChooseConfig(candidate, attrs, &config, 1, &count) || count != 1) {\n        pf_log("runtime: eglChooseConfig failed err=0x%x count=%d", host_GetError(), count);\n        error("No RGBA8/depth24/stencil8 GLES pbuffer config"); goto fail;\n    }\n    pf_log("runtime: eglChooseConfig count=%d", count);\n', 1)
rs = rs.replace('    display = candidate;\n    return 1;\n',
                '    pf_log("runtime: EGL ready");\n    display = candidate;\n    return 1;\n', 1)

rs = rs.replace('GDTarget* gd_target_create(int width, int height, int native) {\n',
                'GDTarget* gd_target_create(int width, int height, int native) {\n    pf_log("runtime: target create enter %dx%d native=%d", width, height, native);\n', 1)
old = """        } else {
            alloc_rc = AHardwareBuffer_allocate(&desc, &t->buffer);
        }
"""
new = """        } else {
            /* Private render target: force a linear layout for Panfrost. */
            desc.usage |= AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
            alloc_rc = AHardwareBuffer_allocate(&desc, &t->buffer);
        }
"""
assert old in rs
rs = rs.replace(old, new, 1)
rs = rs.replace('        if (alloc_rc) goto fail;\n',
                '        pf_log("runtime: AHardwareBuffer_allocate rc=%d usage=0x%llx", alloc_rc, (unsigned long long)desc.usage);\n        if (alloc_rc) goto fail;\n', 1)
rs = rs.replace('        if (!t->image) goto fail;\n',
                '        if (!t->image) { pf_log("runtime: eglCreateImageKHR failed err=0x%x", host_GetError()); goto fail; }\n        pf_log("runtime: AHB image created %dx%d", width, height);\n', 1)
rs = rs.replace('    t->next=targets; targets=t; goto out;\n',
                '    pf_log("runtime: target %dx%d native=%d created", width, height, native);\n    t->next=targets; targets=t; goto out;\n', 1)

old = """int gd_target_send(GDTarget* t, int fd) {
"""
new = """void gd_target_probe(GDTarget* t, const char* tag) {
#ifdef __ANDROID__
    static unsigned probes;
    unsigned n = ++probes;
    if (n > 8 && n % 60 != 0) return;
    pthread_mutex_lock(&runtime_mutex);
    if (target_valid(t) && t->buffer) {
        AHardwareBuffer_Desc d; AHardwareBuffer_describe(t->buffer, &d);
        void* p = NULL;
        int rc = AHardwareBuffer_lock(t->buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, &p);
        if (rc == 0 && p) {
            uint32_t* q = (uint32_t*)p;
            unsigned stride = d.stride ? d.stride : d.width;
            unsigned total = 0, nz = 0;
            uint32_t first = 0, center = 0;
            for (unsigned y = 0; y < d.height; y += 8) {
                for (unsigned x = 0; x < d.width; x += 8) {
                    uint32_t v = q[(size_t)y * stride + x];
                    if (!total) first = v;
                    if (v & 0x00FFFFFFu) nz++;
                    total++;
                }
            }
            center = q[(size_t)(d.height / 2) * stride + d.width / 2];
            pf_log("probe[%u] %s: t=%p %ux%u stride=%u fmt=%u first=0x%08x center=0x%08x nonblack=%u/%u",
                   n, tag, (void*)t, d.width, d.height, stride, d.format, first, center, nz, total);
            AHardwareBuffer_unlock(t->buffer, NULL);
        } else {
            pf_log("probe[%u] %s: lock rc=%d ptr=%p", n, tag, rc, p);
        }
    } else {
        pf_log("probe[%u] %s: invalid t=%p", n, tag, (void*)t);
    }
    pthread_mutex_unlock(&runtime_mutex);
#else
    (void)t; (void)tag;
#endif
}

int gd_target_send(GDTarget* t, int fd) {
"""
assert old in rs
rs = rs.replace(old, new, 1)

rs = rs.replace('GDContext* gd_context_create(int width,int height,GDContext* shared) {\n',
                'GDContext* gd_context_create(int width,int height,GDContext* shared) {\n    pf_log("runtime: context create enter %dx%d shared=%p", width, height, (void*)shared);\n', 1)
rs = rs.replace('    c->egl=host_CreateContext(display,config,shared?shared->egl:EGL_NO_CONTEXT,attrs);\n    if(!c->egl)goto fail;\n',
                '    for (EGLint minor = 2; minor >= 0 && !c->egl; minor--) {\n        attrs[3] = minor;\n        c->egl=host_CreateContext(display,config,shared?shared->egl:EGL_NO_CONTEXT,attrs);\n        pf_log("runtime: eglCreateContext %d.%d=%p err=0x%x", attrs[1], attrs[3], (void*)c->egl, host_GetError());\n    }\n    if(!c->egl)goto fail;\n', 1)
rs = rs.replace('    c->surface=host_CreatePbufferSurface(display,config,size);\n',
                '    c->surface=host_CreatePbufferSurface(display,config,size);\n    pf_log("runtime: eglCreatePbufferSurface=%p err=0x%x", (void*)c->surface, host_GetError());\n', 1)
rs = rs.replace('    c->next=contexts;contexts=c;goto out;\n',
                '    pf_log("runtime: context created ok");\n    c->next=contexts;contexts=c;goto out;\n', 1)
rs = rs.replace('int gd_context_bind(GDContext* c,GDTarget* draw,GDTarget* read) {\n',
                'int gd_context_bind(GDContext* c,GDTarget* draw,GDTarget* read) {\n    pf_log("runtime: context bind c=%p draw=%p read=%p", (void*)c, (void*)draw, (void*)read);\n', 1)
rs = rs.replace('        if(!c->initialized){GLRenderer_initOnEGLContext(&c->renderer);detect_host_capabilities(&c->renderer);',
                '        if(!c->initialized){GLRenderer_initOnEGLContext(&c->renderer);pf_log("runtime: renderer initialized");detect_host_capabilities(&c->renderer);pf_log("runtime: host renderer=%s", glGetString(GL_RENDERER) ? (const char*)glGetString(GL_RENDERER) : "(null)");', 1)
rp.write_text(rs)

# --- target.h prototype for the probe ---
tp = root.resolve().parent / "malidio-src/include/target.h"
assert tp.exists(), f"Malidio target header not found: {tp}"
ts = tp.read_text()
old = "int gd_target_send(GDTarget* target, int socket_fd);\n"
new = "int gd_target_send(GDTarget* target, int socket_fd);\nvoid gd_target_probe(GDTarget* target, const char* tag);\n"
assert old in ts
ts = ts.replace(old, new, 1)
tp.write_text(ts)

# --- Present path diagnostics ---
gp = root.resolve().parent / "malidio-src/src/direct_glx.c"
assert gp.exists(), f"Malidio GLX source not found: {gp}"
gls = gp.read_text()
gls = gls.replace('extern void gd_dsa_materialize(unsigned keep);\n',
                  'extern void gd_dsa_materialize(unsigned keep);\nextern void pf_log(const char* fmt, ...);\n', 1)
old = """    GDFrame* frame = p->active?p->active:frame_for_slot(p,p->nextSlot);
"""
assert old in gls
gls = gls.replace(old, """    GDFrame* frame = p->active?p->active:frame_for_slot(p,p->nextSlot);
    if (!frame) pf_log("present: no frame slot=%u active=%d", p->nextSlot, p->active != NULL);
""", 1)
old = """    if (!gd_context_prepare_present(frame->target)) {

        println("gladio: AHB presentation preparation failed");
        goto out;
    }
"""
assert old in gls
gls = gls.replace(old, """    if (!gd_context_prepare_present(frame->target)) {
        pf_log("present: prepare failed target=%p direct=%d", (void*)frame->target, direct);
        println("gladio: AHB presentation preparation failed");
        goto out;
    }
""", 1)
old = """        gpu_fence = frame->waitFence && !finish ?
            gd_present_create_fence(p->profile?&stages[SWAP_FENCE]:NULL,
                                    p->profile?&stages[SWAP_FLUSH]:NULL) : NULL;
        if (!gpu_fence) {
            stage_start=p->profile?profile_time():0;
            glFinish();
            profile_swap_stage(p,stages,SWAP_FINISH,stage_start);
        }
    }
    GLRenderer_resetStreamKicks(currentRenderer);
"""
new = """        gpu_fence = frame->waitFence && !finish ?
            gd_present_create_fence(p->profile?&stages[SWAP_FENCE]:NULL,
                                    p->profile?&stages[SWAP_FLUSH]:NULL) : NULL;
        if (!gpu_fence) {
            stage_start=p->profile?profile_time():0;
            glFinish();
            profile_swap_stage(p,stages,SWAP_FINISH,stage_start);
        }
    }
    /* Diagnostics: finish here so the AHB probe reads completed pixels. */
    glFinish();
    gd_target_probe(frame->target, "present");
    static unsigned pdiag_count;
    unsigned pdiag_id = ++pdiag_count;
    int pdiag = pdiag_id <= 8 || pdiag_id % 120 == 0;
    if (pdiag)
        pf_log("present[%u]: win=%lu pixmap=%u target=%p %ux%u direct=%d use_dx=%d fd_path=%d fence_fd=%d gpu_fence=%p finish=%d",
               pdiag_id, (unsigned long)p->window, frame->pixmap, (void*)frame->target,
               width, height, direct, use_dx, use_x11_fd, fence_fd, gpu_fence, finish);
    GLRenderer_resetStreamKicks(currentRenderer);
"""
assert old in gls
gls = gls.replace(old, new, 1)
old = """    if (use_dx) {
        if (!gd_displayx_present(p->dx, p->dxSwapchainId, currentSlot, ++p->dxPresentId, fence_fd)) {
            dx_disable(p);
            p->nextSlot = next;
            goto out;
        }
        fence_fd = -1;
    } else if (use_x11_fd && fence_fd >= 0) {
        if (!gd_wire_present_fd(p->wire, p->window, frame->pixmap, serial, pace, fence_fd)) {
            p->nextSlot = next;
            goto out;
        }
        fence_fd = -1;
    } else {
"""
new = """    if (use_dx) {
        if (!gd_displayx_present(p->dx, p->dxSwapchainId, currentSlot, ++p->dxPresentId, fence_fd)) {
            pf_log("present[%u]: displayx failed err=%s", pdiag_id, gd_displayx_error(p->dx));
            dx_disable(p);
            p->nextSlot = next;
            goto out;
        }
        if (pdiag) pf_log("present[%u]: displayx ok", pdiag_id);
        fence_fd = -1;
    } else if (use_x11_fd && fence_fd >= 0) {
        if (!gd_wire_present_fd(p->wire, p->window, frame->pixmap, serial, pace, fence_fd)) {
            pf_log("present[%u]: wire_fd failed err=%s", pdiag_id, gd_wire_error(p->wire));
            p->nextSlot = next;
            goto out;
        }
        if (pdiag) pf_log("present[%u]: wire_fd ok", pdiag_id);
        fence_fd = -1;
    } else {
"""
assert old in gls
gls = gls.replace(old, new, 1)
old = """        if (!gd_wire_present(p->wire, p->window, frame->pixmap, serial, pace, presentBase, frame->waitFence,
                             gpu_fence)){
            p->nextSlot=next;
            goto out;
        }
        if(pace)p->queuedMsc=presentBase+(unsigned)pace;
    }
"""
new = """        if (!gd_wire_present(p->wire, p->window, frame->pixmap, serial, pace, presentBase, frame->waitFence,
                             gpu_fence)){
            pf_log("present[%u]: wire failed err=%s", pdiag_id, gd_wire_error(p->wire));
            p->nextSlot=next;
            goto out;
        }
        if (pdiag) pf_log("present[%u]: wire ok", pdiag_id);
        if(pace)p->queuedMsc=presentBase+(unsigned)pace;
    }
"""
assert old in gls
gls = gls.replace(old, new, 1)
gp.write_text(gls)

# --- Rename the GL strings for the Panfrost build ---
gp = root.resolve().parent / "malidio-src/src/direct_gl.c"
assert gp.exists(), f"Malidio GL source not found: {gp}"
gs = gp.read_text()
gs = gs.replace('case GL_VENDOR: return (const GLubyte*)"Gladio";',
                'case GL_VENDOR: return (const GLubyte*)"Panfrost";', 1)
old_r = 'case GL_RENDERER: return (const GLubyte*)"Gladio Direct (experimental)";'
new_r = """case GL_RENDERER: {
                static char renderer_name[128];
                if (!renderer_name[0]) {
                    const char* host = gd_host_renderer();
                    int n = 0;
                    if (host) { while (host[n] && !(host[n] == ' ' && host[n + 1] == '(')) n++; }
                    if (n > 0) snprintf(renderer_name, sizeof(renderer_name), "Panfrost(%.*s)", n, host);
                    else snprintf(renderer_name, sizeof(renderer_name), "Panfrost");
                }
                return (const GLubyte*)renderer_name;
            }"""
assert old_r in gs
gs = gs.replace(old_r, new_r, 1)
gs = gs.replace('"%d.%d Gladio Direct"', '"%d.%d Panfrost"', 1)
gp.write_text(gs)

# --- Capture Malidio println output (errors, profile) in the bridge log ---
hp = root.resolve().parent / "malidio-src/include/winlator.h"
assert hp.exists(), f"Malidio winlator header not found: {hp}"
hs = hp.read_text()
old = """#include <android/log.h>
#define println(...) __android_log_print(ANDROID_LOG_DEBUG, "System.out", __VA_ARGS__)
"""
new = """#include <android/log.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
static inline void gd_log_capture(const char* fmt, ...) {
    char buf[2048];
    va_list args; va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n < 0) return;
    __android_log_write(ANDROID_LOG_DEBUG, "System.out", buf);
    if (strstr(buf, "Gladio") || strstr(buf, "gladio") || strstr(buf, "fail") ||
        strstr(buf, "Fail") || strstr(buf, "error") || strstr(buf, "Error") ||
        strstr(buf, "Missing") || strstr(buf, "missing") ||
        strstr(buf, "unsupported") || strstr(buf, "Unsupported")) {
        FILE* f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");
        if (f) { fputs("log: ", f); fputs(buf, f); fputc('\\n', f); fclose(f); }
    }
}
#define println(...) gd_log_capture(__VA_ARGS__)
"""
assert old in hs
hs = hs.replace(old, new, 1)
hp.write_text(hs)

# --- Mesa EGL Android platform ---
p = root / "src/egl/drivers/dri2/platform_android.c"
s = p.read_text()
old = '#include <vndk/hardware_buffer.h>\n'
new = """#include <vndk/hardware_buffer.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
static void pf_log(const char *fmt, ...) {
   va_list ap; va_start(ap, fmt);
   FILE *f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");
   if (f) { vfprintf(f, fmt, ap); fputc('\\n', f); fclose(f); }
   va_end(ap);
}
"""
assert old in s
s = s.replace(old, new, 1)

s = s.replace('      dri2_dpy->fd_render_gpu = loader_open_device(node ? node : "/dev/mali0");\n',
              '      dri2_dpy->fd_render_gpu = loader_open_device(node ? node : "/dev/mali0");\n      pf_log("egl: kbase open %s fd=%d errno=%d", node ? node : "/dev/mali0", dri2_dpy->fd_render_gpu, (int)errno);\n', 1)
s = s.replace('   if (!force_pure_swrast)\n      device_opened = droid_open_device(disp, disp->Options.ForceSoftware);\n',
              '   if (!force_pure_swrast)\n      device_opened = droid_open_device(disp, disp->Options.ForceSoftware);\n   pf_log("egl: droid_open_device=%d", (int)device_opened);\n', 1)
s = s.replace('   dri2_dpy->gralloc = u_gralloc_create(U_GRALLOC_TYPE_AUTO);\n',
              '   pf_log("egl: android init pid=%d uid=%d", (int)getpid(), (int)getuid());\n   dri2_dpy->gralloc = u_gralloc_create(U_GRALLOC_TYPE_AUTO);\n   pf_log("egl: gralloc=%p\\n", (void *)dri2_dpy->gralloc);\n', 1)

old = """   if (u_gralloc_get_buffer_basic_info(dri2_dpy->gralloc, &gr_handle,
                                       &buf_info)) {
      _eglLog(_EGL_WARNING, "android: AHardwareBuffer basic info failed");
      return NULL;
   }
   if (u_gralloc_get_buffer_color_info(dri2_dpy->gralloc, &gr_handle,
                                       &color_info)) {
      _eglLog(_EGL_WARNING, "android: AHardwareBuffer color info failed");
      return NULL;
   }
"""
new = """   pf_log("egl: AHB desc %ux%u fmt=0x%x stride=%u usage=0x%llx fds=%d ints=%d",
          desc.width, desc.height, desc.format, desc.stride,
          (unsigned long long)desc.usage, handle->numFds, handle->numInts);
   if (u_gralloc_get_buffer_basic_info(dri2_dpy->gralloc, &gr_handle,
                                       &buf_info)) {
      pf_log("egl: AHB gralloc basic info failed; using linear AHB fallback");
      int fl_fourcc = -1, fl_bpp = 0;
      switch (desc.format) {
      case 1: fl_fourcc = DRM_FORMAT_ABGR8888; fl_bpp = 4; break;
      case 2: fl_fourcc = DRM_FORMAT_XBGR8888; fl_bpp = 4; break;
      case 4: fl_fourcc = DRM_FORMAT_RGB565; fl_bpp = 2; break;
      default: break;
      }
      uint32_t fl_stride = (desc.stride ? desc.stride : desc.width) * fl_bpp;
      uint64_t fl_need = (uint64_t)fl_stride * desc.height;
      int fl_fd = -1;
      for (int fi = 0; fi < handle->numFds; fi++) {
         off_t fsz = lseek(handle->data[fi], 0, SEEK_END);
         lseek(handle->data[fi], 0, SEEK_SET);
         pf_log("egl: AHB fd[%d]=%d size=%lld", fi, handle->data[fi], (long long)fsz);
         if (fl_fd < 0 && fsz > 0 && (uint64_t)fsz >= fl_need)
            fl_fd = handle->data[fi];
      }
      if (fl_fd < 0 || fl_fourcc < 0 || fl_stride == 0) {
         pf_log("egl: AHB linear fallback unavailable fd=%d fourcc=%d stride=%u",
                fl_fd, fl_fourcc, fl_stride);
         return NULL;
      }
      memset(&buf_info, 0, sizeof(buf_info));
      buf_info.drm_fourcc = fl_fourcc;
      buf_info.modifier = DRM_FORMAT_MOD_LINEAR;
      buf_info.num_planes = 1;
      buf_info.fds[0] = fl_fd;
      buf_info.offsets[0] = 0;
      buf_info.strides[0] = fl_stride;
      pf_log("egl: AHB linear fallback fd=%d fourcc=0x%x stride=%u",
             fl_fd, fl_fourcc, fl_stride);
   } else {
      pf_log("egl: AHB gralloc basic info ok fourcc=0x%x mod=0x%llx planes=%d fd=%d stride=%d",
             buf_info.drm_fourcc, (unsigned long long)buf_info.modifier,
             buf_info.num_planes, buf_info.fds[0], buf_info.strides[0]);
   }
   if (u_gralloc_get_buffer_color_info(dri2_dpy->gralloc, &gr_handle,
                                       &color_info)) {
      pf_log("egl: AHB color info failed");
      _eglLog(_EGL_WARNING, "android: AHardwareBuffer color info failed");
      return NULL;
   }
"""
assert old in s
s = s.replace(old, new, 1)

old = """   dri_image = droid_create_image_from_buffer_info(dri2_dpy, desc.width, desc.height,
                                                 &buf_info, &color_info, ahb);
   if (!dri_image) {
      buf_info.modifier = DRM_FORMAT_MOD_INVALID;
      dri_image = droid_create_image_from_buffer_info(
         dri2_dpy, desc.width, desc.height, &buf_info, &color_info, ahb);
   }
"""
new = """   dri_image = droid_create_image_from_buffer_info(dri2_dpy, desc.width, desc.height,
                                                 &buf_info, &color_info, ahb);
   if (!dri_image) {
      pf_log("egl: AHB dma-buf import failed fourcc=0x%x mod=0x%llx stride=%d",
             buf_info.drm_fourcc, (unsigned long long)buf_info.modifier, buf_info.strides[0]);
      buf_info.modifier = DRM_FORMAT_MOD_INVALID;
      dri_image = droid_create_image_from_buffer_info(
         dri2_dpy, desc.width, desc.height, &buf_info, &color_info, ahb);
      if (!dri_image)
         pf_log("egl: AHB dma-buf import retry failed");
   }
"""
assert old in s
s = s.replace(old, new, 1)
p.write_text(s)
print("diagnostics and AHB fixes applied")
