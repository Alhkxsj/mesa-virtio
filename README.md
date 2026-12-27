# mesa-virtio

Guest Mesa drivers (PanVK Vulkan 1.4 + Zink OpenGL 4.6 / GLES 3.2) for
QEMU `virtio-gpu-kbase-pci` (Mali kbase Native Context).

Based on [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) (Mesa 26.3.0-devel),
adding the `virtio-kbase` winsys/backend (`src/panfrost/kmod/pan_kbase_virtio.c`
and friends) so Linux ARM64 guests running under
[qemu-gzvm](https://github.com/AnyLaySys/qemu-gzvm) and
[virtio-kbase](https://github.com/Alhkxsj/virtio-kbase) can talk to the
host Mali GPU directly without VirGL translation.

Not affiliated with Mesa, Arm, MediaTek or Khronos. Do not report bugs
from this tree to upstream Mesa.

## Build Guest Packages

Build on an ARM64 Linux host or container (`meson`, `ninja`, `clang`/`gcc`,
`llvm-dev`, `libclc`, `python3-mako`, `python3-yaml`, `wayland-protocols`,
`libdrm-dev`, `libx11-dev`, `libxcb-*`, `libxshmfence-dev`, `dpkg-dev`,
`zstd`):

```sh
# Build all package formats into dist/
./build-guest.sh --all

# Or select specific formats
./build-guest.sh --deb
./build-guest.sh --arch
./build-guest.sh --tar
./build-guest.sh --alpine
```

`build-guest.sh` runs two separate Meson passes:
1. PanVK (`-Dvulkan-drivers=panfrost`) — uses LLVM at build time for `mesa-clc` only; `libvulkan_panfrost.so` has no runtime `libLLVM` dependency.
2. Zink + EGL/GBM/GLX (`-Dgallium-drivers=zink -Dllvm=disabled -Ddraw-use-llvm=false`) — avoids linking host-specific `libLLVM.so.*` SONAMEs so the same binary works across glibc distros.

## Install Inside Guest

All packages install under `/opt/virtio-kbase/` and do not overwrite
system Mesa. Environment hooks (`/etc/profile.d/virtio-kbase.sh` and
`/etc/systemd/user-environment-generators/10-virtio-kbase.sh`) check for
PCI device `1af4:1050` with a BAR4 >= 64 MiB and only activate when the
VM uses `virtio-gpu-kbase-pci`. Switching back to VirGL falls back to
system Mesa automatically.

- **Debian / Ubuntu (arm64)**:
  ```sh
  sudo dpkg -i virtio-kbase-guest_*_arm64.deb
  ```
- **Arch Linux ARM (aarch64)**:
  ```sh
  sudo pacman -U virtio-kbase-guest-*-aarch64.pkg.tar.zst
  ```
  (or build locally with `packaging/arch/PKGBUILD`)
- **Other glibc distros (Fedora, openSUSE, Void, etc.)**:
  ```sh
  tar xf virtio-kbase-guest-*-aarch64-glibc.tar.gz
  cd virtio-kbase-guest-*-aarch64-glibc
  sudo ./install.sh
  ```
- **Alpine Linux (musl, aarch64)**:
  Extract `virtio-kbase-guest-*-alpine-apkbuild.tar.gz` inside Alpine and
  build with `abuild -r`, then install the generated `.apk`.

Re-login or reboot the guest after installation.

## Quick Verification

```sh
vulkaninfo --summary | grep -E "deviceName|driverInfo"
glxinfo -B | grep -E "OpenGL renderer|OpenGL version"
```

Expected: `Mali-G925-Immortalis MC12` (or host Mali GPU) via `panvk` and
`zink Vulkan 1.4(...)`.

## Upstream Host Driver

For running PanVK/Panfrost directly on an Android host (chroot/Termux)
against `/dev/mali0`, see [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa).
