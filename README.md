Device configuration for Xiaomi Mi 10 Lite Zoom
=========================================

The Xiaomi Mi 10 Lite Zoom (codenamed _"Vangogh"_) is a mid range smartphone from Xiaomi.

It was announced in May 2020. Release date was June 2020.

## Device specifications

Basic   | Spec Sheet
-------:|:-------------------------
CPU     | Octa-core (1x2.4 GHz Kryo 475 Prime & 1x2.2 GHz Kryo 475 Gold & 6x1.8 GHz Kryo 475 Silver)
Chipset | Qualcomm SM7250 Snapdragon 765G
GPU     | Adreno 620
Memory  | 6/8 GB RAM
Shipped Android Version | 10
Storage | 64/128/256 GB
Battery | Non-removable Li-Po 4160 mAh (QC 4.0)
Display | 1080 x 2340 pixels, 20:9 ratio, 6.57 inches, AMOLED, 440ppi
Camera  | 48 Mp + 8 Mp + 8 Mp + 2 Mp, 16 Mp F 2.25

## Building for the 7.3 mainline kernel

The `lineage-23.2-7.3-debug` branch targets the mainline 7.3 kernel from
[`ThingOfNull/android_kernel_xiaomi_sm7250`](https://github.com/ThingOfNull/android_kernel_xiaomi_sm7250),
branch **`mainline-7.3-debug`**. Prebuilt kernel Image / DTB / `*.ko` are not
shipped here: build them from that kernel tree with `vangogh_defconfig`, then
either drop the resulting `*.ko` into `mainline-73/modules/` or set
`VANGOGH_73_KERNEL_MODULES_DIR` before building. Details (boot packaging, dtbo
handling) are in ADAPTATION.md.

### Syncing the sources

```sh
repo init -u https://github.com/LineageOS/android.git -b lineage-23.2 --git-lfs
mkdir -p .repo/local_manifests
curl -o .repo/local_manifests/vangogh.xml \
    https://raw.githubusercontent.com/ThingOfNull/device_xiaomi_vangogh/lineage-23.2-7.3-debug/local_manifests/vangogh.xml
repo sync
external/vangogh/apply-patches.sh
```

`external/vangogh` ([android_vangogh_external](https://github.com/ThingOfNull/android_vangogh_external))
carries libcamera and the Mesa and hardware/interfaces patches this port needs.

## Device picture

![Xiaomi Mi 10 Lite](https://www.powerplanetonline.com/cdnassets/xiaomi_mi_10_lite_5g_6gb_128gb_02_azul_ad_l.jpg "Xiaomi Mi 10 Lite Zoom")