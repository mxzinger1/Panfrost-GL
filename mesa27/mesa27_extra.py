#!/usr/bin/env python3
"""Extra performance fixups for the Mesa 27 kbase build.

Run on the Mesa tree after mesa27_fixups.py.
"""
import sys
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else ".")


def edit(rel, old, new):
    p = root / rel
    s = p.read_text()
    if old not in s:
        raise SystemExit(f"extra fixups: missing pattern in {rel}: {old[:80]!r}")
    p.write_text(s.replace(old, new, 1))


# Raise the limits again for long frames with many render targets.
edit("src/gallium/drivers/panfrost/pan_context.h",
     "#define PAN_MAX_BATCHES        64",
     "#define PAN_MAX_BATCHES        128")

# Streaming CPU-written textures go linear after the first full overwrite.
edit("src/gallium/drivers/panfrost/pan_resource.h",
     "#define LAYOUT_CONVERT_THRESHOLD 2",
     "#define LAYOUT_CONVERT_THRESHOLD 1")

# --- scan draw indices from a CPU-cached copy ---
# Panfrost maps buffers write-combined. Reading indices one at a time from the
# mapping is slow on the CPU. Copy the draw's2–æF–6W2v—F‚öæRÖVÖ7’–çFð¢266†VBÖVÖ÷'’ÂF†Vâ66âF†R6÷’â6ÖR&W7VÇBÂ×V6‚ÆW725RF–ÖRà¦VF—B‚'7&2övÆÆ—VÒöG&—fW'2÷æg&÷7B÷åö†VÇW'2æ2"À¢"ò¢vWG2ubFG&W72f÷"F†R76ö6–FVB–æFW‚'VffW"âöæÇ’vW&çFVVBFò&R"À¢rrrò¢F†R&÷VæG2öbG&rs indices. Panfrost maps buffers write-combined, so
 * reading them one index at a time from the mapping (u_vbuf_get_minmax_index)
 * is slow on the CPU: a whole draw's worth is copied out with one memcpy, its
 * wide loads, into cached memory, and scanned there. */
static void
panfrost_minmax_index(struct pipe_context *pctx,
                      const struct pipe_draw_info *info,
                      const struct pipe_draw_start_count_bias *draw,
                      unsigned *min_index, unsigned *max_index)
{
   static __thread void *copy;
   static __thread size_t copy_size;
   size_t size = (size_t)draw->count * info->index_size;

   if (info->has_user_indices || size == 0) {
      u_vbuf_get_minmax_index(pctx, info, draw, min_index, max_index);
      return;
   }
   if (size > copy_size) {
      void *grown = realloc(copy, size);
      if (!grown) {
         u_vbuf_get_minmax_index(pctx, info, draw, min_index, max_index);
         return;
      }
      copy = grown;
      copy_size = size;
   }

   struct pipe_transfer *transfer = NULL;
   const void *indices = pipe_buffer_map_range(
      pctx, info->index.resource, draw->start * info->index_size, size,
      PIPE_MAP_READ, &transfer);
   memcpy(copy, indices, size);
   pipe_buffer_unmap(pctx, transfer);

   struct pipe_draw_info user = *info;
   user.has_user_indices = true;
   user.index.user = copy;
   struct pipe_draw_start_count_bias start = *draw;
   start.start = 0;
   u_vbuf_get_minmax_index(pctx, &user, &start, min_index, max_index);
}

/* Gets a GPU address for the associated index buffer. Only gauranteed to be''')

edit("src/gallium/drivers/panfrost/pan_helpers.c",
     "      u_vbuf_get_minmax_index(&ctx->base, info, draw, min_index, max_index);",
     "      panfrost_minmax_index(&ctx->base, info, draw, min_index, max_index);")

# --- checksum only buffers shown on screen ---
# Transaction elimination (CRC) only pays off where tiles stay the same between
# frames. Offscreen targets that are redrawn every frame only pay for the
# checksums. PAN_CRC_ALL=1 restores checksumming for every render target.
edit("src/gallium/drivers/panfrost/pan_resource.c",
     "#include <fcntl.h>\n#include <xf86drm.h>\n",
     "#include <fcntl.h>\n#include <stdlib.h>\n#include <xf86drm.h>\n")

edit("src/gallium/drivers/panfrost/pan_resource.c",
     "   return pres->base.bind & PIPE_BIND_RENDER_TARGET && panfrost_is_2d(pres) &&\n"
     "          bytes_per_pixel <= bytes_per_pixel_max &&\n"
     "          !(dev->debug & PAN_DBG_NO_CRC);",
     "   /* CRC only pays off on buffers shown on screen; offscreen targets are\n"
     "    * redrawn every frame. PAN_CRC_ALL=1 checksums every target again. */\n"
     "   static int crc_all = -1;\n"
     "   if (crc_all < 0)\n"
     "      crc_all = getenv(\"PAN_CRC_ALL\") != NULL;\n\n"
     "   bool shown = pres->base.bind & (PIPE_BIND_SCANOUT |\n"
     "                                   PIPE_BIND_DISPLAY_TARGET |\n"
     "                                   PIPE_BIND_SHARED);\n\n"
     "   return pres->base.bind & PIPE_BIND_RENDER_TARGET && panfrost_is_2d(pres) &&\n"
     "          bytes_per_pixel <= bytes_per_pixel_max &&\n"
     "          !(dev->debug & PAN_DBG_NO_CRC) && (shown || crc_all);")

print("extra fixups applied to", root)
