/* ------------------------------------------------------------------ */
/* Targets and views                                                  */
/* ------------------------------------------------------------------ */

struct GDTarget {
    int width, height, kind;
    int refs;
    bool deleted;
    EGLImageKHR image;
    AHardwareBuffer* buffer;
    struct GDTarget* next;
};

typedef struct View {
    GDTarget* target;
    GLuint fbo, texture, depth;
    struct View* next;
} View;

static GDTarget* targets;

static void target_free(GDTarget* t) {
    if (!t) return;
    if (t->image && egl_destroy_image) egl_destroy_image(egl_dpy, t->image);
    if (t->buffer) AHardwareBuffer_release(t->buffer);
    GDTarget** slot = &targets;
    while (*slot && *slot != t) slot = &(*slot)->next;
    if (*slot == t) *slot = t->next;
    free(t);
}

static GDTarget* gd_target_create_internal(int width, int height, int kind) {
    if (width <= 0 || height <= 0 || width > 32767 || height > 32767) return NULL;
    GDTarget* t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->width = width; t->height = height; t->kind = kind; t->refs = 1;
    if (kind > 0) {
        if (!egl_get_native_client_buffer || !egl_create_image || !egl_destroy_image) {
            nlog("native: EGL AHB helpers unavailable");
            free(t); return NULL;
        }
        AHardwareBuffer_Desc desc = {0};
        desc.width = (uint32_t)width; desc.height = (uint32_t)height; desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        desc.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
        const char* dx_env = getenv("GLADIO_DISPLAYX");
        const char* ahb_mode = getenv("GLADIO_AHB_MODE");
        const bool dx_mode = (dx_env && strcmp(dx_env, "1") == 0) || (ahb_mode && ahb_mode[0] != '\0');
        const uint64_t legacy_usage = desc.usage | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
        int rc = -1;
        if (!dx_mode) {
            desc.usage = legacy_usage;
            rc = AHardwareBuffer_allocate(&desc, &t->buffer);
        } else {
            const uint64_t base_usage = desc.usage | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
            const uint64_t ubwc_usage = base_usage | (1ULL << 28);
            const uint64_t plain_usage = base_usage | AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
            uint64_t primary = plain_usage, fallback = legacy_usage;
            if (ahb_mode && ahb_mode[0] != '\0') {
                if (strcmp(ahb_mode, "legacy") == 0) { primary = fallback = legacy_usage; }
                else if (strcmp(ahb_mode, "plain") == 0) { primary = plain_usage; fallback = legacy_usage; }
                else if (strcmp(ahb_mode, "gpu") == 0) { primary = base_usage; fallback = plain_usage; }
                else if (strcmp(ahb_mode, "ubwc") == 0) { primary = ubwc_usage; fallback = base_usage; }
            }
            desc.usage = primary;
            rc = AHardwareBuffer_allocate(&desc, &t->buffer);
            if (rc != 0 && fallback != desc.usage) { desc.usage = fallback; rc = AHardwareBuffer_allocate(&desc, &t->buffer); }
            if (rc != 0 && desc.usage != plain_usage) { desc.usage = plain_usage; rc = AHardwareBuffer_allocate(&desc, &t->buffer); }
            if (rc != 0 && desc.usage != legacy_usage) { desc.usage = legacy_usage; rc = AHardwareBuffer_allocate(&desc, &t->buffer); }
        }
        if (rc != 0) {
            nlog("native: AHardwareBuffer_allocate failed rc=%d %dx%d usage=0x%llx", rc, width, height,
                 (unsigned long long)desc.usage);
            free(t); return NULL;
        }
        EGLint attrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        t->image = egl_create_image(egl_dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                    egl_get_native_client_buffer(t->buffer), attrs);
        if (!t->image) {
            nlog("native: eglCreateImageKHR(AHB) failed err=0x%x %dx%d", egl_GetError(), width, height);
            AHardwareBuffer_release(t->buffer);
            free(t); return NULL;
        }
    }
    t->next = targets;
    targets = t;
    return t;
}

static void gd_target_destroy_public(GDTarget* t) {
    if (!t || t->deleted) return;
    t->deleted = true;
    if (--t->refs == 0) target_free(t);
}

int gd_target_send(GDTarget* t, int fd) {
    if (!t || t->kind <= 0 || !t->buffer) return -1;
    return AHardwareBuffer_sendHandleToUnixSocket(t->buffer, fd);
}

/* ------------------------------------------------------------------ */
/* Native contexts, drawables and GLX                                 */
/* ------------------------------------------------------------------ */

typedef struct NativeDrawable NativeDrawable;
typedef struct GDDisplay GDDisplay;

typedef struct Frame {
    GDTarget* target;
    uint32_t pixmap;
    uint32_t serial;
    bool busy;
} Frame;

struct NativeDrawable {
    GLXDrawable id;
    uint32_t window;
    unsigned width, height, depth;
    bool pbuffer, deleted;
    int interval;
    GDWire* wire;
    GDDisplay* display;
    GDTarget* render;       /* active draw target (frame target when direct) */
    GDTarget* spare;        /* offscreen fallback when no frame is free */
    int activeSlot;         /* frame being drawn into, -1 = spare/offscreen */
    bool direct;            /* draw straight into the presented AHB buffers */
    GDDisplayX* dx;
    uint8_t dxId;
    bool dxCreated, dxNeedsReset;
    uint64_t dxPresentId;
    Frame* frames[6];
    unsigned nextSlot;
    uint32_t serial;
    uint32_t pendingWidth, pendingHeight;
    bool recheckGeometry;
    unsigned long events;
    struct NativeDrawable* next;
};

struct __GLXFBConfigRec {
    GDDisplay* display;
    GDVisual visual;
    int id;
    bool doubleBuffered;
};

typedef struct GDDisplay {
    Display* dpy;
    char* name;
    GDWire* wire;
    struct __GLXFBConfigRec configs[32];
    unsigned nconfig;
    NativeDrawable* drawables;
    struct GDDisplay* next;
} GDDisplay;

struct __GLXcontextRec {
    GDDisplay* display;
    EGLContext egl;
    EGLSurface surface;
    GLXFBConfig config;
    NativeDrawable *draw, *read;
    GLXDrawable draw_id, read_id;
    GLuint app_draw_fbo, app_read_fbo;
    GLuint default_draw_fbo, default_read_fbo;
    View* views;
    unsigned token;
    bool deleted, ever_bound;
    int major, minor, profile, flags;
    struct __GLXcontextRec* next;
};

static pthread_mutex_t glx_lock = PTHREAD_MUTEX_INITIALIZER;
static GDDisplay* displays;
static GLXContext contexts;
static unsigned next_token;
static pthread_key_t current_key;
static pthread_once_t key_once = PTHREAD_ONCE_INIT;

static void make_key(void) { pthread_key_create(&current_key, NULL); }
static GLXContext current_locked(void) {
    pthread_once(&key_once, make_key);
    return (GLXContext)pthread_getspecific(current_key);
}
static void set_current_locked(GLXContext c) {
    pthread_once(&key_once, make_key);
    pthread_setspecific(current_key, c);
}
static GLXContext current_ctx(void) {
    pthread_once(&key_once, make_key);
    return (GLXContext)pthread_getspecific(current_key);
}

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static View* get_view(GLXContext c, GDTarget* t) {
    if (!t) return NULL;
    for (View* v = c->views; v; v = v->next)
        if (v->target == t) return v;
    View* v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->target = t;
    GLint oldTex = 0, oldRb = 0, oldDraw = 0, oldRead = 0;
    ngl.GetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex);
    ngl.GetIntegerv(GL_RENDERBUFFER_BINDING, &oldRb);
    ngl.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    ngl.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    ngl.GenTextures(1, &v->texture);
    ngl.BindTexture(GL_TEXTURE_2D, v->texture);
    ngl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    ngl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (t->image) {
        ngl.EGLImageTargetTexture2D(GL_TEXTURE_2D, t->image);
    } else {
        ngl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t->width, t->height, 0,
                       GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    }
    ngl.GenFramebuffers(1, &v->fbo);
    ngl.BindFramebuffer(GL_FRAMEBUFFER, v->fbo);
    ngl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, v->texture, 0);
    {
        ngl.GenRenderbuffers(1, &v->depth);
        ngl.BindRenderbuffer(GL_RENDERBUFFER, v->depth);
        ngl.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, t->width, t->height);
        ngl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, v->depth);
    }
    GLenum status = ngl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    ngl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)oldDraw);
    ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)oldRead);
    ngl.BindTexture(GL_TEXTURE_2D, (GLuint)oldTex);
    ngl.BindRenderbuffer(GL_RENDERBUFFER, (GLuint)oldRb);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        nlog("native: target FBO incomplete status=0x%x %dx%d kind=%d", status, t->width, t->height, t->kind);
        ngl.DeleteFramebuffers(1, &v->fbo);
        ngl.DeleteTextures(1, &v->texture);
        if (v->depth) ngl.DeleteRenderbuffers(1, &v->depth);
        free(v); return NULL;
    }
    v->target->refs++;
    v->next = c->views;
    c->views = v;
    return v;
}

static void free_context_views(GLXContext c) {
    View* v = c->views;
    while (v) {
        View* next = v->next;
        if (v->target && --v->target->refs == 0) target_free(v->target);
        free(v);
        v = next;
    }
    c->views = NULL;
}

/* Bind the application-visible FBO ids to the real FBOs in this context. */
static void bind_host_fbos(GLXContext c) {
    if (!c) return;
    GLuint df = c->app_draw_fbo ? c->app_draw_fbo : c->default_draw_fbo;
    GLuint rf = c->app_read_fbo ? c->app_read_fbo : c->default_read_fbo;
    ngl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, df);
    ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, rf);
}

static void refresh_context_defaults(GLXContext c) {
    if (!c || !c->draw || !c->read) return;
    View* dv = get_view(c, c->draw->render);
    View* rv = c->read == c->draw ? dv : get_view(c, c->read->render);
    c->default_draw_fbo = dv ? dv->fbo : 0;
    c->default_read_fbo = rv ? rv->fbo : 0;
    bind_host_fbos(c);
}

static GDDisplay* find_display(Display* dpy) {
    for (GDDisplay* d = displays; d; d = d->next) if (d->dpy == dpy) return d;
    return NULL;
}

static void load_xlib(void) {
    static void* lib;
    if (lib) return;
    lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libX11.so", RTLD_NOW | RTLD_LOCAL);
}
static const char* (*xdisplay_string)(Display*);
static int (*xsync)(Display*, Bool);
static XVisualInfo* (*xvisual_info)(Display*, long, XVisualInfo*, int*);
static void load_xlib_syms(void) {
    load_xlib();
    static void* lib;
    if (!lib) { lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL); if (!lib) lib = dlopen("libX11.so", RTLD_NOW | RTLD_LOCAL); }
    if (!lib) return;
    xdisplay_string = (const char* (*)(Display*))dlsym(lib, "XDisplayString");
    xsync = (int (*)(Display*, Bool))dlsym(lib, "XSync");
    xvisual_info = (XVisualInfo* (*)(Display*, long, XVisualInfo*, int*))dlsym(lib, "XGetVisualInfo");
}

static GDDisplay* get_display(Display* dpy) {
    GDDisplay* d = find_display(dpy);
    if (d) return d;
    load_xlib_syms();
    const char* name = (dpy && xdisplay_string) ? xdisplay_string(dpy) : getenv("DISPLAY");
    GDWire* wire = gd_wire_open(name);
    if (!wire) return NULL;
    d = calloc(1, sizeof(*d));
    if (!d) { gd_wire_close(wire); return NULL; }
    d->dpy = dpy; d->wire = wire;
    d->name = strdup(name ? name : ":0");
    GDVisual v[16];
    unsigned n = gd_wire_visuals(wire, v, 16);
    d->nconfig = n * 2;
    for (unsigned i = 0; i < n; i++) {
        for (unsigned b = 0; b < 2; b++) {
            unsigned j = i * 2 + b;
            d->configs[j] = (struct __GLXFBConfigRec){ d, v[i], (int)j + 1, !b };
        }
    }
    d->next = displays;
    displays = d;
    return d;
}

static bool valid_config(GDDisplay* d, GLXFBConfig c) {
    for (unsigned i = 0; i < d->nconfig; i++) if (c == &d->configs[i]) return true;
    return false;
}
static bool valid_context(GLXContext c) {
    for (GLXContext p = contexts; p; p = p->next) if (p == c) return true;
    return false;
}

static int config_value(GLXFBConfig c, int attr, int* v) {
    switch (attr) {
    case GLX_USE_GL: case GLX_RGBA: case GLX_X_RENDERABLE: *v = 1; break;
    case GLX_DOUBLEBUFFER: *v = c->doubleBuffered; break;
    case GLX_RED_SIZE: case GLX_GREEN_SIZE: case GLX_BLUE_SIZE: *v = 8; break;
    case GLX_ALPHA_SIZE: *v = 8; break;
    case GLX_DEPTH_SIZE: *v = 24; break;
    case GLX_STENCIL_SIZE: *v = 8; break;
    case GLX_BUFFER_SIZE: *v = 32; break;
    case GLX_STEREO: case GLX_LEVEL: case GLX_AUX_BUFFERS:
    case GLX_ACCUM_RED_SIZE: case GLX_ACCUM_GREEN_SIZE:
    case GLX_ACCUM_BLUE_SIZE: case GLX_ACCUM_ALPHA_SIZE:
    case GLX_SAMPLE_BUFFERS: case GLX_SAMPLES: case GLX_SCREEN: *v = 0; break;
    case GLX_FBCONFIG_ID: *v = c->id; break;
    case GLX_VISUAL_ID: *v = (int)c->visual.id; break;
    case GLX_X_VISUAL_TYPE: *v = GLX_TRUE_COLOR; break;
    case GLX_CONFIG_CAVEAT: case GLX_TRANSPARENT_TYPE: *v = GLX_NONE; break;
    case GLX_RENDER_TYPE: *v = GLX_RGBA_BIT; break;
    case GLX_DRAWABLE_TYPE: *v = GLX_WINDOW_BIT | GLX_PBUFFER_BIT; break;
    case GLX_MAX_PBUFFER_WIDTH: case GLX_MAX_PBUFFER_HEIGHT: *v = 16384; break;
    case GLX_MAX_PBUFFER_PIXELS: *v = 16384 * 16384; break;
    default: return GLX_BAD_ATTRIBUTE;
    }
    return 0;
}
static bool match_config(GLXFBConfig c, const int* attrs) {
    if (!attrs) return true;
    for (int i = 0; i < 128 && attrs[i]; i += 2) {
        int attr = attrs[i], want = attrs[i + 1], have;
        if (want == (int)GLX_DONT_CARE) continue;
        if (config_value(c, attr, &have)) return false;
        switch (attr) {
        case GLX_RED_SIZE: case GLX_GREEN_SIZE: case GLX_BLUE_SIZE: case GLX_ALPHA_SIZE:
        case GLX_DEPTH_SIZE: case GLX_STENCIL_SIZE: case GLX_BUFFER_SIZE:
        case GLX_SAMPLES: case GLX_SAMPLE_BUFFERS: case GLX_AUX_BUFFERS:
        case GLX_ACCUM_RED_SIZE: case GLX_ACCUM_GREEN_SIZE:
        case GLX_ACCUM_BLUE_SIZE: case GLX_ACCUM_ALPHA_SIZE:
            if (have < want) return false; break;
        case GLX_RENDER_TYPE: case GLX_DRAWABLE_TYPE:
            if ((have & want) != want) return false; break;
        default: if (have != want) return false;
        }
    }
    return true;
}

