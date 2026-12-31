/* ------------------------------------------------------------------ */
/* Optional frame content probe (diagnostics)                         */
/* ------------------------------------------------------------------ */

typedef void (*DBG_ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);

static int dbg_hash_target_locked(GLXContext c, GDTarget* t, uint32_t* out) {
    static DBG_ReadPixels read_px;
    if (!read_px && egl_GetProcAddress)
        read_px = (DBG_ReadPixels)egl_GetProcAddress("glReadPixels");
    if (!read_px || !t || !out) return 0;
    int w = t->width, h = t->height;
    if (w < 1 || h < 1) return 0;
    View* v = get_view(c, t);
    if (!v) return 0;
    int rw = w < 64 ? w : 64, rh = h < 4 ? h : 4;
    int x = (w - rw) / 2, y = (h - rh) / 2;
    static unsigned char px[64 * 4 * 4];
    memset(px, 0, sizeof(px));
    GLint savedRead = 0;
    ngl.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &savedRead);
    ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, v->fbo);
    read_px(x, y, rw, rh, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, px);
    ngl.BindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)savedRead);
    uint32_t hash = 2166136261u;
    for (int i = 0; i < rw * rh * 4; i++) { hash ^= px[i]; hash *= 16777619u; }
    *out = hash;
    return 1;
}

static void dbg_probe_now(unsigned swaps, int tid) {
    pthread_mutex_lock(&glx_lock);
    GLXContext c = current_locked();
    if (c && c->draw) {
        NativeDrawable* p = c->draw;
        Frame* last = p->frames[(p->nextSlot + 5) % 6];
        uint32_t sh = 0, dh = 0;
        int a = dbg_hash_target_locked(c, p->render, &sh);
        int b = (last && last->target) ? dbg_hash_target_locked(c, last->target, &dh) : 0;
        nlog("diag: probe swaps=%u ctx=%u draw=%lu tid=%d serial=%u nextslot=%u pixmap=%u src=%08x dst=%08x",
             swaps, c->token, (unsigned long)c->draw_id, tid, p->serial, p->nextSlot,
             last ? last->pixmap : 0, a ? sh : 0, b ? dh : 0);
    } else {
        nlog("diag: probe swaps=%u ctx=%s tid=%d", swaps, c ? "yes" : "no", tid);
    }
    pthread_mutex_unlock(&glx_lock);
}
