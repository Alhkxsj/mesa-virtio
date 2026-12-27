# Guest Driver Packaging

Run on ARM64 Linux from the repository root:

```sh
./build-guest.sh --all
```

Outputs in `dist/`:
- `virtio-kbase-guest_<ver>-1_arm64.deb` — Debian / Ubuntu
- `virtio-kbase-guest-<ver>-1-aarch64.pkg.tar.zst` — Arch Linux ARM
- `virtio-kbase-guest-<ver>-aarch64-glibc.tar.gz` — generic glibc distros (`sudo ./install.sh`)
- `virtio-kbase-guest-<ver>-alpine-apkbuild.tar.gz` — Alpine Linux `APKBUILD` (`abuild -r`)

Files install under `/opt/virtio-kbase/` without touching system Mesa.
Activation is gated on PCI `1af4:1050` with BAR4 >= 64 MiB (`virtio-gpu-kbase-pci`).
