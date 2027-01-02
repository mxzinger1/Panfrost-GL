#!/bin/sh
# Build Panfrost and EGL/OpenGL ES for Android (arm64, API 31) into build-android/stripped/.
#
# usage: ./build.sh [path-to-android-ndk]
#   The NDK can also come from ANDROID_NDK_HOME or ANDROID_NDK_ROOT. Linux only (WSL works): the
#   first stage builds host tools that need LLVM.
#   BUILD_DIR overrides the Android build directory (default: build-android).
#
# Two stages:
#   1. build-host: mesa_clc, vtn_bindgen2 and panfrost_compile, native, from this tree. They
#      compile the driver's OpenCL helper kernels (libpan, poly), so they have to be built from
#      the same compiler sources as the driver.
#   2. build-android: libEGL_mesa.so, libGLESv2_mesa.so and libgallium_dri.so, cross-compiled with
#      the NDK, using those tools.
#
# Requires: meson, ninja, python3 (mako, packaging, pyyaml), pkg-config, flex, bison, and for
# stage 1 LLVM with clang, libclc and the SPIR-V LLVM translator of one major version (Ubuntu:
# llvm-dev libclang-dev libclc-XX-dev libllvmspirvlib-XX-dev clang).
set -eu

cd "$(dirname "$0")"

# Follow-up fixes for the Mesa 27 kbase port, applied after mesa_patch.py.
for fixup in ../mesa27_fixups.py ../mesa27/mesa27_fixups.py; do
   if [ -f "$fixup" ]; then
      python3 "$fixup" .
      break
   fi
done

if [ -f ../mesa27/mesa27_extra.py ]; then
   python3 ../mesa27/mesa27_extra.py .
fi

# Fold whole MSAA resolves into the batch write-back (Bifrost v7).
RESOLVE_PATCH="../mesa27/0013-panfrost-fold-whole-MSAA-resolves-into-the-batch-write-back.patch.gz"
if [ -f "$RESOLVE_PATCH" ]; then
   gzip -dc "$RESOLVE_PATCH" | git apply
fi

if [ -f ../mesa27/mesa27_g52.py ]; then
   python3 ../mesa27/mesa27_g52.py .
fi

NDK="${1:-${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}}"
if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
   echo "error: pass the Android NDK path or set ANDROID_NDK_HOME" >&2
   exit 1
fi

case "$(uname -s)" in
   Linux*) HOST=linux-x86_64 ;;
   *) echo "error: build on Linux (or WSL); stage 1 needs LLVM" >&2; exit 1 ;;
esac

BIN="$NDK/toolchains/llvm/prebuilt/$HOST/bin"
if [ ! -x "$BIN/aarch64-linux-android31-clang" ]; then
   echo "error: no API 31 arm64 compiler in $BIN" >&2
   exit 1
fi

for tool in meson ninja python3 pkg-config flex bison; do
   if ! command -v "$tool" >/dev/null 2>&1; then
      echo "error: $tool not found in PATH" >&2
      exit 1
   fi
done

# Kraid is Mesa's shader compiler for Valhall v9 and newer (Mali-G57).
# It is the default on those GPUs when Mesa is built with panfrost-rust=true.
# Enable it when Rust, bindgen and the Android arm64 Rust target are ready.
export PATH="$HOME/.cargo/bin:$PATH"
export LIBCLANG_PATH="${LIBCLANG_PATH:-/usr/lib/llvm-18/lib}"
PAN_RUST=false
if command -v rustc >/dev/null 2>&1 && command -v cargo >/dev/null 2>&1; then
   RUST_VER=$(rustc --version | cut -d' ' -f2)
   if [ "$(printf '%s\n' 1.85 "$RUST_VER" | sort -V | head -n1)" != "1.85" ] && command -v rustup >/dev/null 2>&1; then
      rustup update stable >/dev/null 2>&1 || true
   fi
   if command -v rustup >/dev/null 2>&1; then
      rustup target add aarch64-linux-android >/dev/null 2>&1 || true
   fi
   if ! command -v bindgen >/dev/null 2>&1; then
      cargo install --locked bindgen-cli --version 0.71.1 >/dev/null 2>&1 || true
   fi
   RUSTLIB=$(rustc --print target-libdir --target aarch64-linux-android 2>/dev/null || true)
   if command -v bindgen >/dev/null 2>&1 && ls "$RUSTLIB"/libstd-*.rlib >/dev/null 2>&1; then
      PAN_RUST=true
   fi
fi
echo "Kraid (panfrost-rust): $PAN_RUST"

# --- stage 1: host tools ----------------------------------------------------------------------
HOSTB=build-host
if [ ! -f "$HOSTB/build.ninja" ]; then
   meson setup "$HOSTB" \
      -Dbuildtype=debugoptimized \
      -Dmesa-clc=enabled -Dprecomp-compiler=enabled \
      -Dgallium-drivers=panfrost -Dvulkan-drivers= -Dplatforms= -Dllvm=enabled \
      -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled -Dgbm=disabled \
      -Dtools= -Dvideo-codecs= \
      -Dpanfrost-rust=false \
      -Dallow-fallback-for=libdrm --force-fallback-for=libdrm,expat,zlib \
      -Dlibdrm:default_library=static
fi
ninja -C "$HOSTB" src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 \
   src/panfrost/clc/panfrost_compile
mkdir -p "$HOSTB/bin"
cp "$HOSTB/src/compiler/clc/mesa_clc" "$HOSTB/src/compiler/spirv/vtn_bindgen2" \
   "$HOSTB/src/panfrost/clc/panfrost_compile" "$HOSTB/bin/"
PATH="$PWD/$HOSTB/bin:$PATH"
export PATH

# --- stage 2: the driver ----------------------------------------------------------------------
BUILD="${BUILD_DIR:-build-android}"
mkdir -p "$BUILD" "$BUILD/pkgconfig-empty"

cat > "$BUILD/cross.ini" <<EOF
[binaries]
c = '$BIN/aarch64-linux-android31-clang'
cpp = '$BIN/aarch64-linux-android31-clang++'
ar = '$BIN/llvm-ar'
strip = '$BIN/llvm-strip'
pkg-config = 'pkg-config'
rust = ['rustc', '--target', 'aarch64-linux-android']

[properties]
# Keep the host's .pc files out of the cross build.
pkg_config_libdir = ['$PWD/$BUILD/pkgconfig-empty']
cpp_link_args = ['-static-libstdc++']
bindgen_clang_arguments = ['-target', 'aarch64-linux-android31', '--sysroot', '$NDK/toolchains/llvm/prebuilt/$HOST/sysroot']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

if [ ! -f "$BUILD/build.ninja" ]; then
   meson setup "$BUILD" --cross-file "$BUILD/cross.ini" \
      -Dbuildtype=debugoptimized -Db_ndebug=true \
      -Dplatforms=android -Dplatform-sdk-version=31 -Dandroid-stub=true -Dandroid-strict=false \
      -Dandroid-libbacktrace=disabled \
      -Dgallium-drivers=panfrost -Dvulkan-drivers= -Dvulkan-layers= -Dtools= -Dvideo-codecs= \
      -Degl=enabled -Dopengl=true -Dgles1=disabled -Dgles2=enabled -Dglx=disabled -Dgbm=disabled \
      -Degl-lib-suffix=_mesa -Dgles-lib-suffix=_mesa \
      -Dmesa-clc=system -Dprecomp-compiler=system \
      -Dllvm=disabled -Dzstd=disabled -Dlmsensors=disabled -Dperfetto=false \
      -Dpanfrost-rust=false \
      -Dallow-fallback-for=libdrm,perfetto --force-fallback-for=expat,libdrm,zlib \
      -Dlibdrm:default_library=static -Dexpat:default_library=static -Dzlib:default_library=static
fi

if [ "$PAN_RUST" = true ]; then
   meson configure "$BUILD" -Dpanfrost-rust=true
fi

LIBS="src/egl/libEGL_mesa.so src/gallium/targets/dri/libgallium_dri.so
      src/mesa/glapi/es2api/libGLESv2_mesa.so"
# shellcheck disable=SC2086
ninja -C "$BUILD" $LIBS

mkdir -p "$BUILD/stripped" dist
for lib in $LIBS; do
   "$BIN/llvm-strip" -o "$BUILD/stripped/$(basename "$lib")" "$BUILD/$lib"
done
