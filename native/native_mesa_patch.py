#!/usr/bin/env python3
"""Extra Mesa build patch for the native desktop GL bridge."""
import sys
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else "mesa-src")

def edit(rel, old, new):
    p = root / rel
    s = p.read_text()
    if old not in s:
        raise SystemExit(f"missing pattern in {rel}: {old[:80]!r}")
    p.write_text(s.replace(old, new, 1))

# Let the external libGL stubs resolve Mesa's per-thread desktop GL dispatch.
edit("src/gallium/targets/dri/dri.sym.in",
     "                _mesa_glapi_get_proc_address;\n",
     "                _mesa_glapi_get_proc_address;\n                _mesa_glapi_get_dispatch;\n")

# Build a small static library of desktop GL entry points.
edit("src/mesa/glapi/glapi/meson.build",
     "libglapi_bridge = static_library(\n",
     "libglnative = static_library(\n"
     "  'glnative',\n"
     "  ['native_glstubs.c', glapi_mapi_tmp_h],\n"
     "  include_directories : [inc_mesa, inc_include, inc_src, inc_gallium],\n"
     "  c_args : [c_msvc_compat_args, '-D_GNU_SOURCE', '-fvisibility=default'],\n"
     "  gnu_symbol_visibility : 'default',\n"
     "  dependencies : [dep_thread, idep_mesautil, dep_dl],\n"
     "  install : false,\n"
     ")\n\n"
     "libglapi_bridge = static_library(\n")
print("native mesa patch applied to", root)

# --- AHB linear fallback for EGL_NATIVE_BUFFER_ANDROID imports ---
# Mali gralloc handles on this device do not expose a layout through
# u_gralloc, so describe the AHB as a single-plane linear dma-buf using the
# AHardwareBuffer's own format and stride (same fix as diag_patch.py).
pa = root / "src/egl/drivers/dri2/platform_android.c"
s = pa.read_text()
inc = "#include <vndk/hardware_buffer.h>" + chr(10)
assert inc in s
helper = '''#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
static void pf_log(const char *fmt, ...) {
   va_list ap; va_start(ap, fmt);
   FILE *f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");
   if (f) { vfprintf(f, fmt, ap); fputc(10, f); fclose(f); }
   va_end(ap);
}
'''
s = s.replace(inc, inc + helper, 1)

old = '''   if (u_gralloc_get_buffer_basic_info(dri2_dpy->gralloc, &gr_handle,
                                       &buf_info)) {
      _eglLog(_EGL_WARNING, "android: AHardwareBuffer basic info failed");
      return NULL;
   }
'''
new = '''   if (u_gralloc_get_buffer_basic_info(dri2_dpy->gralloc, &gr_handle,
                                       &buf_info)) {
      pf_log("egl: AHB desc %ux%u fmt=0x%x stride=%u usage=0x%llx fds=%d ints=%d",
             desc.width, desc.height, desc.format, desc.stride,
             (unsigned long long)desc.usage, handle->numFds, handle->numInts);
      int fl_fourcc = -1, fl_bpp = 0;
      switch (desc.format) {
      case 1: fl_fourcc = DRM_FORMAT_ABGR8888; fl_bpp = 4; break;
      case 2: fl_fourcc = DRM_FORMAT_XBGR8888; fl_bpp = 4; break;
      case 4: fl_fourcc = DRM_FORMAT_RGB565; fl_bpp = 2; break;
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
      pf_log("egl: AHB basic info failed; linear fallback fd=%d fourcc=%d stride=%u",
             fl_fd, fl_fourcc, fl_stride);
      if (fl_fd < 0 || fl_fourcc < 0 || fl_stride == 0) {
         _eglLog(_EGL_WARNING, "android: AHardwareBuffer basic info failed");
         return NULL;
      }
      memset(&buf_info, 0, sizeof(buf_info));
      buf_info.drm_fourcc = fl_fourcc;
      buf_info.modifier = DRM_FORMAT_MOD_LINEAR;
      buf_info.num_planes = 1;
      buf_info.fds[0] = fl_fd;
      buf_info.offsets[0] = 0;
      buf_info.strides[0] = fl_stride;
   }
'''
assert old in s
s = s.replace(old, new, 1)
pa.write_text(s)
print("native AHB linear fallback applied")

# --- kbase: defer BO frees until the GPU is done with them ---
# kbase frees a BO the moment userspace unmaps it, so panfrost_bo_free waits
# for the last submission that used the BO. That wait blocks the CPU inside
# buffer deletion and reuse, which serialises CPU recording with the GPU.
# Keep those BOs on a zombie list and free them once their submission has
# completed, checked cheaply on later allocations.
pb = root / "src/gallium/drivers/panfrost/pan_bo.c"
s = pb.read_text()

old_free = '''static void
panfrost_bo_free(struct panfrost_bo *bo)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   struct pan_kmod_bo *kmod_bo = bo->kmod_bo;
   struct pan_kmod_vm *vm = bo->dev->kmod.vm;
   uint64_t gpu_va = bo->ptr.gpu;

   /* kbase frees the memory at once, not when the jobs using it are done. */
   if (pan_kmod_dev_is_kbase(bo->dev->kmod.dev))
      panfrost_bo_wait(bo, INT64_MAX, true);

   /* BO will be freed with the sparse array, but zero to indicate free */
   memset(bo, 0, sizeof(*bo));
'''

new_free = '''static void
panfrost_bo_free_now(struct panfrost_bo *bo)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   struct pan_kmod_bo *kmod_bo = bo->kmod_bo;
   struct pan_kmod_vm *vm = bo->dev->kmod.vm;
   uint64_t gpu_va = bo->ptr.gpu;

   /* BO will be freed with the sparse array, but zero to indicate free */
   memset(bo, 0, sizeof(*bo));
'''
assert old_free in s
s = s.replace(old_free, new_free, 1)

old_tail = '''   pan_kmod_bo_put(kmod_bo);
}

/* Returns true if the BO is ready, false otherwise.
'''

new_tail = '''   pan_kmod_bo_put(kmod_bo);
}

struct kbase_zombie {
   struct list_head link;
   struct panfrost_bo *bo;
};

static pthread_mutex_t kbase_zombie_lock = PTHREAD_MUTEX_INITIALIZER;
static struct list_head kbase_zombies = { .prev = &kbase_zombies, .next = &kbase_zombies };
static int kbase_zombie_count;

#define KBASE_REAP_BATCH 8

void
panfrost_bo_reap_kbase(struct panfrost_device *dev, bool wait)
{
   if (!dev->kmod.dev || !pan_kmod_dev_is_kbase(dev->kmod.dev))
      return;
   /* Fast path: no zombies queued, so allocations skip the lock. */
   if (!wait && __atomic_load_n(&kbase_zombie_count, __ATOMIC_RELAXED) == 0)
      return;

   struct list_head done;
   list_inithead(&done);
   unsigned reaped = 0;
   pthread_mutex_lock(&kbase_zombie_lock);
   list_for_each_entry_safe(struct kbase_zombie, z, &kbase_zombies, link) {
      if (!wait && reaped >= KBASE_REAP_BATCH)
         break;
      struct panfrost_bo *bo = z->bo;
      if (bo->dev != dev)
         continue;
      if (!wait && bo->gpu_access &&
          !pan_kmod_kbase_wait_seq_timeout(dev->kmod.dev, bo->kbase_seq, 0))
         continue;
      list_del(&z->link);
      list_addtail(&z->link, &done);
      __atomic_sub_fetch(&kbase_zombie_count, 1, __ATOMIC_RELAXED);
      reaped++;
   }
   pthread_mutex_unlock(&kbase_zombie_lock);

   list_for_each_entry_safe(struct kbase_zombie, z, &done, link) {
      list_del(&z->link);
      struct panfrost_bo *bo = z->bo;
      free(z);
      bo->gpu_access = 0;
      panfrost_bo_free_now(bo);
   }
}

static void
panfrost_bo_free(struct panfrost_bo *bo)
{
   if (pan_kmod_dev_is_kbase(bo->dev->kmod.dev) && bo->gpu_access) {
      if (!pan_kmod_kbase_wait_seq_timeout(bo->dev->kmod.dev, bo->kbase_seq, 0)) {
         struct kbase_zombie *z = malloc(sizeof(*z));
         if (z) {
            z->bo = bo;
            pthread_mutex_lock(&kbase_zombie_lock);
            list_addtail(&z->link, &kbase_zombies);
            __atomic_add_fetch(&kbase_zombie_count, 1, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&kbase_zombie_lock);
            return;
         }
         panfrost_bo_wait(bo, INT64_MAX, true);
      }
      bo->gpu_access = 0;
   }
   panfrost_bo_free_now(bo);
}

/* Returns true if the BO is ready, false otherwise.
'''
assert old_tail in s
s = s.replace(old_tail, new_tail, 1)

old_create = '''   struct panfrost_bo *bo;

   if (dev->debug & PAN_DBG_DUMP) {
'''
new_create = '''   struct panfrost_bo *bo;

   /* Retire BOs whose GPU work has finished before allocating more. */
   panfrost_bo_reap_kbase(dev, false);

   if (dev->debug & PAN_DBG_DUMP) {
'''
assert old_create in s
s = s.replace(old_create, new_create, 1)
pb.write_text(s)

ph = root / "src/gallium/drivers/panfrost/pan_bo.h"
s = ph.read_text()
old_decl = '''bool panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns,
'''
new_decl = '''void panfrost_bo_reap_kbase(struct panfrost_device *dev, bool wait);

bool panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns,
'''
assert old_decl in s
s = s.replace(old_decl, new_decl, 1)
ph.write_text(s)

pd = root / "src/gallium/drivers/panfrost/pan_device.c"
s = pd.read_text()
old_close = '''      panfrost_bo_cache_evict_all(dev);
      pthread_mutex_destroy(&dev->bo_cache.lock);
'''
new_close = '''      panfrost_bo_cache_evict_all(dev);
      panfrost_bo_reap_kbase(dev, true);
      pthread_mutex_destroy(&dev->bo_cache.lock);
'''
assert old_close in s
s = s.replace(old_close, new_close, 1)
pd.write_text(s)
print("native kbase BO deferred free applied")
