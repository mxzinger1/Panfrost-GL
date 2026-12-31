/* ------------------------------------------------------------------ */
/* Freeze diagnostics: watchdog + GL call tracing                     */
/* ------------------------------------------------------------------ */
#include <dirent.h>

static uint64_t dbg_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static volatile const char* dbg_stage = "startup";
static volatile uint64_t dbg_stage_ns;
static volatile const char* dbg_gl = "none";
static volatile uint64_t dbg_gl_ns;
static volatile unsigned dbg_swaps;
static volatile unsigned dbg_gl_calls;
static volatile int dbg_started;
static volatile uint64_t dbg_last_swap_ns;
static volatile uint64_t dbg_last_dump_ns;

static void dbg_set_stage(const char* stage) {
    dbg_stage = stage;
    dbg_stage_ns = dbg_ns();
}

static void dbg_enter(const char* name) {
    dbg_gl = name;
    dbg_gl_ns = dbg_ns();
    dbg_gl_calls = dbg_gl_calls + 1;
}

static void dbg_read_file(const char* path, char* out, size_t cap) {
    out[0] = 0;
    FILE* f = fopen(path, "r");
    if (!f) return;
    if (fgets(out, (int)cap, f)) {
        size_t n = strlen(out);
        while (n && (out[n - 1] == '\n' || out[n - 1] == ' ')) out[--n] = 0;
    }
    fclose(f);
}

static void dbg_dump_threads(void) {
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[128], comm[64], stat[256], wchan[64], sysc[256];
        snprintf(path, sizeof(path), "/proc/self/task/%s/comm", e->d_name);
        dbg_read_file(path, comm, sizeof(comm));
        snprintf(path, sizeof(path), "/proc/self/task/%s/stat", e->d_name);
        dbg_read_file(path, stat, sizeof(stat));
        char state = '?';
        char* rp = strrchr(stat, ')');
        if (rp && rp[1] == ' ') state = rp[2];
        snprintf(path, sizeof(path), "/proc/self/task/%s/wchan", e->d_name);
        dbg_read_file(path, wchan, sizeof(wchan));
        snprintf(path, sizeof(path), "/proc/self/task/%s/syscall", e->d_name);
        dbg_read_file(path, sysc, sizeof(sysc));
        nlog("diag: thread %s state=%c comm=%s wchan=%s syscall=%s", e->d_name, state, comm, wchan, sysc);
    }
    closedir(d);
}

static void* dbg_watchdog(void* arg) {
    (void)arg;
    for (;;) {
        struct timespec ts = {3, 0};
        nanosleep(&ts, NULL);
        uint64_t now = dbg_ns();
        const char* stage = (const char*)dbg_stage;
        const char* gl = (const char*)dbg_gl;
        uint64_t sta = dbg_stage_ns ? now - dbg_stage_ns : 0;
        uint64_t gla = dbg_gl_ns ? now - dbg_gl_ns : 0;
        uint64_t last = dbg_last_swap_ns;
        uint64_t idle = last && now > last ? now - last : 0;
        nlog("diag: swaps=%u gl_calls=%u stage=%s stage_ms=%llu last_gl=%s gl_ms=%llu idle_ms=%llu",
             dbg_swaps, dbg_gl_calls, stage, (unsigned long long)(sta / 1000000ull),
             gl, (unsigned long long)(gla / 1000000ull), (unsigned long long)(idle / 1000000ull));
        if (dbg_swaps && idle > 4000000000ull && now - dbg_last_dump_ns > 9000000000ull) {
            dbg_last_dump_ns = now;
            nlog("diag: stall detected for %llu ms; thread dump follows",
                 (unsigned long long)(idle / 1000000ull));
            dbg_dump_threads();
        }
    }
    return NULL;
}

static void dbg_start(void) {
    if (dbg_started) return;
    dbg_started = 1;
    dbg_stage_ns = dbg_ns();
    dbg_gl_ns = dbg_ns();
    pthread_t t;
    if (pthread_create(&t, NULL, dbg_watchdog, NULL) == 0) pthread_detach(t);
}

/* Real GL entry points for traced calls. */
#define DBG_DEF(ret, name, params, args) \
    static ret (*dbg_real_##name) params; \
    static ret dbg_wrap_##name params { \
        if (!dbg_real_##name) dbg_real_##name = (ret (*) params)egl_GetProcAddress(#name); \
        dbg_enter(#name); \
        return dbg_real_##name args; \
    }

DBG_DEF(void, glFinish, (void), ())
DBG_DEF(void, glFlush, (void), ())
DBG_DEF(void, glLinkProgram, (GLuint a), (a))
DBG_DEF(void, glCompileShader, (GLuint a), (a))
DBG_DEF(void, glShaderSource, (GLuint a, GLsizei b, const GLchar* const* c, const GLint* d), (a, b, c, d))
DBG_DEF(void, glTexImage2D, (GLenum a, GLint b, GLint c, GLsizei d, GLsizei e, GLint f, GLenum g, GLenum h, const void* i), (a, b, c, d, e, f, g, h, i))
DBG_DEF(void, glTexSubImage2D, (GLenum a, GLint b, GLint c, GLint d, GLsizei e, GLsizei f, GLenum g, GLenum h, const void* i), (a, b, c, d, e, f, g, h, i))
DBG_DEF(void, glBufferData, (GLenum a, GLsizeiptr b, const void* c, GLenum d), (a, b, c, d))
DBG_DEF(void, glBufferSubData, (GLenum a, GLintptr b, GLsizeiptr c, const void* d), (a, b, c, d))
DBG_DEF(void, glReadPixels, (GLint a, GLint b, GLsizei c, GLsizei d, GLenum e, GLenum f, void* g), (a, b, c, d, e, f, g))
DBG_DEF(void, glDrawElements, (GLenum a, GLsizei b, GLenum c, const void* d), (a, b, c, d))
DBG_DEF(void, glDrawArrays, (GLenum a, GLint b, GLsizei c), (a, b, c))
DBG_DEF(GLenum, glClientWaitSync, (GLsync a, GLbitfield b, GLuint64 c), (a, b, c))
DBG_DEF(GLsync, glFenceSync, (GLenum a, GLbitfield b), (a, b))
DBG_DEF(void, glUseProgram, (GLuint a), (a))
DBG_DEF(GLint, glGetUniformLocation, (GLuint a, const GLchar* b), (a, b))
DBG_DEF(void, glGetShaderiv, (GLuint a, GLenum b, GLint* c), (a, b, c))
DBG_DEF(void, glGetProgramiv, (GLuint a, GLenum b, GLint* c), (a, b, c))
DBG_DEF(void, glDeleteTextures, (GLsizei a, const GLuint* b), (a, b))
DBG_DEF(void, glGenTextures, (GLsizei a, GLuint* b), (a, b))
DBG_DEF(void*, glMapBufferRange, (GLenum a, GLintptr b, GLsizeiptr c, GLbitfield d), (a, b, c, d))
DBG_DEF(GLboolean, glUnmapBuffer, (GLenum a), (a))
DBG_DEF(void, glClear, (GLbitfield a), (a))

static void* dbg_gl_proc(const char* name) {
    if (!name) return NULL;
    struct { const char* name; void* fn; } table[] = {
        {"glFinish", (void*)dbg_wrap_glFinish},
        {"glFlush", (void*)dbg_wrap_glFlush},
        {"glLinkProgram", (void*)dbg_wrap_glLinkProgram},
        {"glCompileShader", (void*)dbg_wrap_glCompileShader},
        {"glShaderSource", (void*)dbg_wrap_glShaderSource},
        {"glTexImage2D", (void*)dbg_wrap_glTexImage2D},
        {"glTexSubImage2D", (void*)dbg_wrap_glTexSubImage2D},
        {"glBufferData", (void*)dbg_wrap_glBufferData},
        {"glBufferSubData", (void*)dbg_wrap_glBufferSubData},
        {"glReadPixels", (void*)dbg_wrap_glReadPixels},
        {"glDrawElements", (void*)dbg_wrap_glDrawElements},
        {"glDrawArrays", (void*)dbg_wrap_glDrawArrays},
        {"glClientWaitSync", (void*)dbg_wrap_glClientWaitSync},
        {"glFenceSync", (void*)dbg_wrap_glFenceSync},
        {"glUseProgram", (void*)dbg_wrap_glUseProgram},
        {"glGetUniformLocation", (void*)dbg_wrap_glGetUniformLocation},
        {"glGetShaderiv", (void*)dbg_wrap_glGetShaderiv},
        {"glGetProgramiv", (void*)dbg_wrap_glGetProgramiv},
        {"glDeleteTextures", (void*)dbg_wrap_glDeleteTextures},
        {"glGenTextures", (void*)dbg_wrap_glGenTextures},
        {"glMapBufferRange", (void*)dbg_wrap_glMapBufferRange},
        {"glUnmapBuffer", (void*)dbg_wrap_glUnmapBuffer},
        {"glClear", (void*)dbg_wrap_glClear},
    };
    for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (strcmp(name, table[i].name) == 0) return table[i].fn;
    return NULL;
}
