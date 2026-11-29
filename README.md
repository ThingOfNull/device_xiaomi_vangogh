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

## Device picture

![Xiaomi Mi 10 Lite](https://www.powerplanetonline.com/cdnassets/xiaomi_mi_10_lite_5g_6gb_128gb_02_azul_ad_l.jpg "Xiaomi Mi 10 Lite Zoom")

## Building (`lineage-23.2-7.3-stable`)

This branch targets **LineageOS 23.2 (Android 16)** running on the **mainline Linux 7.3** kernel.

### 1. Sync repositories

Copy [`local_manifests/vangogh.xml`](local_manifests/vangogh.xml) into `.repo/local_manifests/` inside your LineageOS 23.2 source tree and sync:

```bash
mkdir -p .repo/local_manifests
cp device/xiaomi/vangogh/local_manifests/vangogh.xml .repo/local_manifests/vangogh.xml
# Or download directly before the first sync:
curl -L https://raw.githubusercontent.com/ThingOfNull/device_xiaomi_vangogh/lineage-23.2-7.3-stable/local_manifests/vangogh.xml \
     -o .repo/local_manifests/vangogh.xml

repo sync -c --no-clone-bundle --no-tags
```

This pulls all required repositories on `lineage-23.2-7.3-stable`, including both prebuilt vendor trees (`vendor/xiaomi/vangogh` and `vendor/xiaomi/sm7250-common`), `hardware/xiaomi`, `external/vangogh`, and the mainline 7.3 kernel.

### 2. Apply platform patches

```bash
external/vangogh/apply-patches.sh
```

The script applies Mesa3D (Turnip), minigbm, and `hardware/interfaces` patches and is safe to re-run after each `repo sync`.

### 3. Build

```bash
source build/envsetup.sh
breakfast vangogh
mka bacon
```

### Proprietary blobs (optional re-extraction)

Both vendor trees are already provided by `local_manifests/vangogh.xml`. If you need to re-extract blobs yourself on LineageOS 23.2+:

```bash
cd device/xiaomi/vangogh
./extract-files.py /path/to/dump   # or ./extract-files.sh (compatibility wrapper)
```
