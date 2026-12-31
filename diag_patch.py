# --- diagnostics: log every stage to panfrost_bridge.log ---
LOG = "/storage/emulated/0/winlator/panfrost_bridge.log"

# Malidio runtime logging (clone is next to mesa-src)
rp = root.resolve().parent / "malidio-src/src/direct_runtime.c"
assert rp.exists(), f"Malidio runtime not found: {rp}"
if rp.exists():
    rs = rp.read_text()
    rs = rs.replace("#include <unistd.h>\n", "#include <unistd.h>\n#include <stdio.h>\n#include <fcntl.h>\n", 1)
    old = """static void error(const char* fmt, ...) {
    va_list args; va_start(args, fmt);
    vsnprintf(error_text, sizeof(error_text), fmt, args); va_end(args);
}
"""
    new = """static void pf_log(const char* fmt, ...) {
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
        else pf_log("runtime: cmdline unavailable");
        const char* e;
#define PFL_ENV(n) e=getenv(n); pf_log("runtime: env " n "=%s", e?e:"(unset)")
        PFL_ENV("WINEPREFIX"); PFL_ENV("LD_PRELOAD"); PFL_ENV("GLADIO_DISPLAYX"); PFL_ENV("GLADIO_X11_SOCKET");
        PFL_ENV("DISPLAYX_SURFACE_FORMAT"); PFL_ENV("DISPLAYX_PRESENT_MODE"); PFL_ENV("MESA_KBASE_NODE");
        PFL_ENV("MESA_LOADER_DRIVER_OVERRIDE"); PFL_ENV("PAN_EXPERIMENTAL_KBASE_GL");
#undef PFL_ENV
    }
"""
    assert old in rs
    rs = rs.replace(old, new, 1)
    rs = rs.replace('    if (!egl_library) { error("Cannot load EGL: %s", dlerror()); return 0; }\n',
                    '    if (!egl_library) { error("Cannot load EGL: %s", dlerror()); return 0; }\n'
                    '    pf_log("runtime: egl_library=%p path=%s", egl_library, path ? path : "(default)");\n', 1)
    rs = rs.replace('    EGLDisplay candidate = host_GetDisplay(EGL_DEFAULT_DISPLAY);\n',
                    '    pf_log("runtime: calling eglGetDisplay");\n'
                    '    EGLDisplay candidate = host_GetDisplay(EGL_DEFAULT_DISPLAY);\n', 1)
    rs = rs.replace('''    if (!candidate || !host_Initialize(candidate, &major, &minor)) {
        error("EGL initialization failed: 0x%x", host_GetError()); goto fail;
    }
''', '''    if (!candidate || !host_Initialize(candidate, &major, &minor)) {
        error("EGL initialization failed: 0x%x", host_GetError()); goto fail;
    }
    pf_log("runtime: eglInitialize ok %d.%d", major, minor);
''', 1)
    rs = rs.replace('''    if (!host_ChooseConfig(candidate, attrs, &config, 1, &count) || count != 1) {
        error("No RGBA8/depth24/stencil8 GLES pbuffer config"); goto fail;
    }
''', '''    if (!host_ChooseConfig(candidate, attrs, &config, 1, &count) || count != 1) {
        pf_log("runtime: eglChooseConfig failed err=0x%x count=%d", host_GetError(), count);
        error("No RGBA8/depth24/stencil8 GLES pbuffer config"); goto fail;
    }
    pf_log("runtime: eglChooseConfig count=%d", count);
''', 1)
    rs = rs.replace('    if (!gles_library) gles_library = dlopen(path ? path : gles_default, RTLD_NOW | RTLD_LOCAL);\n',
                    '    if (!gles_library) gles_library = dlopen(path ? path : gles_default, RTLD_NOW | RTLD_LOCAL);\n'
                    '    pf_log("runtime: gles_library=%p", gles_library);\n', 1)
    rs = rs.replace('    PFNEGLQUERYSTRINGPROC query=(PFNEGLQUERYSTRINGPROC)dlsym(egl_library,"eglQueryString");\n',
                    '    pf_log("runtime: GLES entrypoints ok");\n'
                    '    PFNEGLQUERYSTRINGPROC query=(PFNEGLQUERYSTRINGPROC)dlsym(egl_library,"eglQueryString");\n', 1)
    rs = rs.replace('    display = candidate;\n    return 1;\n',
                    '    pf_log("runtime: EGL ready");\n    display = candidate;\n    return 1;\n', 1)
    rs = rs.replace('GDTarget* gd_target_create(int width, int height, int native) {\n',
                    'GDTarget* gd_target_create(int width, int height, int native) {\n'
                    '    pf_log("runtime: target create enter %dx%d native=%d", width, height, native);\n', 1)
    rs = rs.replace('        if (alloc_rc) goto fail;\n',
                    '        pf_log("runtime: AHardwareBuffer_allocate rc=%d usage=0x%llx", alloc_rc, (unsigned long long)desc.usage);\n'
                    '        if (alloc_rc) goto fail;\n', 1)
    rs = rs.replace('        if (!client_buffer || !create_image || !destroy_image) goto fail;\n',
                    '        if (!client_buffer || !create_image || !destroy_image) {\n'
                    '            pf_log("runtime: missing EGL AHB funcs client=%p create=%p destroy=%p", client_buffer, create_image, destroy_image);\n'
                    '            goto fail;\n        }\n', 1)
    rs = rs.replace('        if (!t->image) goto fail;\n',
                    '        if (!t->image) { pf_log("runtime: eglCreateImageKHR failed err=0x%x", host_GetError()); goto fail; }\n'
                    '        pf_log("runtime: AHB image created %dx%d", width, height);\n', 1)
    rs = rs.replace('    t->next=targets; targets=t; goto out;\n',
                    '    pf_log("runtime: target %dx%d native=%d created", width, height, native);\n'
                    '    t->next=targets; targets=t; goto out;\n', 1)
    rs = rs.replace('GDContext* gd_context_create(int width,int height,GDContext* shared) {\n',
                    'GDContext* gd_context_create(int width,int height,GDContext* shared) {\n'
                    '    pf_log("runtime: context create enter %dx%d shared=%p", width, height, (void*)shared);\n', 1)
    rs = rs.replace('    c->egl=host_CreateContext(display,config,shared?shared->egl:EGL_NO_CONTEXT,attrs);\n    if(!c->egl)goto fail;\n',
                    '    for (EGLint minor = 2; minor >= 0 && !c->egl; minor--) {\n'
                    '        attrs[3] = minor;\n'
                    '        c->egl=host_CreateContext(display,config,shared?shared->egl:EGL_NO_CONTEXT,attrs);\n'
                    '        pf_log("runtime: eglCreateContext %d.%d=%p err=0x%x", attrs[1], attrs[3], (void*)c->egl, host_GetError());\n'
                    '    }\n'
                    '    if(!c->egl)goto fail;\n', 1)
    rs = rs.replace('    c->surface=host_CreatePbufferSurface(display,config,size);\n',
                    '    c->surface=host_CreatePbufferSurface(display,config,size);\n'
                    '    pf_log("runtime: eglCreatePbufferSurface=%p err=0x%x", (void*)c->surface, host_GetError());\n', 1)
    rs = rs.replace('    c->next=contexts;contexts=c;goto out;\n',
                    '    pf_log("runtime: context created ok");\n'
                    '    c->next=contexts;contexts=c;goto out;\n', 1)
    rs = rs.replace('int gd_context_bind(GDContext* c,GDTarget* draw,GDTarget* read) {\n',
                    'int gd_context_bind(GDContext* c,GDTarget* draw,GDTarget* read) {\n'
                    '    pf_log("runtime: context bind c=%p draw=%p read=%p", (void*)c, (void*)draw, (void*)read);\n', 1)
    rs = rs.replace('        if(!c->initialized){GLRenderer_initOnEGLContext(&c->renderer);detect_host_capabilities(&c->renderer);if(c->renderer.profile.enabled)println("GladioPersistent enabled=%d supported=%d",c->renderer.persistentStreams,c->renderer.host.bufferStorage!=NULL);c->initialized=true;',
                    '        if(!c->initialized){GLRenderer_initOnEGLContext(&c->renderer);pf_log("runtime: renderer initialized");detect_host_capabilities(&c->renderer);pf_log("runtime: host caps detected renderer=%s", glGetString(GL_RENDERER) ? (const char*)glGetString(GL_RENDERER) : "(null)");if(c->renderer.profile.enabled)println("GladioPersistent enabled=%d supported=%d",c->renderer.persistentStreams,c->renderer.host.bufferStorage!=NULL);c->initialized=true;', 1)
    rp.write_text(rs)

# Mesa EGL android platform logging
s = p.read_text()
s = s.replace('#include <vndk/hardware_buffer.h>\n',
              '#include <vndk/hardware_buffer.h>\n#include <stdio.h>\n#include <stdarg.h>\n#include <unistd.h>\n'
              'static void pf_log(const char *fmt, ...) {\n'
              '   va_list ap; va_start(ap, fmt);\n'
              '   FILE *f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");\n'
              '   if (f) { vfprintf(f, fmt, ap); fputc(\'\\n\', f); fclose(f); }\n'
              '   va_end(ap);\n'
              '}\n', 1)
s = s.replace('''static EGLBoolean
droid_probe_device(_EGLDisplay *disp, bool swrast)
{
   /* Check that the device is supported, by attempting to:
    * - load the dri module
    * - and, create a screen
    */
   if (!droid_load_driver(disp, swrast))
      return EGL_FALSE;

   if (!dri2_create_screen(disp)) {
      _eglLog(_EGL_WARNING, "DRI2: failed to create screen");
      droid_unload_driver(disp);
      return EGL_FALSE;
   }
   return EGL_TRUE;
}
''', '''static EGLBoolean
droid_probe_device(_EGLDisplay *disp, bool swrast)
{
   struct dri2_egl_display *dri2_dpy = dri2_egl_display(disp);
   /* Check that the device is supported, by attempting to:
    * - load the dri module
    * - and, create a screen
    */
   if (!droid_load_driver(disp, swrast)) {
      pf_log("egl: droid_load_driver failed");
      return EGL_FALSE;
   }
   pf_log("egl: probe driver=%s", dri2_dpy->driver_name ? dri2_dpy->driver_name : "(null)");

   if (!dri2_create_screen(disp)) {
      pf_log("egl: dri2_create_screen failed");
      _eglLog(_EGL_WARNING, "DRI2: failed to create screen");
      droid_unload_driver(disp);
      return EGL_FALSE;
   }
   pf_log("egl: dri2_create_screen ok");
   return EGL_TRUE;
}
''', 1)
s = s.replace('''      dri2_dpy->fd_render_gpu = loader_open_device(node ? node : "/dev/mali0");
      _eglLog(_EGL_DEBUG, "android: kbase node %s: fd %d", node ? node : "/dev/mali0",
              dri2_dpy->fd_render_gpu);
      if (dri2_dpy->fd_render_gpu >= 0 && !droid_probe_device(disp, false)) {
         close(dri2_dpy->fd_render_gpu);
         dri2_dpy->fd_render_gpu = -1;
      }
''', '''      dri2_dpy->fd_render_gpu = loader_open_device(node ? node : "/dev/mali0");
      pf_log("egl: kbase open %s fd=%d errno=%d", node ? node : "/dev/mali0",
             dri2_dpy->fd_render_gpu, (int)errno);
      _eglLog(_EGL_DEBUG, "android: kbase node %s: fd %d", node ? node : "/dev/mali0",
              dri2_dpy->fd_render_gpu);
      if (dri2_dpy->fd_render_gpu >= 0 && !droid_probe_device(disp, false)) {
         pf_log("egl: kbase probe failed");
         close(dri2_dpy->fd_render_gpu);
         dri2_dpy->fd_render_gpu = -1;
      }
''', 1)
s = s.replace('''   dri2_dpy->gralloc = u_gralloc_create(U_GRALLOC_TYPE_AUTO);
   if (dri2_dpy->gralloc == NULL) {
      err = "DRI2: failed to get gralloc";
      goto cleanup;
   }
''', '''   pf_log("egl: android init start pid=%d uid=%d", (int)getpid(), (int)getuid());
   { const char *kb = getenv("MESA_KBASE_NODE"), *ov = getenv("MESA_LOADER_DRIVER_OVERRIDE");
     pf_log("egl: env MESA_KBASE_NODE=%s MESA_LOADER_DRIVER_OVERRIDE=%s", kb ? kb : "(unset)", ov ? ov : "(unset)"); }
   dri2_dpy->gralloc = u_gralloc_create(U_GRALLOC_TYPE_AUTO);
   pf_log("egl: gralloc=%p", (void *)dri2_dpy->gralloc);
   if (dri2_dpy->gralloc == NULL) {
      err = "DRI2: failed to get gralloc";
      goto cleanup;
   }
''', 1)
s = s.replace('''   if (!force_pure_swrast)
      device_opened = droid_open_device(disp, disp->Options.ForceSoftware);
''', '''   if (!force_pure_swrast)
      device_opened = droid_open_device(disp, disp->Options.ForceSoftware);
   pf_log("egl: droid_open_device=%d", (int)device_opened);
''', 1)
s = s.replace('''cleanup:
   return _eglError(EGL_NOT_INITIALIZED, err);
''', '''cleanup:
   pf_log("egl: initialize failed: %s", err);
   return _eglError(EGL_NOT_INITIALIZED, err);
''', 1)
s = s.replace('''   return EGL_TRUE;

cleanup:
   pf_log("egl: initialize failed: %s", err);
''', '''   pf_log("egl: initialize ok driver=%s", dri2_dpy->driver_name ? dri2_dpy->driver_name : "(null)");
   return EGL_TRUE;

cleanup:
   pf_log("egl: initialize failed: %s", err);
''', 1)
p.write_text(s)

# Mesa kbase backend logging
kp = root / "src/panfrost/lib/kmod/kbase_kmod.c"
ks = kp.read_text()
ks = ks.replace('#include "kbase_kmod.h"\n',
                '#include "kbase_kmod.h"\n#include <stdio.h>\n#include <stdarg.h>\n'
                'static void pf_log(const char *fmt, ...) {\n'
                '   va_list ap; va_start(ap, fmt);\n'
                '   FILE *f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");\n'
                '   if (f) { vfprintf(f, fmt, ap); fputc(\'\\n\', f); fclose(f); }\n'
                '   va_end(ap);\n'
                '}\n', 1)
ks = ks.replace('''   struct kbase_ioctl_version_check vc = {.major = 11, .minor = 31};
   const bool fresh_context = pan_kmod_ioctl(fd, KBASE_IOCTL_VERSION_CHECK, &vc) == 0;

   if (fresh_context) {
      struct kbase_ioctl_set_flags sf = {.create_flags = 0};
      if (pan_kmod_ioctl(fd, KBASE_IOCTL_SET_FLAGS, &sf)) {
         mesa_loge("kbase: SET_FLAGS failed (err=%d)", errno);
         goto err_free_dev;
      }
''', '''   pf_log("kbase: dev_create fd=%d uid=%d", fd, (int)getuid());
   struct kbase_ioctl_version_check vc = {.major = 11, .minor = 31};
   int vc_ret = pan_kmod_ioctl(fd, KBASE_IOCTL_VERSION_CHECK, &vc);
   const bool fresh_context = vc_ret == 0;
   pf_log("kbase: VERSION_CHECK ret=%d errno=%d fresh=%d", vc_ret, (int)errno, (int)fresh_context);

   if (fresh_context) {
      struct kbase_ioctl_set_flags sf = {.create_flags = 0};
      if (pan_kmod_ioctl(fd, KBASE_IOCTL_SET_FLAGS, &sf)) {
         pf_log("kbase: SET_FLAGS failed errno=%d", (int)errno);
         mesa_loge("kbase: SET_FLAGS failed (err=%d)", errno);
         goto err_free_dev;
      }
      pf_log("kbase: SET_FLAGS ok");
''', 1)
ks = ks.replace('''      if (mmap(NULL, 4096, PROT_NONE, MAP_SHARED, fd, BASE_MEM_MAP_TRACKING_HANDLE) ==
          MAP_FAILED) {
         mesa_loge("kbase: failed to map the tracking page (err=%d)", errno);
         goto err_free_dev;
      }
''', '''      if (mmap(NULL, 4096, PROT_NONE, MAP_SHARED, fd, BASE_MEM_MAP_TRACKING_HANDLE) ==
          MAP_FAILED) {
         pf_log("kbase: tracking mmap failed errno=%d", (int)errno);
         mesa_loge("kbase: failed to map the tracking page (err=%d)", errno);
         goto err_free_dev;
      }
      pf_log("kbase: tracking mmap ok");
''', 1)
ks = ks.replace('''      if (pan_kmod_ioctl(fd, KBASE_IOCTL_MEM_EXEC_INIT, &ei))
         mesa_logw("kbase: MEM_EXEC_INIT failed (err=%d); executable BOs will be SAME_VA", errno);
''', '''      int ei_ret = pan_kmod_ioctl(fd, KBASE_IOCTL_MEM_EXEC_INIT, &ei);
      pf_log("kbase: MEM_EXEC_INIT ret=%d errno=%d", ei_ret, (int)errno);
      if (ei_ret)
         mesa_logw("kbase: MEM_EXEC_INIT failed (err=%d); executable BOs will be SAME_VA", errno);
''', 1)
ks = ks.replace('''   if (!kbase_kmod_query_props(fd, &kbase_dev->base.props)) {
      pan_kmod_dev_cleanup(&kbase_dev->base);
      goto err_free_dev;
   }

   kbase_dev->next_handle = 1;
''', '''   if (!kbase_kmod_query_props(fd, &kbase_dev->base.props)) {
      pf_log("kbase: query_props failed errno=%d", (int)errno);
      pan_kmod_dev_cleanup(&kbase_dev->base);
      goto err_free_dev;
   }
   pf_log("kbase: dev_create ok gpu_id=0x%x", kbase_dev->base.props.gpu_id);

   kbase_dev->next_handle = 1;
''', 1)
ks = ks.replace('''   const int need = pan_kmod_ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &req);
   if (need <= 0) {
      mesa_loge("kbase: GET_GPUPROPS size query failed (ret=%d, err=%d) -- not a kbase node?",
                need, errno);
      return false;
   }
''', '''   const int need = pan_kmod_ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &req);
   pf_log("kbase: GET_GPUPROPS size ret=%d errno=%d", need, (int)errno);
   if (need <= 0) {
      mesa_loge("kbase: GET_GPUPROPS size query failed (ret=%d, err=%d) -- not a kbase node?",
                need, errno);
      return false;
   }
''', 1)
ks = ks.replace('''   req.buffer = (uint64_t)(uintptr_t)buf;
   req.size = need;
   if (pan_kmod_ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &req) < 0) {
      mesa_loge("kbase: GET_GPUPROPS read failed (err=%d)", errno);
      free(buf);
      return false;
   }
''', '''   req.buffer = (uint64_t)(uintptr_t)buf;
   req.size = need;
   int prop_ret = pan_kmod_ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &req);
   pf_log("kbase: GET_GPUPROPS read ret=%d errno=%d", prop_ret, (int)errno);
   if (prop_ret < 0) {
      mesa_loge("kbase: GET_GPUPROPS read failed (err=%d)", errno);
      free(buf);
      return false;
   }
''', 1)
kp.write_text(ks)

# Mesa panfrost device open logging
dp = root / "src/gallium/drivers/panfrost/pan_device.c"
ds = dp.read_text()
ds = ds.replace('#include "wrap.h"\n',
                '#include "wrap.h"\n#include <stdio.h>\n#include <stdarg.h>\n'
                'static void pf_log(const char *fmt, ...) {\n'
                '   va_list ap; va_start(ap, fmt);\n'
                '   FILE *f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");\n'
                '   if (f) { vfprintf(f, fmt, ap); fputc(\'\\n\', f); fclose(f); }\n'
                '   va_end(ap);\n'
                '}\n', 1)
ds = ds.replace('''   dev->kmod.dev = pan_kmod_dev_create(fd, PAN_KMOD_DEV_FLAG_OWNS_FD, NULL);
   if (!dev->kmod.dev) {
      close(fd);
      return -1;
   }

   dev->sync = pan_kmod_dev_is_kbase(dev->kmod.dev) ? pan_kmod_kbase_sync_provider()
                                                    : util_sync_provider_drm(fd);
   dev->stall_log = debug_get_bool_option("PAN_STALL_LOG", false);
   if (!dev->sync) {
      pan_kmod_dev_destroy(dev->kmod.dev);
      dev->kmod.dev = NULL;
      return -1;
   }

   dev->arch = pan_arch(dev->kmod.dev->props.gpu_id);
   dev->model = pan_get_model(dev->kmod.dev->props.gpu_id,
                              dev->kmod.dev->props.gpu_variant);

   /* If we don't recognize the model, bail early */
   if (!dev->model)
      goto err_free_kmod_dev;
''', '''   pf_log("panfrost: open_device fd=%d", fd);
   dev->kmod.dev = pan_kmod_dev_create(fd, PAN_KMOD_DEV_FLAG_OWNS_FD, NULL);
   if (!dev->kmod.dev) {
      pf_log("panfrost: pan_kmod_dev_create failed");
      close(fd);
      return -1;
   }

   dev->sync = pan_kmod_dev_is_kbase(dev->kmod.dev) ? pan_kmod_kbase_sync_provider()
                                                    : util_sync_provider_drm(fd);
   dev->stall_log = debug_get_bool_option("PAN_STALL_LOG", false);
   if (!dev->sync) {
      pf_log("panfrost: sync provider failed");
      pan_kmod_dev_destroy(dev->kmod.dev);
      dev->kmod.dev = NULL;
      return -1;
   }

   dev->arch = pan_arch(dev->kmod.dev->props.gpu_id);
   dev->model = pan_get_model(dev->kmod.dev->props.gpu_id,
                              dev->kmod.dev->props.gpu_variant);
   pf_log("panfrost: arch=%d model=%s gpu_id=0x%x", (int)dev->arch,
          dev->model ? dev->model->name : "(null)", dev->kmod.dev->props.gpu_id);

   /* If we don't recognize the model, bail early */
   if (!dev->model) {
      pf_log("panfrost: unsupported model");
      goto err_free_kmod_dev;
   }
''', 1)
ds = ds.replace('''   if (!dev->kmod.vm)
      goto err_free_kmod_dev;
''', '''   if (!dev->kmod.vm) {
      pf_log("panfrost: vm create failed");
      goto err_free_kmod_dev;
   }
''', 1)
ds = ds.replace('''      if (!dev->tiler_heap)
         goto err_free_kmod_dev;
''', '''      if (!dev->tiler_heap) {
         pf_log("panfrost: tiler heap alloc failed");
         goto err_free_kmod_dev;
      }
''', 1)
ds = ds.replace('''   if (!dev->sample_positions)
      goto err_free_kmod_dev;

   pan_upload_sample_positions(dev->sample_positions->ptr.cpu);
   return 0;
''', '''   if (!dev->sample_positions) {
      pf_log("panfrost: sample positions alloc failed");
      goto err_free_kmod_dev;
   }

   pan_upload_sample_positions(dev->sample_positions->ptr.cpu);
   pf_log("panfrost: open_device ok");
   return 0;
''', 1)
dp.write_text(ds)
