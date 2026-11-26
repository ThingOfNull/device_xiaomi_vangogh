# vangogh device tree — Android 16 / 4.19 vendor kernel adaptation

Device tree for the Xiaomi Mi 10 Lite Zoom (codename **vangogh**, SM7250 /
Snapdragon 765G), adapted to run **LineageOS 23.2 (Android 16)** on the
**4.19 vendor kernel**.

## Branch

- `lineage-23.2-4.19` — Android 16 (LineageOS 23.2) + 4.19 vendor kernel.
- `main` mirrors it.
- `mainline-73` — Android 16 (LineageOS 23.2) + 7.3 mainline kernel (prebuilt
  under `prebuilt-73/`, no dtbo generated). The former vendor.img debugfs
  injection chain is now built from source.

Related repositories:

- [device_xiaomi_sm7250-common](https://github.com/ThingOfNull/device_xiaomi_sm7250-common)
- [kernel_xiaomi_sm7250](https://github.com/ThingOfNull/kernel_xiaomi_sm7250) — branch `lineage-23.2-4.19`

## Changes for this adaptation

- Device makefiles updated for the LineageOS 23.2 / Android 16 build
  (`lineage_vangogh-bp4a-userdebug`, 64-bit-only userspace, vendor HALs from
  the 4.19 blobs).
- BoardConfig: 4.19 kernel integration (`kernel/xiaomi/sm7250`,
  `vangogh_419_defconfig`), vendor partition layout, recovery configuration.
- SystemUI overlay adjustments for the 4.19 display stack.
- Vendor extraction scripts keep the display calibration XMLs and patched DPPS
  blob needed by the vendor composer (see the common tree for details).

## Build

```bash
source build/envsetup.sh
lunch lineage_vangogh-bp4a-userdebug
mka bacon
```

See README.md for the device specification.

## 7.3 kernel and modules

The 7.3 branch (Android 16 + mainline 7.3 kernel) uses the
[`ThingOfNull/android_kernel_xiaomi_sm7250`](https://github.com/ThingOfNull/android_kernel_xiaomi_sm7250)
**`mainline-7.3-debug`** branch. This device tree does **not** ship a prebuilt
Image / DTB / `*.ko`.

Build the kernel inside the kernel source tree:

```bash
make ARCH=arm64 vangogh_defconfig
make ARCH=arm64 -j"$(nproc)" Image dtbs modules
```

- Boot image: the Image and the bootargs-injected DTB go to
  `VANGOGH_73_KERNEL_DIR` (default `device/xiaomi/sm7250-common/prebuilt-73/`)
  and are packed per that tree's convention or the kernel repo README. On 7.3
  the **dtbo partition must stay erased** (a 4.19 dtbo overlay is rejected by
  ABL); boot only via `fastboot boot` and flash logical partitions only.
- Kernel modules: put the `*.ko` from `make modules` under this tree's
  `mainline-73/modules/` (ignored via `.gitignore`) or point
  `VANGOGH_73_KERNEL_MODULES_DIR` at the module directory before building. If
  modules are missing the build prints an explicit warning.

## Status / known issues

See the common tree `ADAPTATION.md` for the full list. In short: the 4.19 /
Android 16 build boots and is usable; the OTA is test-key signed; recovery adb
is authenticated by default; the 5.10 kernel port is experimental and separate.
