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

print("mesa27 fixups applied to", root)
