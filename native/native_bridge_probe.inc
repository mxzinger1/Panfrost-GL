/* ------------------------------------------------------------------ */
/* Optional frame content probe (diagnostics)                         */
/* ------------------------------------------------------------------ */

typedef void (*DBG_ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);

static int dbg_hash_target_locked(GLXContext c, GDTarget* t, int x, int y, uint32_t* out) {
    static DBG_ReadPixels read_px;
    if (!read_px && egl_GetProcAddress)
        read_px = (DBG_ReadPixels)egl_GetProcAddress("glReadPixels");
    if (!read_px || !t || !out) return 0;
    int w = t->width, h = t->height;
    if (w < 1 || h < 1) return 0;
    View* v = get_view(c, t);
    if (!v) return 0;
    int rw = w < 64 ? w : 64, rh = h < 4 ? h : 4;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + rw > w) x = w - rw;
    if (y + rh > h) y = h - rh;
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
        int w = (int)p->render->width, h = (int)p->render->height;
        uint32_t s0 = 0, s1 = 0, s2 = 0, dh = 0;
        int a = dbg_hash_target_locked(c, p->render, w / 2 - 32, h / 2 - 2, &s0);
        int a1 = dbg_hash_target_locked(c, p->render, 16, h - 20, &s1);
        int a2 = dbg_hash_target_locked(c, p->render, w - 80, 16, &s2);
        int b = (last && last->target) ? dbg_hash_target_locked(c, last->target, w / 2 - 32, h / 2 - 2, &dh) : 0;
        unsigned errs[6];
        int nerr = 0;
        GLenum e;
        for (int i = 0; i < 6 && (e = ngl.GetError()) != 0; i++) errs[nerr++] = (unsigned)e;
        GLint dfb = -1, rfb = -1, vp[4] = {0, 0, 0, 0};
        ngl.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);
        ngl.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
        ngl.GetIntegerv(GL_VIEWPORT, vp);
        nlog("diag: probe swaps=%u ctx=%u draw=%lu tid=%d serial=%u nextslot=%u pixmap=%u src=%08x srcTL=%08x srcBR=%08x dst=%08x glfbo=%d glrfb=%d vp=%d,%d,%d,%d gerr=%u,%u,%u",
             swaps, c->token, (unsigned long)c->draw_id, tid, p->serial, p->nextSlot,
             last ? last->pixmap : 0, a ? s0 : 0, a1 ? s1 : 0, a2 ? s2 : 0, b ? dh : 0,
             (int)dfb, (int)rfb, vp[0], vp[1], vp[2], vp[3],
             nerr > 0 ? errs[0] : 0, nerr > 1 ? errs[1] : 0, nerr > 2 ? errs[2] : 0);
    } else {
        nlog("diag: probe swaps=%u ctx=%s tid=%d", swaps, c ? "yes" : "no", tid);
    }
    pthread_mutex_unlock(&glx_lock);
}
