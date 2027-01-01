#!/usr/bin/env python3
"""Small follow-up fixes for the Mesa 27 kbase port.

Run on the Mesa tree after mesa27_kbase.patch and mesa_patch.py.
"""
import sys
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else ".")

def edit(rel, old, new):
    p = root / rel
    s = p.read_text()
    if old not in s:
        raise SystemExit(f"fixups: missing pattern in {rel}: {old[:80]!r}")
    p.write_text(s.replace(old, new, 1))

# pan_bo.h only has a forward declaration of struct panfrost_device, so the
# kbase branch of panfrost_bo_wait cannot live in the header. Move the whole
# function to pan_bo.c.
edit("src/gallium/drivers/panfrost/pan_bo.h",
     """static inline bool
panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns, bool wait_readers)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   if (pan_kmod_dev_is_kbase(bo->dev->kmod.dev)) {
      if (!bo->gpu_access)
         return true;
      if (!wait_readers && !(bo->gpu_access & (1u << 1)))
         return true;
      const int64_t now = os_time_get_nano();
      const int64_t abs = timeout_ns >= INT64_MAX - now ? INT64_MAX : now + timeout_ns;
      if (!pan_kmod_kbase_wait_seq_timeout(bo->dev->kmod.dev, bo->kbase_seq, abs))
         return false;
      bo->gpu_access = 0;
      return true;
   }

   return pan_kmod_bo_wait(bo->kmod_bo, timeout_ns, !wait_readers);
}""",
     "bool panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns, bool wait_readers);")

edit("src/gallium/drivers/panfrost/pan_bo.c",
     '#include "util/u_math.h"\n',
     '''#include "util/u_math.h"

bool
panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns, bool wait_readers)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   if (pan_kmod_dev_is_kbase(bo->dev->kmod.dev)) {
      if (!bo->gpu_access)
         return true;
      if (!wait_readers && !(bo->gpu_access & (1u << 1)))
         return true;
      const int64_t now = os_time_get_nano();
      const int64_t abs = timeout_ns >= INT64_MAX - now ? INT64_MAX : now + timeout_ns;
      if (!pan_kmod_kbase_wait_seq_timeout(bo->dev->kmod.dev, bo->kbase_seq, abs))
         return false;
      bo->gpu_access = 0;
      return true;
   }

   return pan_kmod_bo_wait(bo->kmod_bo, timeout_ns, !wait_readers);
}
''')

# Mesa 27 refuses desktop OpenGL in EGL on Android builds. The native bridge
# needs EGL_OPENGL_API and EGL_OPENGL_BIT, so allow it again.
edit("src/egl/main/eglcurrent.h",
     """#if HAVE_OPENGL && !defined(HAVE_ANDROID_PLATFORM)
   /* OpenGL is not a valid/supported API on Android */
   if (api == EGL_OPENGL_API)
      return true;
#endif""",
     """#if HAVE_OPENGL
   if (api == EGL_OPENGL_API)
      return true;
#endif""")

# MESA_LOG_FILE is opened with "w" by Mesa, which would erase lines the bridge
# already wrote. Append instead so both go into the same debug file.
logc = root / "src/util/log.c"
if logc.exists():
    t = logc.read_text()
    old = ('const char *log_file = os_get_option("MESA_LOG_FILE");\n'
           '         if (log_file)\n'
           '            fp = fopen(log_file, "w");')
    if old in t:
        logc.write_text(t.replace(old, old.replace('fopen(log_file, "w")', 'fopen(log_file, "a")'), 1))
        print("fixups: log.c appends to MESA_LOG_FILE")
    else:
        print("fixups: log.c pattern not found, skip append fix")

# Increase the number of batch slots. This reduces "Flushing batch due to
# seqnum overflow" on scenes that use many render targets.
edit("src/gallium/drivers/panfrost/pan_context.h",
     "#define PAN_MAX_BATCHES        32",
     "#define PAN_MAX_BATCHES        64")

# Convert streaming AFBC textures to linear after fewer full overwrites.
# This reduces repeated AFBC write staging blits on heavy scenes.
edit("src/gallium/drivers/panfrost/pan_resource.h",
     "#define LAYOUT_CONVERT_THRESHOLD 8",
     "#define LAYOUT_CONVERT_THRESHOLD 2")

# Enable Mesa glthread on Panfrost: report thread-safe unsynchronized maps.
edit("src/gallium/drivers/panfrost/pan_screen.c",
     "   /* We hard-code this value as it is dictated by driver uAPI */\n"
     "   caps->max_label_length = 4096;\n",
     "   /* We hard-code this value as it is dictated by driver uAPI */\n"
     "   caps->max_label_length = 4096;\n"
     "   /* Let Mesa run glthread; maps are made safe in pan_resource.c. */\n"
     "   if (!getenv(\"PAN_NO_GLTHREAD\")) {\n"
     "      caps->map_unsynchronized_thread_safe = true;\n"
     "      caps->allow_mapped_buffers_during_execution = true;\n"
     "   }\n")

# Make unsynchronized buffer maps thread-safe for glthread.
edit("src/gallium/drivers/panfrost/pan_resource.c",
     "   struct panfrost_transfer *transfer = rzalloc(pctx, struct panfrost_transfer);\n",
     "   struct panfrost_transfer *transfer = rzalloc(\n"
     "      usage & PIPE_MAP_THREAD_SAFE ? NULL : pctx, struct panfrost_transfer);\n")


# --- 0004: avoid label/madvise ioctls on BO cache reuse ---
edit("src/gallium/drivers/panfrost/pan_bo.h",
     "   time_t last_used;\n\n   /* Atomic reference count */\n   int32_t refcnt;",
     "   time_t last_used;\n\n   /* Whether the BO has been marked DONTNEED for the kernel shrinker while\n    * sitting in the BO cache. */\n   bool evictable;\n\n   /* Atomic reference count */\n   int32_t refcnt;")

edit("src/gallium/drivers/panfrost/pan_device.h",
     "      struct list_head buckets[NR_BO_CACHE_BUCKETS];\n   } bo_cache;",
     "      struct list_head buckets[NR_BO_CACHE_BUCKETS];\n\n      /* Second in which cached BOs were last marked evictable. */\n      time_t evictable_pass;\n   } bo_cache;")

edit("src/gallium/drivers/panfrost/pan_bo.c",
     "      if (!pan_kmod_bo_make_unevictable(entry->kmod_bo)) {\n         panfrost_bo_free(entry);\n         continue;\n      }\n      /* Let's go! */\n      bo = entry;",
     "      if (entry->evictable &&\n          !pan_kmod_bo_make_unevictable(entry->kmod_bo)) {\n         panfrost_bo_free(entry);\n         continue;\n      }\n      entry->evictable = false;\n      /* Let's go! */\n      bo = entry;")

edit("src/gallium/drivers/panfrost/pan_bo.c",
     "      list_del(&entry->bucket_link);\n      list_del(&entry->lru_link);\n      panfrost_bo_free(entry);\n   }\n}",
     "      list_del(&entry->bucket_link);\n      list_del(&entry->lru_link);\n      panfrost_bo_free(entry);\n   }\n\n   /* Most BOs come back out of the cache within a frame, so they are only\n    * handed to the kernel shrinker once they have sat in the cache for a\n    * second. That saves two madvise ioctls per reuse; the pass runs at most\n    * once per second.\n    */\n   if (dev->bo_cache.evictable_pass == time.tv_sec)\n      return;\n\n   dev->bo_cache.evictable_pass = time.tv_sec;\n   list_for_each_entry(struct panfrost_bo, entry, &dev->bo_cache.lru,\n                       lru_link) {\n      if (time.tv_sec - entry->last_used < 1)\n         break;\n\n      if (!entry->evictable) {\n         pan_kmod_bo_make_evictable(entry->kmod_bo);\n         entry->evictable = true;\n      }\n   }\n}")

edit("src/gallium/drivers/panfrost/pan_bo.c",
     "   pan_kmod_bo_make_evictable(bo->kmod_bo);\n\n   /* Add us to the bucket */",
     "   /* Add us to the bucket */")

edit("src/gallium/drivers/panfrost/pan_bo.c",
     "   /* Update the label to help debug BO cache memory usage issues */\n   panfrost_bo_set_label(bo, \"Unused (BO cache)\");",
     "   /* Update the label to help debug BO cache memory usage issues. The\n    * kernel copy is left alone: a BO can go through the cache hundreds of\n    * times/per frame, and each kernel label is an ioctl.\n    */\n   panfrost_bo_replace_label(bo, \"Unused (BO cache)\", false);")

old_create = ("   bo = panfrost_bo_cache_fetch(dev, size, flags, label, true);\n"
              "   if (!bo)\n"
              "      bo = panfrost_bo_alloc(dev, size, flags, label);\n"
              "   if (!bo)\n"
              "      bo = panfrost_bo_cache_fetch(dev, size, flags, label, false);\n"
              "   if (!bo) {\n"
              "      panfrost_bo_cache_evict_all(dev);\n"
              "      bo = panfrost_bo_alloc(dev, size, flags, label);\n"
              "   }")
new_create = ("   bool fresh = false;\n"
              "   bo = panfrost_bo_cache_fetch(dev, size, flags, label, true);\n"
              "   if (!bo)\n"
              "      fresh = (bo = panfrost_bo_alloc(dev, size, flags, label)) != NULL;\n"
              "   if (!bo)\n"
              "      bo = panfrost_bo_cache_fetch(dev, size, flags, label, false);\n"
              "   if (!bo) {\n"
              "      panfrost_bo_cache_evict_all(dev);\n"
              "      fresh = (bo = panfrost_bo_alloc(dev, size, flags, label)) != NULL;\n"
              "   }")
edit("src/gallium/drivers/panfrost/pan_bo.c", old_create, new_create)

edit("src/gallium/drivers/panfrost/pan_bo.c",
     "   panfrost_bo_set_label(bo, label);",
     "   /* The kernel label is set when the BO is created; a BO reused from the\n    * cache only gets the new label in userspace.\n    */\n   panfrost_bo_replace_label(bo, label, fresh);")

# --- 0012: share batches between sRGB and linear views ---
edit("src/gallium/drivers/panfrost/pan_cmdstream.c",
     "      enum pipe_format format = batch->key.cbufs[i].format;",
     "      enum pipe_format format = batch->ctx->pipe_framebuffer.cbufs[i].format;")

edit("src/gallium/drivers/panfrost/pan_cmdstream.c",
     "      enum pipe_format format = batch->key.cbufs[rt].format;",
     "      enum pipe_format format = batch->ctx->pipe_framebuffer.cbufs[rt].format;")

edit("src/gallium/drivers/panfrost/pan_context.c",
     "   enum pipe_format fmt = surf->format;",
     "   enum pipe_format fmt = ctx->pipe_framebuffer.cbufs[rti].format;")

helper = """/* sRGB and linear views of a blendable format share the tile buffer layout,
 * and the per-draw blend descriptor selects the conversion, so draws through
 * either view can share a batch. Bifrost only: verified there. */
static bool
panfrost_fb_compatible(struct panfrost_context *ctx,
                       const struct pipe_framebuffer_state *key,
                       const struct pipe_framebuffer_state *fb)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   if (dev->arch < 6 || dev->arch > 7 || key->nr_cbufs != fb->nr_cbufs)
      return util_framebuffer_state_equal(key, fb);

   struct pipe_framebuffer_state tmp = *fb;

   for (unsigned i = 0; i < tmp.nr_cbufs; i++) {
      enum pipe_format a = key->cbufs[i].format, b = tmp.cbufs[i].format;

      if (a != b && tmp.cbufs[i].texture &&
          tmp.cbufs[i].texture == key->cbufs[i].texture &&
          !tmp.cbufs[i].nr_samples &&
          util_format_linear(a) == util_format_linear(b) &&
          dev->blendable_formats[a].internal &&
          dev->blendable_formats[a].internal ==
             dev->blendable_formats[b].internal)
         tmp.cbufs[i].format = a;
   }

   return util_framebuffer_state_equal(key, &tmp);
}

"""
edit("src/gallium/drivers/panfrost/pan_job.c",
     "static struct panfrost_batch *\nfind_best_render_batch(struct panfrost_context *ctx)",
     helper + "static struct panfrost_batch *\nfind_best_render_batch(struct panfrost_context *ctx)")

edit("src/gallium/drivers/panfrost/pan_job.c",
     "          util_framebuffer_state_equal(&ctx->batches.slots[i].key,\n                                       &ctx->pipe_framebuffer)) {",
     "          panfrost_fb_compatible(ctx, &ctx->batches.slots[i].key,\n                                 &ctx->pipe_framebuffer)) {")

edit("src/gallium/drivers/panfrost/pan_job.c",
     "      assert(util_framebuffer_state_equal(&batch->key,\n                                          &ctx->pipe_framebuffer));",
     "      assert(panfrost_fb_compatible(ctx, &batch->key, &ctx->pipe_framebuffer));")

print("mesa27 fixups applied to", root)
