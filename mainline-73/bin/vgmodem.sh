#!/system/bin/sh
# vangogh 7.3: modem + WiFi bring-up (replaces 4.19 rmt_storage/tftp_server/pd-mapper/qrtr-ns).
# Log: /data/vendor/vgmodem.log and kmsg ("vgmodem:" lines).
# /dev is tmpfs labeled device:s0; a vendor domain must not be granted write
# there, so the log lives on /data/vendor (vendor_data_file).
L=/data/vendor/vgmodem.log
log() { echo "vgmodem: $*" > /dev/kmsg; echo "$(cut -d' ' -f1 /proc/uptime) $*" >> $L; }
M=/vendor/lib/modules/7.3
P=/sys/module/firmware_class/parameters/path
case "$(uname -r)" in 7.3*) ;; *) log "not a 7.3 kernel ($(uname -r)), exit"; exit 0;; esac
log "start"
# Goodix FOD fingerprint (out-of-tree goodix_fp, /root/vg-kmod): must exist before
# vendor.fingerprint-default (class late_start) opens /dev/goodix_fp.
insmod $M/goodix_fp.ko; log "insmod goodix_fp rc=$?"
# vendor init.fingerprint.rc does chmod/chown /dev/goodix_fp "on init", before the
# module exists; apply the same ownership now (HAL runs as user system).
chown system:system /dev/goodix_fp; chmod 0666 /dev/goodix_fp
setprop vendor.vg.act_fp 1; log "goodix_fp perms set, fingerprint HAL restart requested"
# Firmware search path: the kernel only tries firmware_class.path plus
# /lib/firmware (no firmware_mnt fallback).  Modem/ADSP firmware is on the
# read-only /vendor/firmware_mnt/image, while the 7.3 IPA/ath10k/QCA-BT files
# live in /vendor/firmware.  Build a symlink root on /data covering both trees
# and point the param at it for the rest of the boot, so that a later hci0
# power-on (btqca re-requests qca/*.tlv) or a remoteproc restart still finds
# its firmware.  (2026-11-24: with the old temporary path+restore, the second
# hci0 open failed "Direct firmware load for qca/crbtfw32.tlv failed -2".)
FWROOT=/data/vendor/fwroot
mkdir -p $FWROOT
chmod 0755 $FWROOT
rm -f $FWROOT/* 2>/dev/null
# One ln invocation per tree (a per-file loop forked ~375 times and took
# ~16 s, which pushed Bluetooth past the framework's enable).  ln with
# several sources links each of them into the target directory.
ln -s /vendor/firmware_mnt/image/* $FWROOT/ 2>/dev/null
ln -s /vendor/firmware/* $FWROOT/ 2>/dev/null
OLD=$(cat $P); echo -n $FWROOT > $P; log "firmware path=$FWROOT (old=$OLD) entries=$(ls $FWROOT | wc -l)"
# remoteproc numbering depends on which DSPs are enabled in DT (adsp may take
# remoteproc0); always look them up by name.
rp() { for r in /sys/class/remoteproc/remoteproc*; do [ "$(cat $r/name 2>/dev/null)" = "$1" ] && { echo $r; return; }; done; }
MSS=$(rp modem); ADSP=$(rp adsp)
log "remoteproc: modem=$MSS adsp=$ADSP"
[ -n "$MSS" ] && echo disabled > $MSS/coredump 2>/dev/null
# Legacy (4.19 ABI) fastrpc for the vendor libadsprpc/sscrpcd: /dev/adsprpc-smd.
# Only on kernels built with CONFIG_QCOM_FASTRPC=n (no /dev/fastrpc-adsp driver);
# must be loaded before ADSP boots so it binds the fastrpcglink-apps-dsp channel.
if [ ! -d /sys/bus/rpmsg/drivers/qcom,fastrpc ]; then
    insmod $M/adsprpc_legacy.ko adsp_remoteheap_vmid=22,37; log "insmod adsprpc_legacy (vmid=22,37) rc=$?"
fi
# ADSP firmware lives in /vendor/firmware_mnt/image, which is not mounted yet when
# the kernel tries to auto-boot it (~1 s, -ENOENT).  Start it here, as soon as the
# firmware path is usable, instead of at the end of the BT/camera preamble: the
# sensor services are disabled at boot (zz-sensors-firststart.rc) and their one
# and only start must happen after the ADSP sensor PD exists.  The framework
# and hwservicemanager start the HAL lazily on the first ISensors client (a
# probe at 27.2 s was observed in the 11-28 11:56 boot), so the ADSP has to be
# up before that; at the old ~22 s position the probe could reach the HAL first.
if [ -n "$ADSP" ] && [ "$(cat $ADSP/state)" = offline ]; then
    echo start > $ADSP/state 2>/dev/null; log "adsp start rc=$? state=$(cat $ADSP/state)"
    if [ "$(cat $ADSP/state)" = running ]; then
        # First-ever start of the sensor services, in dependency order.
        # Start only, never stop: killing the HAL aborts system_server's
        # SensorService (DEAD_OBJECT, 2026-11-28), and an instance created
        # before the ADSP sensor PD exists enumerates only 3 of 37 sensors and
        # never retries.  The 4.19 vendor init.target.rc has an explicit
        # "on boot: start vendor.sensors" (it ignores the disabled flag:
        # init/service.cpp Service::Start() clears SVC_DISABLED); the
        # sm7250-common sensors-firststart branch removes that line so this
        # block is the only first start of sscrpcd.  A vendor domain must not
        # set ctl.start (Treble style), so each start is requested through a
        # vendor.vg.act_start_* property and performed by an init-domain
        # on-property trigger in vgmodem.rc.
        if [ "$(getprop init.svc.vendor.sensors)" = running ]; then
            log "sensor vendor.sensors already running, left as-is"
        else
            setprop vendor.vg.act_start_sensors 1
        fi
        setprop vendor.vg.act_start_sensors_qti 1
        # The HAL must not enumerate before sscrpcd has read its registry.  In
        # 4.19 the HAL started 0.8 s after the ADSP and still waited ~1 s for
        # the sensor PD (registry RPC 1.65 s after createstaticpd); give the
        # DSP side the same head start instead of starting it at ADSP+0 ms.
        sleep 2
        if [ "$(getprop init.svc.vendor.sensors-hal-1-0)" = running ]; then
            log "sensor vendor.sensors-hal-1-0 already running (lazy interface_start), left as-is"
        else
            setprop vendor.vg.act_start_sensors_hal 1
        fi
        log "sensor services started after ADSP up: sensors=$(getprop init.svc.vendor.sensors) qti=$(getprop init.svc.vendor.sensors.qti) hal=$(getprop init.svc.vendor.sensors-hal-1-0)"
    fi
fi
# PM8150L flash/torch LED (SPMI SID5 led-controller@d300) -> white:flash,
# plus PM8150L LPG white notification LED (channel 3) -> /sys/class/leds/white.
insmod $M/led-class-flash.ko; log "insmod led-class-flash rc=$?"
insmod $M/leds-qcom-flash.ko; log "insmod leds-qcom-flash rc=$?"
insmod $M/led-class-multicolor.ko; insmod $M/qcom-pbs.ko; insmod $M/leds-qcom-lpg.ko; log "insmod leds-qcom-lpg rc=$?"
if [ -d /sys/class/leds/white ]; then
    for n in brightness max_brightness trigger delay_on delay_off hw_pattern; do
        [ -e "/sys/class/leds/white/$n" ] && { chown system:system "/sys/class/leds/white/$n"; chmod 0664 "/sys/class/leds/white/$n"; }
    done
    setprop vendor.vg.act_light 1
    log "white notification LED ready, light HAL restart requested"
fi
# Hand the torch node to the camera provider (user cameraserver, group camera)
# so its libcamera HAL can drive torch mode: the LED class attribute is
# created 0644 root:root.  SELinux labels it sysfs_leds via genfs_contexts.
LED=/sys/class/leds/white:flash/brightness
[ -e "$LED" ] && { chown system:camera "$LED"; chmod 0660 "$LED"; \
	log "torch $LED -> $(stat -c '%U:%G %a' "$LED")"; }
# AW8624 haptics: loads aw8624_haptic.bin from the $FWROOT farm (set above).
# Restore factory LRA trim calibration from persist if present.
# vendor.qti.vibrator enumerates /dev/input only once, so restart it after.
insmod $M/aw8624.ko; log "insmod aw8624 rc=$?"
for awdev in /sys/bus/i2c/devices/*-005a; do
    if [ -e "$awdev/f0_save" ] && [ -r /mnt/vendor/persist/haptics/vib_cal_osc ]; then
        cat /mnt/vendor/persist/haptics/vib_cal_osc > "$awdev/f0_save" 2>/dev/null
        log "aw8624 persist f0_save=$(cat "$awdev/f0_save" 2>/dev/null)"
    fi
done
setprop vendor.vg.act_vibrator 1
# NXP SN1xx NFC (nq-nci) -> /dev/nq-nci for vendor.nfc_hal_service.
insmod $M/nq-nci.ko; log "insmod nq-nci rc=$?"
[ -e /dev/nq-nci ] && { chown nfc:nfc /dev/nq-nci; chmod 0660 /dev/nq-nci; }
setprop vendor.vg.act_nfc 1
# IR blaster: QUPv3 SE11 SPI -> ir-spi -> /dev/lirc0 (AIDL IConsumerIr).
insmod $M/rc-core.ko; insmod $M/spi-geni-qcom.ko; insmod $M/ir-spi.ko; log "insmod ir-spi rc=$?"
# vendor.ir-default is disabled until the node exists (vg-ir.rc).  devtmpfs
# creates /dev/lirc0 asynchronously after insmod returns, so wait for it; a
# missed node leaves system_server blocked in StartConsumerIrService.
i=0; while [ ! -e /dev/lirc0 ] && [ $i -lt 50 ]; do i=$((i+1)); sleep 0.1; done
if [ -e /dev/lirc0 ]; then
    chown system:system /dev/lirc0; chmod 0660 /dev/lirc0; setprop vendor.vg.lirc_ready 1
    log "lirc0 ready after ${i}x100ms"
else
    log "lirc0 missing after 5 s"
fi
# rfkill must be loaded exactly once, with its default state (unblocked).
# The module param default_state is the desired RF state, not a "blocked"
# flag: net/rfkill/core.c rfkill_init() calls
#   rfkill_update_global_state(RFKILL_TYPE_ALL, !rfkill_default_state)
# so default_state=1 (the default) -> unblocked, default_state=0 -> ALL
# devices soft-blocked.  Loading with default_state=0 (tried 2026-11-24)
# blocks hci0 (HCI_RFKILLED -> hci_power_on closes it after the QCA setup,
# then HCIDEVUP returns ERFKILL) and phy0 (WiFi).  Plain insmod keeps both
# unblocked; load it before bluetooth.ko so hci0 registers onto an
# unblocked global state.
insmod $M/rfkill.ko; log "insmod rfkill (default unblocked) rc=$? soft=$(cat /sys/class/rfkill/rfkill0/soft 2>/dev/null)"
# Bluetooth: WCN3990 (Cherokee) on QUPv3 SE5 uart5.  The kernel requests
# qca/crbtfw32.tlv + qca/crnv32.bin, so the search path must be the
# $FWROOT symlink farm over /vendor/firmware (set above).  rfkill (loaded
# above, exactly once) must exist before bluetooth.ko registers hci0,
# otherwise the per-type global state is applied after registration and
# hci0 comes up rfkill-blocked (HCI_RFKILLED) and closes right after the QCA
# setup.  Load this early (ADR-045): the framework enables Bluetooth at
# ~27 s, and an AIDL HAL started before hci0 exists fails initialisation and
# makes the Bluetooth stack abort until hci0 appears.
for m in kpp ecc ecdh_generic bluetooth btqca btbcm hci_uart; do
    insmod $M/$m.ko; log "insmod $m rc=$?"
done
i=0
while [ ! -e /sys/class/bluetooth/hci0 ] && [ $i -lt 20 ]; do i=$((i+1)); sleep 0.5; done
if [ -e /sys/class/bluetooth/hci0 ]; then
    log "bt: hci0 present rfkill_state=$(cat /sys/class/bluetooth/hci0/rfkill*/state 2>/dev/null) rfkill_soft=$(cat /sys/class/bluetooth/hci0/rfkill*/soft 2>/dev/null)"
else
    log "bt: hci0 MISSING"
fi
# Camera (ADR-040): CAMSS/CCI/sensors are modules here, so without this nothing
# exists at boot and libcamera (behind vendor.camera-provider-2-4) enumerates
# zero cameras.  Dependency order: media core -> vb2 -> v4l2 helper modules ->
# CCI/clock/regulators -> sensors -> camss (its async notifier completes once
# all enabled sensors have bound and then creates the sensor<->CSIPHY links
# and the /dev/v4l-subdev* nodes).  ov48b2q is disabled in the DT (never ACKs); the 4 working sensors must be
# loaded before camss, whose async notifier waits for it to bind.
for m in system_heap cma_heap \
         mc videodev videobuf2-common videobuf2-memops videobuf2-v4l2 \
         videobuf2-dma-sg v4l2-async v4l2-fwnode v4l2-cci i2c-qcom-cci \
         camcc-sm7250 qcom-pm8008 qcom-pm8008-regulator ov8856 ov16a1q \
         ov08a10 gc02m1 ov48b2q qcom-camss; do
    insmod $M/$m.ko; log "insmod $m rc=$?"
done
# libcamera allocates internal buffers from a dma-heap (DmaBufAllocator opens
# /dev/dma_heap/<heap> O_RDWR).  The 7.3 heaps come from the modules above
# (kernel default 0440 system:system; AOSP ueventd would make system 0444,
# still not writable).  The provider runs as user cameraserver, group camera,
# so hand the nodes to system:camera 0660 like /dev/video*.
for h in /dev/dma_heap/*; do chown system:camera "$h"; chmod 0660 "$h"; done
log "dma_heap: $(ls /dev/dma_heap 2>/dev/null | tr '\n' ' ')"
# The provider is started by camera-libcamera.rc "on boot" as well, which can
# race module loading; restart it once the sensor nodes exist so the HAL
# re-enumerates with them.  camss creates /dev/v4l-subdev* only when its async
# notifier completes (after the 20 s fallback if a sensor failed to probe), so
# wait for the first node instead of /dev/media0, and restart the provider a
# second time if the 30 s cap expires without one.
i=0
while [ ! -e /dev/v4l-subdev0 ] && [ $i -lt 60 ]; do i=$((i+1)); sleep 0.5; done
setprop vendor.vg.act_camera 1
[ -e /dev/v4l-subdev0 ] || setprop vendor.vg.act_camera_retry 1
log "camera: media0=$([ -e /dev/media0 ] && echo yes || echo no) subdevs=$(ls /dev/v4l-subdev* 2>/dev/null | wc -l), provider restarted"
# make sure the 4.19 daemons are gone before taking QRTR ports (vgmodem.rc
# trigger stops all four in the init domain).
setprop vendor.vg.act_stop419 1
sleep 1
log "4.19 daemons: $(for s in rmt_storage tftp_server pd_mapper qrtr-ns; do echo -n "$s=$(getprop init.svc.vendor.$s) "; done)"
# Voice call DAIs (q6voice, ADR-027): the sound card DT links VoiceMMode1 to
# q6voicedai, so snd-sm8250 stays deferred -- no sound card at all, media
# included -- until these are loaded.  Dependency order.
for m in q6voice-common q6mvm q6cvs q6cvp q6voice q6voice-dai; do
    insmod $M/$m.ko; log "insmod $m rc=$?"
done
# The audio HAL (class hal) starts before the card exists and aborts; once
# card0 is registered, restart it (onrestart restarts audioserver).
i=0
while [ ! -e /proc/asound/card0/id ] && [ $i -lt 20 ]; do i=$((i+1)); sleep 0.5; done
if [ -e /proc/asound/card0/id ]; then
    setprop vendor.vg.act_audio 1; log "card0 $(cat /proc/asound/card0/id) up, audio-hal restart requested"
else
    log "card0 missing after 10s"
fi
# Elliptic ultrasound proximity: registers its mixer controls on the sound
# card, which only appears once the ADSP is running, so wait for it.
# Off by default (ADR-179): the first open of the engine drives AFE port 0xb032
# (RX_CODEC_DMA_RX_1) and the DSP answers EBADPARAM (0x2); the following port
# commands time out (-110) and the AFE service then rejects every command with
# 0x12 (ADSP_ENEEDMORE) for the rest of the boot, so speaker and earpiece are
# silent until a reboot.  Load only when explicitly enabled.
if [ "$(getprop persist.vendor.vg.elliptic)" = "1" ]; then
    i=0; while [ ! -e /proc/asound/card0 ] && [ $i -lt 30 ]; do i=$((i+1)); sleep 1; done
    insmod $M/snd-soc-qcom-elliptic.ko card_index=0; log "insmod elliptic rc=$? (waited ${i}s for card0)"
    for n in /dev/elliptic0 /dev/elliptic1 /dev/elliptic_us_io /dev/elliptic_us_ctrl_io; do
        [ -e $n ] && { chown system:system $n; chmod 0660 $n; }
    done
else
    log "elliptic: disabled (persist.vendor.vg.elliptic=$(getprop persist.vendor.vg.elliptic)), ultrasound proximity unavailable"
fi
insmod $M/ipa.ko; log "insmod ipa rc=$?"
# IMS/VoLTE (ADR-045): netmgrd builds the rmnet_data* mux devices on top of
# rmnet_ipa0 through the upstream rmnet driver (RTM_NEWLINK kind "rmnet").
# Without rmnet.ko the IMS PDN has no data interface and IMS never registers.
# rmnet_ipa0 only appears once the modem is running, which needs rmtfs, so
# the wait for it comes after the modem has been brought up below.
insmod $M/rmnet.ko; log "insmod rmnet rc=$?"
mkdir -p /data/vendor/tmp/tqftpserv
chmod 0755 /data/vendor/tmp /data/vendor/tmp/tqftpserv
# Run as init services (vgmodem.rc): init kills the whole process group of a
# oneshot service when it exits, so daemons forked from here die with it.
setprop vendor.vg.act_start_tqftpserv 1; log "start vg-tqftpserv requested"
setprop vendor.vg.act_start_rmtfs 1; log "start vg-rmtfs requested"
i=0
while ! grep -q "running" $MSS/state 2>/dev/null; do
    i=$((i+1)); [ $i -gt 60 ] && { log "modem not running after 30s: $(cat $MSS/state)"; break; }
    sleep 0.5
done
log "modem($MSS)=$(cat $MSS/state)"
# 2026-11-24 fp2: with ADSP enabled the first auto-boot of the modem hit
# "qcom_q6v5_pas 4080000.remoteproc: start timed out" (-110) once; a manual
# restart a minute later came up in <1 s.  Retry once (root cause still open).
if [ "$(cat $MSS/state)" = offline ]; then
    echo start > $MSS/state 2>/dev/null; log "modem retry rc=$?"
    i=0; while ! grep -q running $MSS/state && [ $i -lt 40 ]; do i=$((i+1)); sleep 0.5; done
    log "modem after retry=$(cat $MSS/state)"
fi
# netmgrd and imsdatadaemon start long before rmnet_ipa0 exists; restart
# them once IPA has registered it so netmgrd can create the IMS data path.
i=0
while [ ! -e /sys/class/net/rmnet_ipa0 ] && [ $i -lt 40 ]; do i=$((i+1)); sleep 0.5; done
if [ -e /sys/class/net/rmnet_ipa0 ]; then
    # imsdatadaemon stays in "DSI INIT pending" forever if it starts before
    # netmgrd listens on its connect socket, so restart them in order.
    # Mainline IPA only enables the AP<->modem data endpoints in ndo_open;
    # the downstream driver enabled them itself, so netmgrd never ups it.
    ip link set rmnet_ipa0 up; log "rmnet_ipa0 up rc=$?"
    NMSOCK=/dev/socket/netmgr/netmgr_connect_socket
    rm -f $NMSOCK
    setprop vendor.vg.act_netmgrd 1
    i=0
    while [ ! -S $NMSOCK ] && [ $i -lt 60 ]; do i=$((i+1)); sleep 0.5; done
    setprop vendor.vg.act_imsdda 1
    log "rmnet_ipa0 up, netmgrd socket after ${i}x0.5s, restarted imsdatadaemon"
else
    log "rmnet_ipa0 missing 20s after modem start"
fi
sleep 8
# Keep firmware_class.path on the $FWROOT symlink farm: ath10k (WCN3990) and
# btqca (crbtfw32.tlv/crnv32.bin) are loaded by later kernel workqueues, and
# restoring the old path made the phase-2 hci0 open fail -2 on 2026-11-24.
log "firmware path stays=$FWROOT"
for m in libarc4 cfg80211 mac80211 ath ath10k_core ath10k_snoc; do
    insmod $M/$m.ko; log "insmod $m rc=$?"
done
i=0
while [ ! -e /sys/class/net/wlan0 ]; do
    i=$((i+1)); [ $i -gt 60 ] && { log "wlan0 not present after 30s"; break; }
    sleep 0.5
done
[ -e /sys/class/net/wlan0 ] && { insmod $M/wlan.ko; log "insmod wlan(compat) rc=$?"; }
# The vendor WiFi HAL loads the "driver" by writing ON to /dev/wlan (wlan compat module),
# which only succeeds once wlan0 exists.  Start the HAL only now: if it starts earlier,
# system_server's auto-enable fails 3x and WifiSelfRecovery disables WiFi for the boot.
# wificond is started by init before cfg80211 is loaded (modules come from vendor after
# modem up), so its nl80211 family lookup is stale and every createClientInterface
# times out after 8 s (2 x 4 s netlink waits) -> "Failed to setup iface in wificond".
# Restart it now that nl80211 exists (verified 2026-11-24 wf4: enable/scan/connect OK).
setprop vendor.vg.act_wificond 1; log "wificond restart requested"
# servicemanager may already have lazily started the HAL (ctl.interface_start) before
# wlan0 existed; restart it so it re-probes the now-present driver.
setprop vendor.vg.act_wifihal 1; log "wifi_hal restart requested"
# If system_server's boot-time enable already failed (WifiSelfRecovery disables WiFi
# until the next toggle), re-apply the user's saved setting once the stack is ready.
if [ "$(settings get global wifi_on 2>/dev/null)" = "1" ]; then
    i=0
    while [ "$(getprop sys.boot_completed)" != "1" ] && [ $i -lt 120 ]; do i=$((i+1)); sleep 1; done
    sleep 3
    if cmd wifi status 2>/dev/null | grep -q "Wifi is disabled"; then
        cmd wifi set-wifi-enabled enabled; log "re-enabled wifi (wifi_on=1, rc=$?)"
    fi
    # ath10k (WCN3990) has no PNO/sched_scan: with the screen off the framework
    # never scans (PnoScanListener onFailure -3), so saved networks are not joined
    # until the screen turns on.  Auto-join does act on any single-scan result,
    # so request a few explicit scans (bounded, ~60 s) until associated.
    i=0
    while [ $i -lt 6 ] && ! cmd wifi status 2>/dev/null | grep -q "Wifi is connected"; do
        cmd wifi start-scan >/dev/null 2>&1; i=$((i+1)); sleep 10
    done
    log "wifi after $i boot scans: $(cmd wifi status 2>/dev/null | grep -m1 -oE 'Wifi is (connected|not connected|disabled)')"
fi
log "done wlan0=$([ -e /sys/class/net/wlan0 ] && echo yes || echo no)"
