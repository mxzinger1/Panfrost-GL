#!/usr/bin/env python3
"""Extra Mesa 27 build patch for the native desktop GL bridge (no Malidio translator)."""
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
# Redirect the Mesa port pf_log() helpers: with PAN_MESA_DEBUG set, write to
# /storage/emulated/0/Winlator/Pan_Debug.txt instead of panfrost_bridge.log.
OLD_OPEN = '   FILE *f = fopen("/storage/emulated/0/winlator/panfrost_bridge.log", "a");\n'
NEW_OPEN = (
    '   const char *dbg = getenv("PAN_MESA_DEBUG");\n'
    '   FILE *f = fopen((dbg && dbg[0]) ? "/storage/emulated/0/Winlator/Pan_Debug.txt" : '
    '"/storage/emulated/0/winlator/panfrost_bridge.log", "a");\n'
)
for rel in ("src/egl/drivers/dri2/platform_android.c",
            "src/panfrost/lib/kmod/kbase_kmod.c",
            "src/gallium/drivers/panfrost/pan_device.c"):
    p = root / rel
    s = p.read_text()
    if OLD_OPEN not in s:
        raise SystemExit(f"missing pf_log fopen in {rel}")
    if "#include <stdlib.h>" not in s:
        s = s.replace("static void pf_log(const char *fmt, ...)",
                      "#include <stdlib.h>\nstatic void pf_log(const char *fmt, ...)", 1)
    s = s.replace(OLD_OPEN, NEW_OPEN, 1)
    p.write_text(s)

print("native mesa 27 patch applied to", root)
