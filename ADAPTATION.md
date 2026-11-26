# vangogh device tree — Android 16 / 4.19 vendor kernel adaptation

Device tree for the Xiaomi Mi 10 Lite Zoom (codename **vangogh**, SM7250 /
Snapdragon 765G), adapted to run **LineageOS 23.2 (Android 16)** on the
**4.19 vendor kernel**.

## Branch

- `lineage-23.2-4.19` — Android 16 (LineageOS 23.2) + 4.19 vendor kernel.
- `main` mirrors it.
- `mainline-73` — Android 16 (LineageOS 23.2) + 7.3 mainline kernel（预编译
  `prebuilt-73/`，不生成 dtbo）。原先 vendor.img debugfs 注入链已收回源码。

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

## 7.3 内核与模块

7.3（Android 16 + mainline 7.3 kernel）分支使用内核仓库
[`ThingOfNull/android_kernel_xiaomi_sm7250`](https://github.com/ThingOfNull/android_kernel_xiaomi_sm7250)
的 **`mainline-7.3-debug`** 分支。本设备树**不发布**预编译 Image / DTB / `*.ko`。

编译内核（在 kernel 源码树内）：

```bash
make ARCH=arm64 vangogh_defconfig
make ARCH=arm64 -j"$(nproc)" Image dtbs modules
```

- boot 镜像（Image + dtb）与打包：见 `device_xiaomi_sm7250-common` 的 `prebuilt-73/`
  约定，或按内核仓库 README；7.3 下 **dtbo 分区必须保持擦除**（4.19 dtbo overlay
  会被 ABL 拒绝），只通过 `fastboot boot` 启动、只刷逻辑分区。
- 内核模块：把 `make modules` 产出的 `*.ko` 放到本仓库 `mainline-73/modules/`
  （该目录已在 `.gitignore` 中忽略 `*.ko`），或构建前设置
  `VANGOGH_73_KERNEL_MODULES_DIR` 指向模块目录。模块缺失时构建会打印明确告警。

## Status / known issues

See the common tree `ADAPTATION.md` for the full list. In short: the 4.19 /
Android 16 build boots and is usable; the OTA is test-key signed; recovery adb
is authenticated by default; the 5.10 kernel port is experimental and separate.
