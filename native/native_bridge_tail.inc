/* ------------------------------------------------------------------ */
/* GLX API                                                            */
/* ------------------------------------------------------------------ */

GD_PUBLIC GLXFBConfig* glXChooseFBConfig(Display* dpy, int screen, const int* attrs, int* count) {
    if (count) *count = 0;
    if (screen) return NULL;
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    GLXFBConfig* list = NULL;
    if (d) {
        list = calloc(d->nconfig, sizeof(*list));
        if (list) {
            unsigned n = 0;
            for (unsigned i = 0; i < d->nconfig; i++)
                if (match_config(&d->configs[i], attrs)) list[n++] = &d->configs[i];
            if (count) *count = (int)n;
            if (!n) { free(list); list = NULL; }
        }
    }
    pthread_mutex_unlock(&glx_lock);
    return list;
}
GD_PUBLIC GLXFBConfig* glXGetFBConfigs(Display* dpy, int screen, int* count) {
    return glXChooseFBConfig(dpy, screen, NULL, count);
}
GD_PUBLIC int glXGetFBConfigAttrib(Display* dpy, GLXFBConfig config, int attr, int* value) {
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    int result = (d && valid_config(d, config)) ? config_value(config, attr, value) : GLX_BAD_VALUE;
    pthread_mutex_unlock(&glx_lock);
    return result;
}
GD_PUBLIC XVisualInfo* glXGetVisualFromFBConfig(Display* dpy, GLXFBConfig c) {
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    XVisualInfo* result = NULL;
    if (d && valid_config(d, c) && xvisual_info) {
        XVisualInfo templ = { .visualid = c->visual.id };
        int n = 0;
        result = xvisual_info(dpy, 1, &templ, &n);
    }
    pthread_mutex_unlock(&glx_lock);
    return result;
}
GD_PUBLIC XVisualInfo* glXChooseVisual(Display* dpy, int screen, int* attrs) {
    int converted[128], n = 0;
    bool double_buffer = false;
    if (attrs) {
        for (int i = 0; i < 120 && attrs[i] && n < 124;) {
            int a = attrs[i++];
            if (a == GLX_DOUBLEBUFFER) double_buffer = true;
            if (a == GLX_RGBA) continue;
            converted[n++] = a;
            converted[n++] = (a == GLX_DOUBLEBUFFER || a == GLX_STEREO || a == GLX_USE_GL) ? 1 : attrs[i++];
        }
    }
    if (!double_buffer) { converted[n++] = GLX_DOUBLEBUFFER; converted[n++] = 0; }
    converted[n] = 0;
    int count = 0;
    GLXFBConfig* cs = glXChooseFBConfig(dpy, screen, converted, &count);
    XVisualInfo* v = cs ? glXGetVisualFromFBConfig(dpy, cs[0]) : NULL;
    free(cs);
    return v;
}
GD_PUBLIC int glXGetConfig(Display* dpy, XVisualInfo* v, int a, int* out) {
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    int result = GLX_BAD_VISUAL;
    if (d && v) for (unsigned i = 0; i < d->nconfig; i++)
        if (d->configs[i].visual.id == v->visualid) { result = config_value(&d->configs[i], a, out); break; }
    pthread_mutex_unlock(&glx_lock);
    return result;
}

static GLXContext create_context(GDDisplay* d, GLXFBConfig config, GLXContext shared,
                                 int major, int minor, int profile, int flags) {
    if (!initialize_egl_locked()) return NULL;
    if (!egl_BindAPI(EGL_OPENGL_API)) return NULL;
    GLXContext c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    EGLint attrs[24];
    int n = 0;
    attrs[n++] = EGL_CONTEXT_MAJOR_VERSION; attrs[n++] = major;
    attrs[n++] = EGL_CONTEXT_MINOR_VERSION; attrs[n++] = minor;
    bool has_profile = major > 3 || (major == 3 && minor >= 2);
    if (has_profile) {
        attrs[n++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
        attrs[n++] = (profile == GLX_CONTEXT_CORE_PROFILE_BIT_ARB)
            ? EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT : EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT;
    }
    if (flags & 2) { attrs[n++] = EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE; attrs[n++] = EGL_TRUE; }
    attrs[n++] = EGL_NONE;
    c->egl = egl_CreateContext(egl_dpy, egl_config, shared ? shared->egl : EGL_NO_CONTEXT, attrs);
    if (!c->egl && has_profile) {
        /* Panfrost's desktop GL is still experimental; try the other profile. */
        n = 0;
        attrs[n++] = EGL_CONTEXT_MAJOR_VERSION; attrs[n++] = major;
        attrs[n++] = EGL_CONTEXT_MINOR_VERSION; attrs[n++] = minor;
        attrs[n++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
        attrs[n++] = (profile == GLX_CONTEXT_CORE_PROFILE_BIT_ARB)
            ? EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT : EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
        attrs[n++] = EGL_NONE;
        c->egl = egl_CreateContext(egl_dpy, egl_config, shared ? shared->egl : EGL_NO_CONTEXT, attrs);
    }
    if (!c->egl) {
        nlog("native: eglCreateContext failed %d.%d profile=%d err=0x%x", major, minor, profile, egl_GetError());
        free(c); return NULL;
    }
    EGLint size[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    c->surface = egl_CreatePbufferSurface(egl_dpy, egl_config, size);
    if (!c->surface) {
        nlog("native: eglCreatePbufferSurface failed err=0x%x", egl_GetError());
        egl_DestroyContext(egl_dpy, c->egl);
        free(c); return NULL;
    }
    c->display = d; c->config = config;
    c->major = major; c->minor = minor; c->profile = profile; c->flags = flags;
    c->token = ++next_token;
    c->next = contexts; contexts = c;
    nlog("native: created context %p token=%u %d.%d profile=%d shared=%d",
         (void*)c, c->token, major, minor, profile, shared != NULL);
    return c;
}

GD_PUBLIC GLXContext glXCreateContextAttribsARB(Display* dpy, GLXFBConfig config, GLXContext shared,
                                                Bool direct, const int* attrs) {
    (void)direct;
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    GLXContext c = NULL;
    int major = 3, minor = 3, profile = GLX_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB, flags = 0;
    if (!d || !valid_config(d, config) || (shared && (!valid_context(shared) || shared->deleted || shared->display != d)))
        goto out;
    const char* legacy = getenv("GLADIO_LEGACY_VERSION");
    if (legacy && strcmp(legacy, "1") == 0) { major = 2; minor = 1; }
    if (attrs) for (int i = 0; i < 128 && attrs[i]; i += 2) {
        if (attrs[i] == GLX_CONTEXT_MAJOR_VERSION_ARB || attrs[i] == GLX_CONTEXT_MINOR_VERSION_ARB) {
            major = 1; minor = 0; break;
        }
    }
    if (attrs) for (int i = 0; i < 128 && attrs[i]; i += 2) switch (attrs[i]) {
        case GLX_CONTEXT_MAJOR_VERSION_ARB: major = attrs[i + 1]; break;
        case GLX_CONTEXT_MINOR_VERSION_ARB: minor = attrs[i + 1]; break;
        case GLX_CONTEXT_PROFILE_MASK_ARB: profile = attrs[i + 1]; break;
        case GLX_CONTEXT_FLAGS_ARB: flags = attrs[i + 1]; break;
        default: goto out;
    }
    if (major < 1 || major > 3 || minor < 0 || (major == 1 && minor > 5) ||
        (major == 2 && minor > 1) || (major == 3 && minor > 3) ||
        (profile != 1 && profile != 2) || (flags & ~3)) goto out;
    c = create_context(d, config, shared, major, minor, profile, flags);
out:
    pthread_mutex_unlock(&glx_lock);
    return c;
}

GD_PUBLIC GLXContext glXCreateNewContext(Display* dpy, GLXFBConfig config, int type,
                                         GLXContext shared, Bool direct) {
    if (type != GLX_RGBA_TYPE) return NULL;
    return glXCreateContextAttribsARB(dpy, config, shared, direct, NULL);
}

GD_PUBLIC GLXContext glXCreateContext(Display* dpy, XVisualInfo* visual, GLXContext shared, Bool direct) {
    int count = 0;
    GLXFBConfig* configs = glXGetFBConfigs(dpy, visual ? visual->screen : 0, &count);
    GLXFBConfig chosen = NULL;
    for (int i = 0; i < count; i++)
        if (!visual || configs[i]->visual.id == visual->visualid) { chosen = configs[i]; break; }
    GLXContext c = chosen ? glXCreateNewContext(dpy, chosen, GLX_RGBA_TYPE, shared, direct) : NULL;
    free(configs);
    return c;
}

static void destroy_context_locked(GLXContext c) {
    if (!c) return;
    if (c->surface) egl_DestroySurface(egl_dpy, c->surface);
    if (c->egl) egl_DestroyContext(egl_dpy, c->egl);
    free_context_views(c);
    free(c);
}

static void reap_contexts_locked(void) {
    GLXContext cur = current_locked();
    GLXContext* slot = &contexts;
    while (*slot) {
        GLXContext c = *slot;
        if (c->deleted && c != cur) { *slot = c->next; destroy_context_locked(c); }
        else slot = &c->next;
    }
}

static Bool make_current_locked(Display* dpy, GLXDrawable draw, GLXDrawable read, GLXContext c) {
    GLXContext old = current_locked();
    if (!c) {
        if (draw || read) return 0;
        if (old) {
            egl_MakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            set_current_locked(NULL);
            reap_contexts_locked();
        }
        return 1;
    }
    if (!valid_context(c) || c->deleted || c->display->dpy != dpy || !draw || !read) return 0;
    NativeDrawable* d = make_window(c->display, draw);
    NativeDrawable* r = (draw == read) ? d : make_window(c->display, read);
    if (!d || !r) return 0;
    if (!egl_BindAPI(EGL_OPENGL_API) ||
        !egl_MakeCurrent(egl_dpy, c->surface, c->surface, c->egl)) {
        nlog("native: eglMakeCurrent failed err=0x%x", egl_GetError());
        return 0;
    }
    set_current_locked(c);
    c->draw = d; c->read = r; c->draw_id = draw; c->read_id = read;
    View* dv = get_view(c, d->render);
    View* rv = (r == d) ? dv : get_view(c, r->render);
    if (!dv || !rv) {
        nlog("native: default view creation failed");
        return 0;
    }
    c->default_draw_fbo = dv->fbo;
    c->default_read_fbo = rv->fbo;
    bind_host_fbos(c);
    if (!c->ever_bound) {
        ngl.Viewport(0, 0, (GLsizei)d->width, (GLsizei)d->height);
        ngl.Scissor(0, 0, (GLsizei)d->width, (GLsizei)d->height);
        c->ever_bound = true;
        if (d->wire) {
            const char* host = (const char*)ngl.GetString(GL_RENDERER);
            gd_wire_publish_driver(d->wire, d->window, host ? host : "Panfrost");
        }
    }
    if (old && old != c) reap_contexts_locked();
    if (old == c) reap_contexts_locked();
    return 1;
}

GD_PUBLIC Bool glXMakeContextCurrent(Display* dpy, GLXDrawable draw, GLXDrawable read, GLXContext c) {
    pthread_mutex_lock(&glx_lock);
    Bool ok = make_current_locked(dpy, draw, read, c);
    reap_contexts_locked();
    pthread_mutex_unlock(&glx_lock);
    return ok;
}
GD_PUBLIC Bool glXMakeCurrent(Display* dpy, GLXDrawable draw, GLXContext c) {
    return glXMakeContextCurrent(dpy, draw, draw, c);
}

GD_PUBLIC GLXPbuffer glXCreatePbuffer(Display* dpy, GLXFBConfig config, const int* attrs) {
    unsigned width = 1, height = 1;
    if (attrs) for (int i = 0; i < 128 && attrs[i]; i += 2) switch (attrs[i]) {
        case GLX_PBUFFER_WIDTH: width = (unsigned)attrs[i + 1]; break;
        case GLX_PBUFFER_HEIGHT: height = (unsigned)attrs[i + 1]; break;
        case GLX_PRESERVED_CONTENTS: case GLX_LARGEST_PBUFFER: break;
        default: return 0;
    }
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    NativeDrawable* p = NULL;
    if (d && valid_config(d, config)) {
        p = calloc(1, sizeof(*p));
        if (p) {
            p->id = gd_wire_id(d->wire);
            p->width = width; p->height = height; p->depth = 0;
            p->pbuffer = true; p->display = d;
            p->render = gd_target_create_internal((int)width, (int)height, 0);
            if (!p->render) { free(p); p = NULL; }
            else { p->next = d->drawables; d->drawables = p; }
        }
    }
    GLXPbuffer id = p ? (GLXPbuffer)p->id : 0;
    pthread_mutex_unlock(&glx_lock);
    return id;
}
GD_PUBLIC GLXWindow glXCreateWindow(Display* dpy, GLXFBConfig config, Window id, const int* attrs) {
    if (attrs && attrs[0]) return 0;
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = get_display(dpy);
    int ok = d && valid_config(d, config) && make_window(d, id) != NULL;
    pthread_mutex_unlock(&glx_lock);
    return ok ? id : 0;
}

static void destroy_drawable_locked(Display* dpy, GLXDrawable id) {
    GDDisplay* d = find_display(dpy);
    if (!d) return;
    for (NativeDrawable* p = d->drawables; p; p = p->next)
        if (p->id == id && !p->deleted) {
            p->deleted = true;
            dx_teardown(p);
            dx_disable(p);
            free_all_frames(p);
            if (p->render) { gd_target_destroy_public(p->render); p->render = NULL; }
            if (p->wire) { gd_wire_close(p->wire); p->wire = NULL; }
            return;
        }
}
GD_PUBLIC void glXDestroyPbuffer(Display* dpy, GLXPbuffer id) {
    pthread_mutex_lock(&glx_lock); destroy_drawable_locked(dpy, id); pthread_mutex_unlock(&glx_lock);
}
GD_PUBLIC void glXDestroyWindow(Display* dpy, GLXWindow id) {
    pthread_mutex_lock(&glx_lock); destroy_drawable_locked(dpy, id); pthread_mutex_unlock(&glx_lock);
}
GD_PUBLIC void glXDestroyContext(Display* dpy, GLXContext c) {
    pthread_mutex_lock(&glx_lock);
    if (valid_context(c) && c->display->dpy == dpy) {
        c->deleted = true;
        if (current_locked() != c) reap_contexts_locked();
    }
    pthread_mutex_unlock(&glx_lock);
}

GD_PUBLIC void glXSwapBuffers(Display* dpy, GLXDrawable drawable) {
    swap_buffers(dpy, drawable);
}

GD_PUBLIC GLXContext glXGetCurrentContext(void) { return current_ctx(); }
GD_PUBLIC Display* glXGetCurrentDisplay(void) {
    GLXContext c = current_ctx();
    return c ? c->display->dpy : NULL;
}
GD_PUBLIC GLXDrawable glXGetCurrentDrawable(void) {
    GLXContext c = current_ctx();
    return c ? c->draw_id : 0;
}
GD_PUBLIC GLXDrawable glXGetCurrentReadDrawable(void) {
    GLXContext c = current_ctx();
    return c ? c->read_id : 0;
}
GD_PUBLIC Bool glXIsDirect(Display* dpy, GLXContext c) {
    pthread_mutex_lock(&glx_lock);
    int ok = valid_context(c) && c->display->dpy == dpy;
    pthread_mutex_unlock(&glx_lock);
    return ok;
}
GD_PUBLIC int glXQueryContext(Display* dpy, GLXContext c, int attr, int* value) {
    pthread_mutex_lock(&glx_lock);
    int result = GLX_BAD_CONTEXT;
    if (valid_context(c) && c->display->dpy == dpy) {
        result = 0;
        switch (attr) {
        case GLX_FBCONFIG_ID: *value = c->config->id; break;
        case GLX_RENDER_TYPE: *value = GLX_RGBA_TYPE; break;
        case GLX_SCREEN: *value = 0; break;
        default: result = GLX_BAD_ATTRIBUTE;
        }
    }
    pthread_mutex_unlock(&glx_lock);
    return result;
}
GD_PUBLIC void glXQueryDrawable(Display* dpy, GLXDrawable id, int attr, unsigned* value) {
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = find_display(dpy);
    NativeDrawable* p = d ? find_drawable(d, id) : NULL;
    if (value) {
        *value = 0;
        if (p) switch (attr) {
        case GLX_WIDTH: *value = p->width; break;
        case GLX_HEIGHT: *value = p->height; break;
        case GLX_EVENT_MASK: *value = (unsigned)p->events; break;
        case 0x20f1: *value = (unsigned)p->interval; break;
        case 0x20f2: *value = 1; break;
        default: break;
        }
    }
    pthread_mutex_unlock(&glx_lock);
}
GD_PUBLIC Bool glXQueryVersion(Display* dpy, int* major, int* minor) {
    (void)dpy; if (major) *major = 1; if (minor) *minor = 4; return 1;
}
GD_PUBLIC Bool glXQueryExtension(Display* dpy, int* error, int* event) {
    pthread_mutex_lock(&glx_lock);
    int ok = get_display(dpy) != NULL;
    pthread_mutex_unlock(&glx_lock);
    if (error) *error = 0;
    if (event) *event = 0;
    return ok;
}
GD_PUBLIC const char* glXQueryExtensionsString(Display* dpy, int screen) {
    (void)dpy;
    return screen ? "" :
        "GLX_ARB_get_proc_address GLX_ARB_create_context GLX_ARB_create_context_profile "
        "GLX_EXT_visual_info GLX_EXT_visual_rating GLX_EXT_swap_control GLX_MESA_swap_control GLX_SGI_swap_control";
}
GD_PUBLIC const char* glXGetClientString(Display* dpy, int name) {
    return name == GLX_VENDOR ? "Panfrost" : name == GLX_VERSION ? "1.4" :
        name == GLX_EXTENSIONS ? glXQueryExtensionsString(dpy, 0) : NULL;
}
GD_PUBLIC const char* glXQueryServerString(Display* dpy, int screen, int name) {
    return screen ? NULL : glXGetClientString(dpy, name);
}
GD_PUBLIC void glXSwapIntervalEXT(Display* dpy, GLXDrawable id, int interval) {
    if (interval < 0 || interval > 1) return;
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = find_display(dpy);
    NativeDrawable* p = d ? find_drawable(d, id) : NULL;
    if (p) p->interval = interval;
    pthread_mutex_unlock(&glx_lock);
}
GD_PUBLIC int glXSwapIntervalMESA(unsigned interval) {
    if (interval > 1) return GLX_BAD_VALUE;
    GLXContext c = glXGetCurrentContext();
    if (!c) return GLX_BAD_CONTEXT;
    glXSwapIntervalEXT(c->display->dpy, c->draw_id, (int)interval);
    return 0;
}
GD_PUBLIC int glXGetSwapIntervalMESA(void) {
    pthread_mutex_lock(&glx_lock);
    GLXContext c = current_locked();
    NativeDrawable* p = c ? find_drawable(c->display, c->draw_id) : NULL;
    int i = p ? p->interval : 0;
    pthread_mutex_unlock(&glx_lock);
    return i;
}
GD_PUBLIC int glXSwapIntervalSGI(int interval) {
    return interval < 1 ? GLX_BAD_VALUE : glXSwapIntervalMESA((unsigned)interval);
}
GD_PUBLIC void glXSelectEvent(Display* dpy, GLXDrawable id, unsigned long mask) {
    pthread_mutex_lock(&glx_lock);
    GDDisplay* d = find_display(dpy);
    NativeDrawable* p = d ? find_drawable(d, id) : NULL;
    if (p) p->events = (unsigned long)mask;
    pthread_mutex_unlock(&glx_lock);
}
GD_PUBLIC void glXGetSelectedEvent(Display* dpy, GLXDrawable id, unsigned long* mask) {
    unsigned value = 0;
    glXQueryDrawable(dpy, id, GLX_EVENT_MASK, &value);
    if (mask) *mask = value;
}
GD_PUBLIC void glXWaitGL(void) { if (ngl.Finish) ngl.Finish(); }
GD_PUBLIC void glXWaitX(void) {
    Display* dpy = glXGetCurrentDisplay();
    if (dpy && xsync) xsync(dpy, 0);
    pthread_mutex_lock(&glx_lock);
    GLXContext c = current_locked();
    NativeDrawable* p = c ? find_drawable(c->display, c->draw_id) : NULL;
    if (p && !p->pbuffer) p->recheckGeometry = true;
    pthread_mutex_unlock(&glx_lock);
}
GD_PUBLIC GLXPixmap glXCreatePixmap(Display* dpy, GLXFBConfig c, Pixmap p, const int* attrs) {
    (void)dpy; (void)c; (void)p; (void)attrs; return 0;
}
GD_PUBLIC GLXPixmap glXCreateGLXPixmap(Display* dpy, XVisualInfo* v, Pixmap p) {
    (void)dpy; (void)v; (void)p; return 0;
}
GD_PUBLIC void glXDestroyPixmap(Display* dpy, GLXPixmap p) { (void)dpy; (void)p; }
GD_PUBLIC void glXDestroyGLXPixmap(Display* dpy, GLXPixmap p) { (void)dpy; (void)p; }
GD_PUBLIC void glXCopyContext(Display* dpy, GLXContext src, GLXContext dst, unsigned long mask) {
    (void)dpy; (void)src; (void)dst; (void)mask;
    nlog("native: glXCopyContext is unsupported");
}
GD_PUBLIC void glXUseXFont(Font font, int first, int count, int list) {
    (void)font; (void)first; (void)count; (void)list;
    nlog("native: glXUseXFont is unsupported");
}

/* Find our own exported GLX entry points for glXGetProcAddress. */
static void* get_self(void) {
    static void* handle;
    static pthread_mutex_t self_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&self_lock);
    if (!handle) {
        Dl_info info;
        if (dladdr((void*)&glXGetProcAddress, &info) && info.dli_fname)
            handle = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    }
    pthread_mutex_unlock(&self_lock);
    return handle;
}

GD_PUBLIC __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName) {
    if (!procName) return NULL;
    const char* name = (const char*)procName;
    if (strcmp(name, "glBindFramebuffer") == 0) return (__GLXextFuncPtr)glBindFramebuffer;
    if (strcmp(name, "glGetIntegerv") == 0) return (__GLXextFuncPtr)glGetIntegerv;
    if (strcmp(name, "glDrawBuffer") == 0) return (__GLXextFuncPtr)glDrawBuffer;
    if (strcmp(name, "glDrawBuffers") == 0) return (__GLXextFuncPtr)glDrawBuffers;
    if (strcmp(name, "glReadBuffer") == 0) return (__GLXextFuncPtr)glReadBuffer;
    if (strcmp(name, "glGetString") == 0) return (__GLXextFuncPtr)glGetString;
    if (strncmp(name, "glX", 3) == 0) {
        void* self = get_self();
        __GLXextFuncPtr p = self ? (__GLXextFuncPtr)dlsym(self, name) : NULL;
        if (!p) p = (__GLXextFuncPtr)dlsym(RTLD_DEFAULT, name);
        return p;
    }
    if (strncmp(name, "gl", 2) == 0) {
        pthread_mutex_lock(&glx_lock);
        bool ok = initialize_egl_locked();
        pthread_mutex_unlock(&glx_lock);
        if (!ok || !egl_GetProcAddress) return NULL;
        return (__GLXextFuncPtr)egl_GetProcAddress(name);
    }
    return NULL;
}
GD_PUBLIC __GLXextFuncPtr glXGetProcAddressARB(const GLubyte* procName) {
    return glXGetProcAddress(procName);
}

GD_PUBLIC int gd_glx_shutdown(void) {
    pthread_mutex_lock(&glx_lock);
    if (current_locked()) { pthread_mutex_unlock(&glx_lock); return 0; }
    while (contexts) {
        GLXContext c = contexts; contexts = c->next;
        destroy_context_locked(c);
    }
    while (displays) {
        GDDisplay* d = displays; displays = d->next;
        NativeDrawable* p = d->drawables;
        while (p) {
            NativeDrawable* next = p->next;
            dx_teardown(p); dx_disable(p); free_all_frames(p);
            if (p->render) gd_target_destroy_public(p->render);
            if (p->wire) gd_wire_close(p->wire);
            free(p);
            p = next;
        }
        gd_wire_close(d->wire);
        free(d->name);
        free(d);
    }
    int ok = 1;
    if (egl_ready) {
        ok = egl_Terminate(egl_dpy) ? 1 : 0;
        egl_ready = false;
    }
    pthread_mutex_unlock(&glx_lock);
    return ok;
}
