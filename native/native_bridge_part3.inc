/* ------------------------------------------------------------------ */
/* Drawables and presentation                                         */
/* ------------------------------------------------------------------ */

static Frame* frame_create(NativeDrawable* p, unsigned slot) {
    Frame* f = p->frames[slot];
    if (!f) {
        f = calloc(1, sizeof(*f));
        if (!f) return NULL;
        f->target = gd_target_create_internal((int)p->width, (int)p->height, (int)p->depth);
        if (!f->target) { free(f); return NULL; }
        p->frames[slot] = f;
    }
    if (!p->dx && p->wire && !f->pixmap) {
        uint32_t pixmap = gd_wire_id(p->wire);
        if (!pixmap || !gd_wire_import(p->wire, p->window, pixmap, p->width, p->height, p->depth, f->target)) {
            p->frames[slot] = NULL;
            gd_target_destroy_public(f->target); free(f); return NULL;
        }
        f->pixmap = pixmap;
    }
    return f;
}

static void frame_free(NativeDrawable* p, Frame* f) {
    if (!f) return;
    if (f->pixmap && p->wire) gd_wire_free_pixmap(p->wire, f->pixmap);
    if (f->target) gd_target_destroy_public(f->target);
    free(f);
}

static void free_all_frames(NativeDrawable* p) {
    for (unsigned i = 0; i < 6; i++) { frame_free(p, p->frames[i]); p->frames[i] = NULL; }
    p->nextSlot = 0;
    p->activeSlot = -1;
    if (p->direct) p->render = NULL;
}

/* Release every target a drawable owns, including the offscreen fallback. */
static void destroy_drawable_targets(NativeDrawable* p) {
    free_all_frames(p);
    if (p->spare) { gd_target_destroy_public(p->spare); p->spare = NULL; }
    if (!p->direct && p->render) gd_target_destroy_public(p->render);
    p->render = NULL;
    p->activeSlot = -1;
}

static uint32_t dx_present_mode(const NativeDrawable* p) {
    const char* mode = getenv("DISPLAYX_PRESENT_MODE");
    if (mode) {
        if (strcmp(mode, "fifo") == 0) return 2;
        if (strcmp(mode, "mailbox") == 0 || strcmp(mode, "immediate") == 0) return 1;
    }
    return p->interval > 0 ? 2 : 1;
}

static void dx_disable(NativeDrawable* p) {
    for (unsigned i = 0; i < 6; i++) if (p->frames[i]) p->frames[i]->busy = false;
    if (!p->dx) return;
    gd_displayx_close(p->dx);
    p->dx = NULL;
    p->dxCreated = false;
    p->dxNeedsReset = false;
    p->dxErrorLogged = false;
}

static void dx_teardown(NativeDrawable* p) {
    if (p->dx && p->dxCreated) {
        gd_displayx_destroy(p->dx, p->dxId);
        p->dxCreated = false;
        for (unsigned i = 0; i < 6; i++) if (p->frames[i]) p->frames[i]->busy = false;
    }
    p->dxNeedsReset = false;
}

static bool dx_ensure_swapchain(NativeDrawable* p) {
    if (!p->dx) return false;
    if (p->dxCreated) return true;
    GDTarget* t[6] = {0};
    for (unsigned i = 0; i < 6; i++) {
        Frame* f = frame_create(p, i);
        if (!f) return false;
        f->busy = false;
        t[i] = f->target;
    }
    uint8_t sid = ++p->dxId;
    if (!sid) sid = ++p->dxId;
    if (!gd_displayx_create(p->dx, sid, p->window, dx_present_mode(p), t, 6)) {
        dx_disable(p);
        return false;
    }
    p->dxId = sid;
    p->dxCreated = true;
    p->dxNeedsReset = false;
    return true;
}

/* Process wire/DisplayX events. Returns 1 if something happened, 0 timeout, -1 error. */
static int drain_events(NativeDrawable* p, int wait_ms) {
    int done = 0;
    if (p->dx && p->dxCreated) {
        uint32_t mask = 0; bool reset = false;
        int r = gd_displayx_poll(p->dx, wait_ms, p->dxId, &mask, &reset);
        if (r > 0) {
            for (unsigned i = 0; i < 6; i++) if ((mask & (1u << i)) && p->frames[i]) p->frames[i]->busy = false;
            if (reset) p->dxNeedsReset = true;
            done = 1;
            wait_ms = 0;
        } else if (r < 0) return -1;
    }
    if (p->wire) {
        GDWireEvent e;
        int wt = (done || p->dx) ? 0 : wait_ms;
        int r = gd_wire_event(p->wire, &e, wt);
        while (r > 0) {
            done = 1;
            if (e.type == 0 && e.width && e.height) {
                p->pendingWidth = e.width; p->pendingHeight = e.height;
            } else if (e.type == 1) {
                p->serial = e.serial;
            } else if (e.type == 2) {
                for (unsigned i = 0; i < 6; i++)
                    if (p->frames[i] && p->frames[i]->pixmap == e.pixmap && p->frames[i]->serial == e.serial)
                        p->frames[i]->busy = false;
            }
            r = gd_wire_event(p->wire, &e, 0);
        }
        if (r < 0) return -1;
    }
    return done;
}

static Frame* acquire_frame(NativeDrawable* p, unsigned* out_slot) {
    if (p->dx) {
        if (!p->dxCreated && !dx_ensure_swapchain(p)) {
            dx_disable(p);
        }
    }
    drain_events(p, 0);
    for (int attempt = 0; attempt < 1000; attempt++) {
        for (unsigned off = 0; off < 6; off++) {
            unsigned slot = (p->nextSlot + off) % 6;
            Frame* f = p->frames[slot];
            if (!f) f = frame_create(p, slot);
            if (!f) continue;
            if (!f->busy) { *out_slot = slot; return f; }
        }
        if (drain_events(p, 5) < 0) break;
    }
    return NULL;
}

/* Non-blocking: pick a free frame now or return NULL. Never waits in swap.
 * Callers drain events once; only inspect the current busy flags here. */
static Frame* try_acquire_frame(NativeDrawable* p, unsigned* out_slot) {
    for (unsigned off = 0; off < 6; off++) {
        unsigned slot = (p->nextSlot + off) % 6;
        Frame* f = p->frames[slot];
        if (!f) f = frame_create(p, slot);
        if (!f) continue;
        if (!f->busy) { *out_slot = slot; return f; }
    }
    return NULL;
}

static void open_displayx(NativeDrawable* p) {
    p->dx = gd_displayx_open();
    p->dxCreated = false;
}

static NativeDrawable* find_drawable(GDDisplay* d, GLXDrawable id) {
    for (NativeDrawable* p = d->drawables; p; p = p->next)
        if (p->id == id && !p->deleted) return p;
    return NULL;
}

static NativeDrawable* make_window(GDDisplay* d, GLXDrawable id) {
    NativeDrawable* p = find_drawable(d, id);
    if (p) return p;
    if (d->dpy && xsync) xsync(d->dpy, 0);
    p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->id = id; p->window = (uint32_t)id; p->display = d;
    p->wire = gd_wire_open(d->name);
    if (!p->wire) goto fail;
    unsigned width = 0, height = 0, depth = 0;
    if (!gd_wire_geometry(p->wire, (uint32_t)id, &width, &height, &depth)) goto fail;
    p->width = width; p->height = height; p->depth = depth;
    p->activeSlot = -1;
    uint32_t eid = gd_wire_id(p->wire);
    if (!eid || !gd_wire_select(p->wire, (uint32_t)id, eid)) goto fail;
    open_displayx(p);
    /* Draw straight into the frame buffers we present: no offscreen render
     * target and no per-frame blit copy. Fall back to the old path if no
     * frame can be created. */
    p->direct = true;
    {
        unsigned slot = 0;
        Frame* f = acquire_frame(p, &slot);
        if (f) {
            p->activeSlot = (int)slot;
            p->render = f->target;
        } else {
            p->direct = false;
            p->render = gd_target_create_internal((int)width, (int)height, -1);
            if (!p->render) goto fail;
        }
    }
    p->next = d->drawables;
    d->drawables = p;
    nlog("native: window drawable %lu %ux%u depth=%u dx=%d direct=%d", (unsigned long)id, width, height, depth, p->dx != NULL, p->direct ? 1 : 0);
    return p;
fail:
    destroy_drawable_targets(p);
    if (p->wire) gd_wire_close(p->wire);
    free(p);
    return NULL;
}

static bool copy_to_output(GLXContext c, GDTarget* output) {
    if (!c || !c->draw || !output) return false;
    View* src = get_view(c, c->draw->render);
    View* dst = get_view(c, output);
    if (!src || !dst) return false;
    int w = (int)output->width, h = (int)output->height;
    GLint savedDraw = 0, savedRead = 0;
    ngl.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &savedDraw);
    ngl.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &savedRead);
    GLboolean scissor = ngl.IsEnabled(GL_SCISSOR_TEST);
    if (scissor) ngl.Disable(GL_SCISSOR_TEST);
    ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, src->fbo);
    GLint oldReadBuf = GL_COLOR_ATTACHMENT0;
    ngl.GetIntegerv(GL_READ_BUFFER, &oldReadBuf);
    ngl.ReadBuffer(GL_COLOR_ATTACHMENT0);
    ngl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, dst->fbo);
    GLint oldDrawBuf = GL_COLOR_ATTACHMENT0;
    ngl.GetIntegerv(GL_DRAW_BUFFER0, &oldDrawBuf);
    const GLenum color = GL_COLOR_ATTACHMENT0;
    ngl.DrawBuffers(1, &color);
    ngl.BlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    const GLenum restore = (GLenum)oldDrawBuf;
    ngl.DrawBuffers(1, &restore);
    ngl.ReadBuffer((GLenum)oldReadBuf);
    ngl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)savedDraw);
    ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)savedRead);
    if (scissor) ngl.Enable(GL_SCISSOR_TEST);
    return true;
}

static int create_present_fence_fd(void) {
    if (!native_fence_sync || !egl_dpy) return -1;
    EGLSyncKHR sync = egl_create_sync(egl_dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
    if (!sync || sync == EGL_NO_SYNC_KHR) return -1;
    /* Creating the sync inserts it into the GL command stream, so one flush
     * submits queued GL and signals the fence after that work completes. */
    ngl.Flush();
    int fd = -1;
    if (!egl_dup_fence_fd(egl_dpy, sync, &fd)) fd = -1;
    egl_destroy_sync(egl_dpy, sync);
    return fd;
}

static void resize_drawable(NativeDrawable* p, unsigned width, unsigned height, unsigned depth, GLXContext c) {
    if (width == p->width && height == p->height && depth == p->depth) return;
    if (width == 0 || height == 0 || width > 16383) return;
    /* Wait for in-flight frames before replacing their storage. */
    uint64_t deadline = mono_ns() + 3000000000ull;
    for (;;) {
        bool busy = false;
        for (unsigned i = 0; i < 6; i++) if (p->frames[i] && p->frames[i]->busy) busy = true;
        if (!busy) break;
        if (mono_ns() >= deadline) break;
        if (drain_events(p, 5) < 0) break;
    }
    dx_teardown(p);
    free_all_frames(p);
    if (p->spare) { gd_target_destroy_public(p->spare); p->spare = NULL; }
    if (!p->direct && p->render) gd_target_destroy_public(p->render);
    p->render = NULL;
    p->width = width; p->height = height; p->depth = depth;
    p->pendingWidth = p->pendingHeight = 0;
    if (p->direct) {
        unsigned slot = 0;
        Frame* f = acquire_frame(p, &slot);
        if (f) {
            p->activeSlot = (int)slot;
            p->render = f->target;
        } else {
            p->spare = gd_target_create_internal((int)width, (int)height, -1);
            p->activeSlot = -1;
            p->render = p->spare;
        }
        if (!p->render) { nlog("native: resize target failed %ux%u", width, height); return; }
    } else {
        GDTarget* render = gd_target_create_internal((int)width, (int)height, -1);
        if (!render) { nlog("native: resize target failed %ux%u", width, height); return; }
        p->render = render;
    }
    if (c && (c->draw == p || c->read == p)) refresh_context_defaults(c);
    nlog("native: resized %lu to %ux%u depth=%u", (unsigned long)p->id, width, height, depth);
}

static int swap_buffers(Display* dpy, GLXDrawable id) {
    pthread_mutex_lock(&glx_lock);
    int submitted = 0;
    GLXContext c = current_locked();
    NativeDrawable* p = c ? find_drawable(c->display, id) : NULL;
    if (!c || c->display->dpy != dpy || !p || c->draw_id != id) goto out;
    if (p->pbuffer) {
        ngl.Flush();
        submitted = 1;
        goto out;
    }
    drain_events(p, 0);
    if (p->dx && p->dxNeedsReset) {
        dx_teardown(p);
        if (c->draw == p) refresh_context_defaults(c);
        if (!dx_ensure_swapchain(p)) {
            dx_disable(p);
            if (!p->frames[0]) {
                /* X11 fallback will create frames on demand. */
            }
        }
    }
    if (p->dx && !p->dxCreated && !dx_ensure_swapchain(p)) dx_disable(p);
    unsigned slot = 0;
    Frame* frame = NULL;
    bool need_copy = true;
    if (p->direct && p->activeSlot >= 0 && p->frames[p->activeSlot]) {
        slot = (unsigned)p->activeSlot;
        frame = p->frames[slot];
        need_copy = false;
    } else {
        frame = try_acquire_frame(p, &slot);
        if (!frame) {
            /* All buffers still in use: skip this present instead of waiting. */
            goto out;
        }
    }
    if (need_copy && !copy_to_output(c, frame->target)) {
        nlog("native: present copy failed for window %lu", (unsigned long)p->window);
        goto out;
    }
    const bool use_dx = p->dx && p->dxCreated;
    int fence_fd = -1;
    if (use_dx || (p->wire && gd_wire_supports_fence_fd(p->wire))) {
        fence_fd = create_present_fence_fd();
        if (fence_fd < 0) ngl.Finish();
    } else {
        ngl.Finish();
    }
    uint32_t serial = ++p->serial;
    int ok = 0;
    if (use_dx) {
        ok = gd_displayx_present(p->dx, p->dxId, slot, ++p->dxPresentId, fence_fd);
        fence_fd = -1;
        if (!ok) {
            nlog("native: DisplayX present failed: %s", gd_displayx_error(p->dx));
            dx_disable(p);
        }
    } else if (p->wire && fence_fd >= 0 && gd_wire_supports_fence_fd(p->wire)) {
        ok = gd_wire_present_fd(p->wire, p->window, frame->pixmap, serial, 0, fence_fd);
        fence_fd = -1;
    } else {
        if (fence_fd >= 0) { close(fence_fd); fence_fd = -1; }
        ok = gd_wire_present(p->wire, p->window, frame->pixmap, serial, 0, 0, 0, NULL);
    }
    if (ok) {
        frame->serial = serial;
        frame->busy = true;
        p->nextSlot = (slot + 1) % 6;
        submitted = 1;
        if (p->direct) {
            unsigned nslot = 0;
            Frame* nf = try_acquire_frame(p, &nslot);
            if (nf) {
                p->activeSlot = (int)nslot;
                p->render = nf->target;
            } else {
                /* No free buffer: draw next frame offscreen, copy on swap. */
                if (!p->spare)
                    p->spare = gd_target_create_internal((int)p->width, (int)p->height, -1);
                p->activeSlot = -1;
                p->render = p->spare;
            }
            if (c->draw == p || c->read == p) refresh_context_defaults(c);
        }
        static bool logged_first;
        if (!logged_first) {
            logged_first = true;
            nlog("native: first present ok window=%lu %ux%u dx=%d", (unsigned long)p->window, p->width, p->height, use_dx);
        }
    }
    if (p->pendingWidth && p->pendingHeight &&
        (p->pendingWidth != p->width || p->pendingHeight != p->height))
        resize_drawable(p, p->pendingWidth, p->pendingHeight, p->depth, c);
out:
    /* Log each error once, not on every present while it persists. */
    if (p && p->dx) {
        const char* err = gd_displayx_error(p->dx);
        if (err && err[0]) {
            if (!p->dxErrorLogged) {
                p->dxErrorLogged = true;
                nlog("native: DisplayX error: %s", err);
            }
        } else {
            p->dxErrorLogged = false;
        }
    }
    if (p && p->wire) {
        const char* err = gd_wire_error(p->wire);
        if (err && err[0]) {
            if (!p->wireErrorLogged) {
                p->wireErrorLogged = true;
                nlog("native: X11 present error: %s", err);
            }
        } else {
            p->wireErrorLogged = false;
        }
    }
    pthread_mutex_unlock(&glx_lock);
    return submitted;
}

/* ------------------------------------------------------------------ */
/* Native fence stubs needed by x11_wire.c                            */
/* ------------------------------------------------------------------ */

bool gd_present_can_fence(void) { return false; }
bool gd_present_can_fence_fd(void) { return native_fence_sync; }
void* gd_present_create_fence(uint64_t* create_ns, uint64_t* flush_ns) {
    if (create_ns) *create_ns = 0;
    if (flush_ns) *flush_ns = 0;
    return NULL;
}
int gd_present_create_fence_fd(uint64_t* create_ns, uint64_t* flush_ns) {
    if (create_ns) *create_ns = 0;
    if (flush_ns) *flush_ns = 0;
    return create_present_fence_fd();
}
bool gd_present_wait_fence(void* fence) { (void)fence; return true; }
void gd_present_destroy_fence(void* fence) {
    if (fence && egl_destroy_sync) egl_destroy_sync(egl_dpy, (EGLSyncKHR)fence);
}

/* ------------------------------------------------------------------ */
/* GL overlays: FBO 0 maps to the drawable's private render target    */
/* ------------------------------------------------------------------ */

static void map_draw_mode(GLXContext c, GLenum* mode) {
    if (!c || c->app_draw_fbo != 0) return;
    switch (*mode) {
    case GL_BACK: case GL_FRONT: case GL_LEFT: case GL_RIGHT:
    case GL_BACK_LEFT: case GL_BACK_RIGHT: case GL_FRONT_LEFT: case GL_FRONT_RIGHT:
        *mode = GL_COLOR_ATTACHMENT0; break;
    default: break;
    }
}

GD_PUBLIC const GLubyte* GL_APIENTRY glGetString(GLenum name) {
    static char renderer_name[192];
    switch (name) {
    case GL_VENDOR: return (const GLubyte*)"Panfrost";
    case GL_RENDERER:
        if (!renderer_name[0]) {
            const char* host = ngl.GetString ? (const char*)ngl.GetString(GL_RENDERER) : NULL;
            int n = 0;
            if (host) { while (host[n] && !(host[n] == ' ' && host[n + 1] == '(')) n++; }
            if (n > 0) snprintf(renderer_name, sizeof(renderer_name), "Panfrost(%.*s)", n, host);
            else snprintf(renderer_name, sizeof(renderer_name), "Panfrost");
        }
        return (const GLubyte*)renderer_name;
    case GL_VERSION: return (const GLubyte*)"3.3 Panfrost";
    default: return ngl.GetString ? ngl.GetString(name) : NULL;
    }
}

GD_PUBLIC void GL_APIENTRY glGetIntegerv(GLenum pname, GLint* params) {
    GLXContext c = current_ctx();
    if (c && params) {
        if (pname == GL_FRAMEBUFFER_BINDING || pname == GL_DRAW_FRAMEBUFFER_BINDING) {
            *params = (GLint)c->app_draw_fbo; return;
        }
        if (pname == GL_READ_FRAMEBUFFER_BINDING) {
            *params = (GLint)c->app_read_fbo; return;
        }
    }
    ngl.GetIntegerv(pname, params);
}

GD_PUBLIC void GL_APIENTRY glBindFramebuffer(GLenum target, GLuint framebuffer) {
    GLXContext c = current_ctx();
    if (!c) { ngl.BindFramebuffer(target, framebuffer); return; }
    if (target == GL_FRAMEBUFFER) {
        c->app_draw_fbo = c->app_read_fbo = framebuffer;
        ngl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer ? framebuffer : c->default_draw_fbo);
        ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer ? framebuffer : c->default_read_fbo);
    } else if (target == GL_DRAW_FRAMEBUFFER) {
        c->app_draw_fbo = framebuffer;
        ngl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer ? framebuffer : c->default_draw_fbo);
    } else if (target == GL_READ_FRAMEBUFFER) {
        c->app_read_fbo = framebuffer;
        ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer ? framebuffer : c->default_read_fbo);
    } else {
        ngl.BindFramebuffer(target, framebuffer);
    }
}

GD_PUBLIC void GL_APIENTRY glDrawBuffer(GLenum mode) {
    map_draw_mode(current_ctx(), &mode);
    ngl.DrawBuffer(mode);
}

GD_PUBLIC void GL_APIENTRY glReadBuffer(GLenum mode) {
    GLXContext c = current_ctx();
    if (c && c->app_read_fbo == 0) {
        switch (mode) {
        case GL_BACK: case GL_FRONT: case GL_LEFT: case GL_RIGHT:
        case GL_BACK_LEFT: case GL_BACK_RIGHT: case GL_FRONT_LEFT: case GL_FRONT_RIGHT:
            mode = GL_COLOR_ATTACHMENT0; break;
        default: break;
        }
    }
    ngl.ReadBuffer(mode);
}

GD_PUBLIC void GL_APIENTRY glDrawBuffers(GLsizei n, const GLenum* bufs) {
    GLXContext c = current_ctx();
    if (!c || c->app_draw_fbo != 0 || !bufs) { ngl.DrawBuffers(n, bufs); return; }
    GLenum tmp[32];
    GLenum* out = tmp;
    if (n > 32) { ngl.DrawBuffers(n, bufs); return; }
    for (GLsizei i = 0; i < n; i++) {
        GLenum b = bufs[i];
        if (b == GL_BACK || b == GL_FRONT || b == GL_LEFT || b == GL_RIGHT ||
            b == GL_BACK_LEFT || b == GL_BACK_RIGHT || b == GL_FRONT_LEFT || b == GL_FRONT_RIGHT)
            tmp[i] = (i == 0) ? GL_COLOR_ATTACHMENT0 : GL_NONE;
        else
            tmp[i] = b;
    }
    ngl.DrawBuffers(n, out);
}
