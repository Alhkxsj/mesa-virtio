# virtio-kbase Guest Additions 打包说明

在 ARM64 Linux 宿主机或容器内执行：

```bash
./build-guest.sh --all
```

产物位于 `dist/`：
- `virtio-kbase-guest_<ver>-1_arm64.deb` — Debian / Ubuntu
- `virtio-kbase-guest-<ver>-1-aarch64.pkg.tar.zst` — Arch Linux ARM
- `virtio-kbase-guest-<ver>-aarch64-glibc.tar.gz` — 通用 glibc 发行版（Fedora / openSUSE / Void 等），解压后执行 `sudo ./install.sh`
- `virtio-kbase-guest-<ver>-alpine-apkbuild.tar.gz` — Alpine Linux（musl），在 Alpine ARM64 内执行 `abuild -r` 编译安装

驱动安装在 `/opt/virtio-kbase/`，不覆盖系统原有 Mesa。仅当检测到 QEMU `virtio-gpu-kbase-pci`（PCI `1af4:1050` 且 BAR4 ≥ 64 MiB）时自动启用，切回 VirGL 无影响。
