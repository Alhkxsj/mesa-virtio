#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# One-click build & multi-distro packaging script for virtio-kbase Guest Mesa
# (PanVK Mali virtio-kbase Vulkan ICD + native Gallium Panfrost OpenGL 4.6 + Zink fallback).
#
# Uses two separate Meson builds (PanVK + LLVM-free Gallium Panfrost/Zink) so runtime
# shared objects have zero libLLVM / libdisplay-info SONAME lock-in across distros.
#
# Usage:
#   ./build-guest.sh                     # Build Vulkan + Zink and package all formats into dist/
#   ./build-guest.sh --build-only        # Compile only (into build-guest/)
#   ./build-guest.sh --deb               # Build + Debian/Ubuntu .deb
#   ./build-guest.sh --arch              # Build + Arch Linux .pkg.tar.zst
#   ./build-guest.sh --tarball           # Build + generic glibc tarball with install.sh
#   ./build-guest.sh --alpine            # Build + Alpine APKBUILD source bundle (or abuild on Alpine)
#   ./build-guest.sh --all               # Build + all distro packages (default)
#   ./build-guest.sh --vulkan-only       # Build PanVK Vulkan ICD only (skip Zink/EGL/GLX)
#   ./build-guest.sh --clean             # Clean build-guest/ before building
#   ./build-guest.sh --out DIR           # Output directory (default: ./dist)
#   ./build-guest.sh -j N                # Parallel jobs
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
MESA_VER="$(tr -d '[:space:]' < "$SCRIPT_DIR/VERSION" 2>/dev/null || echo "26.3.0-devel")"
PKG_VER="${VIRTIO_KBASE_PKG_VER:-${MESA_VER//-/.}.$(git -C "$SCRIPT_DIR" rev-parse --short HEAD 2>/dev/null || echo dev)}"
BUILD_DIR="${MESA_GUEST_BUILD_DIR:-$SCRIPT_DIR/build-guest}"
OUT_DIR="$SCRIPT_DIR/dist"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
CLEAN=0
VULKAN_ONLY=0
DO_DEB=0
DO_ARCH=0
DO_TARBALL=0
DO_ALPINE=0
BUILD_ONLY=0
ANY_PKG=0

while (($#)); do
  case "$1" in
    --build-only)  BUILD_ONLY=1 ;;
    --deb)         DO_DEB=1; ANY_PKG=1 ;;
    --arch)        DO_ARCH=1; ANY_PKG=1 ;;
    --tarball)     DO_TARBALL=1; ANY_PKG=1 ;;
    --alpine)      DO_ALPINE=1; ANY_PKG=1 ;;
    --all)         DO_DEB=1; DO_ARCH=1; DO_TARBALL=1; DO_ALPINE=1; ANY_PKG=1 ;;
    --vulkan-only) VULKAN_ONLY=1 ;;
    --clean)       CLEAN=1 ;;
    --out)         OUT_DIR="${2:?missing path}"; shift ;;
    -j|--jobs)     JOBS="${2:?missing count}"; shift ;;
    -j[0-9]*)      JOBS="${1#-j}" ;;
    -h|--help)
      sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done

if [[ "$BUILD_ONLY" == 0 && "$ANY_PKG" == 0 ]]; then
  DO_DEB=1; DO_ARCH=1; DO_TARBALL=1; DO_ALPINE=1
fi

ARCH="$(uname -m)"
if [[ "$ARCH" != "aarch64" && "$ARCH" != "arm64" ]]; then
  echo "Warning: building on $ARCH (expected aarch64 native or container)." >&2
fi

PANVK_BUILD="$BUILD_DIR/panvk"
GL_BUILD="$BUILD_DIR/gl"
GL_PREFIX="/opt/virtio-kbase/gl"

if [[ "$CLEAN" == 1 ]]; then
  rm -rf "$BUILD_DIR"
fi

# Pass 1: PanVK Mali virtio-kbase Vulkan ICD (uses mesa-clc at build time only; zero runtime LLVM)
if [[ ! -f "$PANVK_BUILD/build.ninja" ]]; then
  meson setup "$PANVK_BUILD" "$SCRIPT_DIR" \
    --buildtype=release \
    --prefix=/opt/virtio-kbase \
    --libdir=lib \
    -Dvulkan-drivers=panfrost \
    -Dpanfrost-kmds=kbase \
    -Dpanfrost-virtio=true \
    -Dgallium-drivers= \
    -Degl=disabled \
    -Dglx=disabled \
    -Dgbm=disabled \
    -Dopengl=false \
    -Ddisplay-info=disabled \
    -Dplatforms=wayland,x11 \
    -Dbuild-tests=false \
    -Dwrap_mode=nodownload
fi
ninja -C "$PANVK_BUILD" -j"$JOBS" \
  src/panfrost/vulkan/libvulkan_panfrost.so \
  src/compiler/clc/mesa_clc \
  src/compiler/spirv/vtn_bindgen2 \
  src/panfrost/clc/panfrost_compile

# Pass 2: Native Gallium Panfrost (OpenGL 4.6 / GLES 3.2 on Valhall virtio-kbase CSF)
# + optional Zink fallback (EGL/GLX/GBM), reusing Pass 1 precomp tools with -Dllvm=disabled
# for zero libLLVM runtime dependency across distros.
if [[ "$VULKAN_ONLY" == 0 ]]; then
  CLC_TOOLS_PATH="$PANVK_BUILD/src/compiler/clc:$PANVK_BUILD/src/compiler/spirv:$PANVK_BUILD/src/panfrost/clc"
  if [[ ! -f "$GL_BUILD/build.ninja" ]]; then
    PATH="$CLC_TOOLS_PATH:$PATH" meson setup "$GL_BUILD" "$SCRIPT_DIR" \
      --buildtype=release \
      --prefix="$GL_PREFIX" \
      --libdir=lib \
      -Dvulkan-drivers= \
      -Dgallium-drivers=panfrost,zink \
      -Dpanfrost-kmds=kbase \
      -Dpanfrost-virtio=true \
      -Dmesa-clc=system \
      -Dprecomp-compiler=system \
      -Dllvm=disabled \
      -Ddraw-use-llvm=false \
      -Degl=enabled \
      -Dglx=dri \
      -Dgbm=enabled \
      -Dglvnd=enabled \
      -Dopengl=true \
      -Dgles2=enabled \
      -Ddisplay-info=disabled \
      -Dplatforms=wayland,x11 \
      -Dbuild-tests=false \
      -Dwrap_mode=nodownload
  fi
  PATH="$CLC_TOOLS_PATH:$PATH" ninja -C "$GL_BUILD" -j"$JOBS"
fi

if [[ "$BUILD_ONLY" == 1 ]]; then
  echo "Build complete: $BUILD_DIR"
  exit 0
fi

# Stage unified runtime filesystem tree (distro-neutral layout under /opt/virtio-kbase + /etc)
STAGE="$BUILD_DIR/stage-root"
rm -rf "$STAGE"
mkdir -p "$STAGE/opt/virtio-kbase/lib" \
         "$STAGE/etc/vulkan/icd.d" \
         "$STAGE/etc/systemd/user-environment-generators" \
         "$STAGE/etc/profile.d" \
         "$OUT_DIR"

install -m 0755 "$PANVK_BUILD/src/panfrost/vulkan/libvulkan_panfrost.so" \
  "$STAGE/opt/virtio-kbase/lib/libvulkan_panfrost.so"

cat > "$STAGE/etc/vulkan/icd.d/panfrost_icd.aarch64.json" <<'EOF'
{
    "ICD": {
        "api_version": "1.4.341",
        "library_path": "/opt/virtio-kbase/lib/libvulkan_panfrost.so"
    },
    "file_format_version": "1.0.0"
}
EOF

if [[ "$VULKAN_ONLY" == 0 ]]; then
  DESTDIR="$STAGE" meson install -C "$GL_BUILD" --no-rebuild
  rm -rf "$STAGE$GL_PREFIX/include" "$STAGE$GL_PREFIX/lib/pkgconfig" "$STAGE$GL_PREFIX/share/vulkan"
  ln -sfn gl "$STAGE/opt/virtio-kbase/zink"
  EGL_JSON="$STAGE$GL_PREFIX/share/glvnd/egl_vendor.d/50_mesa.json"
  if [[ -f "$EGL_JSON" ]]; then
    cat > "$EGL_JSON" <<'EOF'
{
    "file_format_version" : "1.0.0",
    "ICD" : {
        "library_path" : "/opt/virtio-kbase/gl/lib/libEGL_mesa.so.0"
    }
}
EOF
  fi
fi

# Verify no version-locked libLLVM or libdisplay-info runtime dependencies leaked in
if command -v readelf >/dev/null 2>&1; then
  while IFS= read -r -d '' so; do
    if readelf -d "$so" 2>/dev/null | grep -qE 'NEEDED.*(libLLVM|libdisplay-info)'; then
      echo "ERROR: $so has forbidden distro-locked NEEDED:" >&2
      readelf -d "$so" | grep -E 'NEEDED.*(libLLVM|libdisplay-info)' >&2
      exit 1
    fi
  done < <(find "$STAGE/opt/virtio-kbase" -type f \( -name '*.so' -o -name '*.so.*' \) -print0)
fi

# Auto-detect script shared by systemd user sessions and POSIX login shells.
# Only activates when PCI 1af4:1050 has BAR4 >= 64 MiB (virtio-gpu-kbase);
# leaves VirGL / software rendering untouched.
# Defaults to native Gallium Panfrost OpenGL 4.6 (auto-probed via VIRTGPU_DRM_CONTEXT_KBASE);
# set MESA_LOADER_DRIVER_OVERRIDE=zink to force Zink fallback.
cat > "$STAGE/etc/systemd/user-environment-generators/10-virtio-kbase.sh" <<'EOF'
#!/bin/sh
# Auto-enable Mali virtio-kbase PanVK + native Panfrost OpenGL 4.6 when PCI 1af4:1050 BAR4 >= 64 MiB.
IS_KBASE=0
for d in /sys/bus/pci/devices/*; do
  [ -r "$d/vendor" ] || continue
  [ "$(cat "$d/vendor")" = "0x1af4" ] || continue
  [ "$(cat "$d/device")" = "0x1050" ] || continue
  bar4=$(sed -n '5p' "$d/resource" 2>/dev/null || true)
  set -- $bar4
  if [ -n "${1:-}" ] && [ -n "${2:-}" ]; then
    size=$(( ($2 - $1) + 1 ))
    if [ "$size" -ge 67108864 ]; then
      IS_KBASE=1
      break
    fi
  fi
done

if [ "$IS_KBASE" = "1" ]; then
  echo "VK_ICD_FILENAMES=/etc/vulkan/icd.d/panfrost_icd.aarch64.json"
  CACHE_DIR="/tmp/mesa-shader-cache-$(id -u)"
  mkdir -p "$CACHE_DIR" 2>/dev/null || true
  echo "MESA_SHADER_CACHE_DIR=$CACHE_DIR"
  echo "ZINK_DESCRIPTORS=lazy"
  if [ -d /opt/virtio-kbase/gl/lib ]; then
    GLIB=/opt/virtio-kbase/gl/lib
    echo "LD_LIBRARY_PATH=${GLIB}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    echo "LIBGL_DRIVERS_PATH=$GLIB/dri"
    echo "GBM_BACKENDS_PATH=$GLIB/gbm"
    if [ -f /opt/virtio-kbase/gl/share/glvnd/egl_vendor.d/50_mesa.json ]; then
      echo "__EGL_VENDOR_LIBRARY_FILENAMES=/opt/virtio-kbase/gl/share/glvnd/egl_vendor.d/50_mesa.json"
    fi
  fi
fi
EOF
chmod 0755 "$STAGE/etc/systemd/user-environment-generators/10-virtio-kbase.sh"

cat > "$STAGE/etc/profile.d/virtio-kbase.sh" <<'EOF'
# Auto-enable Mali virtio-kbase PanVK + native Panfrost OpenGL 4.6 on login shells.
_vkbase_detect() {
  for d in /sys/bus/pci/devices/*; do
    [ -r "$d/vendor" ] || continue
    [ "$(cat "$d/vendor")" = "0x1af4" ] || continue
    [ "$(cat "$d/device")" = "0x1050" ] || continue
    bar4=$(sed -n '5p' "$d/resource" 2>/dev/null || true)
    set -- $bar4
    if [ -n "${1:-}" ] && [ -n "${2:-}" ]; then
      size=$(( ($2 - $1) + 1 ))
      if [ "$size" -ge 67108864 ]; then
        return 0
      fi
    fi
  done
  return 1
}

if _vkbase_detect; then
  export VK_ICD_FILENAMES=/etc/vulkan/icd.d/panfrost_icd.aarch64.json
  _vkbase_cache="/tmp/mesa-shader-cache-$(id -u)"
  mkdir -p "$_vkbase_cache" 2>/dev/null || true
  export MESA_SHADER_CACHE_DIR="$_vkbase_cache"
  export ZINK_DESCRIPTORS=lazy
  if [ -d /opt/virtio-kbase/gl/lib ]; then
    case ":${LD_LIBRARY_PATH:-}:" in
      *":/opt/virtio-kbase/gl/lib:"*) ;;
      *) export LD_LIBRARY_PATH="/opt/virtio-kbase/gl/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ;;
    esac
    export LIBGL_DRIVERS_PATH=/opt/virtio-kbase/gl/lib/dri
    export GBM_BACKENDS_PATH=/opt/virtio-kbase/gl/lib/gbm
    if [ -f /opt/virtio-kbase/gl/share/glvnd/egl_vendor.d/50_mesa.json ]; then
      export __EGL_VENDOR_LIBRARY_FILENAMES=/opt/virtio-kbase/gl/share/glvnd/egl_vendor.d/50_mesa.json
    fi
  fi
  unset _vkbase_cache
fi
unset -f _vkbase_detect
EOF
chmod 0644 "$STAGE/etc/profile.d/virtio-kbase.sh"

# Strip shared objects to keep packages small
if command -v strip >/dev/null 2>&1; then
  find "$STAGE/opt/virtio-kbase" -type f \( -name '*.so' -o -name '*.so.*' \) -exec strip --strip-unneeded {} + 2>/dev/null || true
fi

# 1. Debian / Ubuntu .deb
if [[ "$DO_DEB" == 1 ]]; then
  if command -v dpkg-deb >/dev/null 2>&1; then
    DEB_ROOT="$BUILD_DIR/pkg-deb"
    rm -rf "$DEB_ROOT"
    cp -a "$STAGE" "$DEB_ROOT"
    mkdir -p "$DEB_ROOT/DEBIAN"
    INSTALLED_KB="$(du -sk "$DEB_ROOT/opt" "$DEB_ROOT/etc" | awk '{s+=$1} END{print s}')"
    cat > "$DEB_ROOT/DEBIAN/control" <<EOF
Package: virtio-kbase-guest
Version: ${PKG_VER}-1
Section: libs
Priority: optional
Architecture: arm64
Installed-Size: ${INSTALLED_KB}
Maintainer: Alhkxsj <fan343908@qq.com>
Depends: libc6, libdrm2, libwayland-client0, libx11-6, libxcb1, libglvnd0
Description: Mali virtio-kbase PanVK Vulkan ICD and Zink OpenGL guest drivers
 Native-context Mali kbase Vulkan (PanVK) and PanVK-optimized Zink (EGL/GLX/GBM)
 guest drivers for GenieZone / QEMU virtio-gpu-kbase-pci VMs. Auto-activates
 only when virtio-gpu-kbase PCI BAR4 >= 64 MiB is present.
EOF
    DEB_OUT="$OUT_DIR/virtio-kbase-guest_${PKG_VER}-1_arm64.deb"
    dpkg-deb --root-owner-group --build "$DEB_ROOT" "$DEB_OUT" >/dev/null
    echo "DEB: $DEB_OUT"
  else
    echo "Skip .deb: dpkg-deb not installed" >&2
  fi
fi

# 2. Arch Linux ARM .pkg.tar.zst
if [[ "$DO_ARCH" == 1 ]]; then
  if command -v zstd >/dev/null 2>&1; then
    ARCH_ROOT="$BUILD_DIR/pkg-arch"
    rm -rf "$ARCH_ROOT"
    cp -a "$STAGE" "$ARCH_ROOT"
    INSTALLED_BYTES="$(du -sb "$ARCH_ROOT/opt" "$ARCH_ROOT/etc" | awk '{s+=$1} END{print s}')"
    BUILD_DATE="$(date +%s)"
    cat > "$ARCH_ROOT/.PKGINFO" <<EOF
pkgname = virtio-kbase-guest
pkgbase = virtio-kbase-guest
pkgver = ${PKG_VER}-1
pkgdesc = Mali virtio-kbase PanVK Vulkan ICD and Zink OpenGL guest drivers
url = https://github.com/Alhkxsj/mesa-virtio
builddate = ${BUILD_DATE}
packager = Alhkxsj <fan343908@qq.com>
size = ${INSTALLED_BYTES}
arch = aarch64
license = MIT
depend = glibc
depend = libdrm
depend = wayland
depend = libx11
depend = libxcb
depend = libglvnd
EOF
    ARCH_OUT="$OUT_DIR/virtio-kbase-guest-${PKG_VER}-1-aarch64.pkg.tar.zst"
    tar --owner=0 --group=0 --zstd -cf "$ARCH_OUT" -C "$ARCH_ROOT" .PKGINFO opt etc
    echo "ARCH: $ARCH_OUT"
  else
    echo "Skip Arch package: zstd not installed" >&2
  fi
fi

# 3. Generic glibc Linux tarball with install.sh / uninstall.sh (Fedora, openSUSE, Void, etc.)
if [[ "$DO_TARBALL" == 1 ]]; then
  TAR_ROOT="$BUILD_DIR/pkg-tarball/virtio-kbase-guest-${PKG_VER}-aarch64"
  rm -rf "$BUILD_DIR/pkg-tarball"
  mkdir -p "$TAR_ROOT/rootfs"
  cp -a "$STAGE/opt" "$STAGE/etc" "$TAR_ROOT/rootfs/"
  cat > "$TAR_ROOT/install.sh" <<'EOF'
#!/bin/sh
set -eu
[ "$(id -u)" = 0 ] || { echo "Run as root: sudo ./install.sh" >&2; exit 1; }
DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
cp -a "$DIR/rootfs/opt" /
cp -a "$DIR/rootfs/etc" /
echo "Installed virtio-kbase guest drivers. Re-login or reboot to apply."
EOF
  cat > "$TAR_ROOT/uninstall.sh" <<'EOF'
#!/bin/sh
set -eu
[ "$(id -u)" = 0 ] || { echo "Run as root: sudo ./uninstall.sh" >&2; exit 1; }
rm -rf /opt/virtio-kbase \
  /etc/vulkan/icd.d/panfrost_icd.aarch64.json \
  /etc/systemd/user-environment-generators/10-virtio-kbase.sh \
  /etc/profile.d/virtio-kbase.sh
echo "Removed virtio-kbase guest drivers."
EOF
  chmod 0755 "$TAR_ROOT/install.sh" "$TAR_ROOT/uninstall.sh"
  TAR_OUT="$OUT_DIR/virtio-kbase-guest-${PKG_VER}-aarch64-glibc.tar.gz"
  tar --owner=0 --group=0 -czf "$TAR_OUT" -C "$BUILD_DIR/pkg-tarball" "virtio-kbase-guest-${PKG_VER}-aarch64"
  echo "TARBALL: $TAR_OUT"
fi

# 4. Alpine Linux (musl) packaging recipe bundle
if [[ "$DO_ALPINE" == 1 ]]; then
  if [[ -f /etc/alpine-release ]] && command -v abuild >/dev/null 2>&1; then
    (cd "$SCRIPT_DIR/packaging/alpine" && abuild -r)
  else
    ALPINE_OUT="$OUT_DIR/virtio-kbase-guest-${PKG_VER}-alpine-apkbuild.tar.gz"
    tar --owner=0 --group=0 -czf "$ALPINE_OUT" -C "$SCRIPT_DIR/packaging" alpine
    echo "ALPINE (musl APKBUILD): $ALPINE_OUT"
  fi
fi

(cd "$OUT_DIR" && sha256sum virtio-kbase-guest* > SHA256SUMS 2>/dev/null || true)
echo "Done. Artifacts in: $OUT_DIR"
