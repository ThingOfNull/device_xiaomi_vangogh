#!/system/bin/sh
# vangogh 7.3 mainline USB bring-up: adb-first gadget, ACM keeps the console.
#
# Requires vg.nogserial=1 on the kernel cmdline: the built-in legacy g_serial
# would otherwise bind the dwc3 UDC at boot and a configfs gadget can never
# be bound afterwards (CONFIG_USB_G_SERIAL=y cannot be unbound at runtime).
#
# One configuration carries both functions, so adb and the ttyGS0 kernel
# console / root shell coexist:
#   ffs.adb   -> /dev/usb-ffs/adb, served by adbd from the com.android.adbd APEX
#   acm.gs0   -> /dev/ttyGS0 (gserial_alloc_line() auto-registers the console;
#                cmdline console=ttyGS0 therefore keeps working)
#
# apexd-bootstrap never activates com.android.adbd on this bring-up, and init
# refuses to start the updatable 'adbd' service before APEX configs load.
# Workaround: extract the APEX payload from /system/apex and mount it read-only.
# The payload is ext4 with the verity ro-compat feature; RW mounts are rejected
# by this kernel (no FS_VERITY), RO mounts work.
#
# The UDC must only be bound after adbd has written the ffs descriptors
# (sys.usb.ffs.ready=1); binding an ffs function without descriptors fails and
# leaves the phone with no USB at all. AOSP gates the UDC write on that
# property in init.usb.configfs.rc; this script does the same, then retries,
# and finally falls back to an ACM-only gadget so the serial lifeline returns.
G=/config/usb_gadget/g1
A=/apex/com.android.adbd
# The UDC name is derived from the dwc3 DT node (<unit-address>.<node-name>):
# mainline sm7250.dtsi names the child node usb@a600000 -> "a600000.usb",
# while the vendor 4.19/5.10 DTS used dwc3@a600000 -> "a600000.dwc3".
# Never hardcode it; ask the kernel.
i=0
UDC=$(ls /sys/class/udc 2>/dev/null | head -1)
while [ -z "$UDC" ] && [ $i -lt 100 ]; do
    sleep 0.2
    i=$((i + 1))
    UDC=$(ls /sys/class/udc 2>/dev/null | head -1)
done
LOG=/dev/vgadb.log
exec >>$LOG 2>&1
echo "vgadb: start $(date) kernel $(cat /proc/sys/kernel/osrelease)"
echo "vgadb: udc=$UDC"
if ! grep -q 'vg.nogserial' /proc/cmdline; then
    echo "vgadb: kernel g_serial owns the UDC; vgsh keeps the console, adb skipped"
    exit 0
fi

mkdir -p /dev/usb-ffs/adb
mkdir -p $G/strings/0x409 $G/configs/c.1/strings/0x409 \
         $G/functions/ffs.adb $G/functions/acm.gs0
printf 0x18d1 > $G/idVendor
printf 0xd001 > $G/idProduct
printf vg > $G/strings/0x409/serialnumber
printf vgadbd > $G/strings/0x409/product
printf adb > $G/configs/c.1/strings/0x409/configuration
[ -e $G/configs/c.1/ffs.adb ] || ln -s $G/functions/ffs.adb $G/configs/c.1/ffs.adb
[ -e $G/configs/c.1/acm.gs0 ] || ln -s $G/functions/acm.gs0 $G/configs/c.1/acm.gs0
# adbd drops to uid shell before checking /dev/usb-ffs/adb/ep0, so every
# parent directory must be traversable by shell (mkdir would default to 700).
chmod 755 /dev/usb-ffs
# Creating functions/ffs.adb is what lazily registers the functionfs
# filesystem (f_fs.c calls functionfs_init() from _ffs_alloc_dev()); mounting
# before the function exists fails with ENODEV.
grep -q ' /dev/usb-ffs/adb ' /proc/mounts || \
    mount -t functionfs adb /dev/usb-ffs/adb -o uid=2000,gid=1000,rmode=0770,fmode=0660

if [ ! -x $A/bin/adbd ]; then
    rm -rf /dev/vgadbd
    mkdir -p /dev/vgadbd/p
    unzip -o /system/apex/com.android.adbd.capex -d /dev/vgadbd
    unzip -o /dev/vgadbd/original_apex -d /dev/vgadbd/p
    mkdir -p $A
    mount -t ext4 -o loop -r /dev/vgadbd/p/apex_payload.img $A
fi

start_adbd() {
    LD_LIBRARY_PATH=$A/lib64:/system/lib64:/vendor/lib64 \
        $A/bin/adbd --root_seclabel=u:r:su:s0 >>/dev/vgadbd-adbd.log 2>&1 &
    echo $! > /dev/vgadbd.pid
}

# pgrep scans all of /proc on every call; with SELinux permissive that emits
# one AVC audit line per task and floods dmesg/serial once per second.
# Check our own pidfile and /proc/<pid>/comm instead.
adbd_running() {
    read -r pid < /dev/vgadbd.pid 2>/dev/null || return 1
    [ -n "$pid" ] || return 1
    read -r comm < "/proc/$pid/comm" 2>/dev/null || return 1
    [ "$comm" = "adbd" ]
}

# adbd keeps root at startup when service.adb.root=1 and ro.debuggable=1
# (packages/modules/adb/daemon/main.cpp should_drop_privileges); set it
# before the first start so adb shell is uid 0 without "adb root" (which
# makes a manually-started adbd exit and expects init to restart it).
setprop service.adb.root 1
adbd_running || start_adbd
# TD: qseecomd exits 255 on RPMB -2 and never sets this property;
# keymaster HAL blocks on it. Set it early so keystore2/vold can proceed.
setprop vendor.sys.listeners.registered true

# Wait for adbd to hand the descriptors to functionfs (AOSP equivalent:
# 'on property:sys.usb.ffs.ready=1'). 20 s upper bound.
i=0
while [ "$(getprop sys.usb.ffs.ready)" != "1" ] && [ $i -lt 100 ]; do
    sleep 0.2
    i=$((i + 1))
done
echo "vgadb: ffs.ready=$(getprop sys.usb.ffs.ready) after ${i}/5s"

# Bind, with retries: a bind racing adbd's retry loop can fail transiently.
i=0
while [ $i -lt 20 ]; do
    if printf "$UDC" > $G/UDC 2>/dev/null; then
        echo "vgadb: bound after $i retries"
        break
    fi
    sleep 1
    i=$((i + 1))
done
if [ $i -ge 20 ]; then
    echo "vgadb: ffs bind failed, falling back to ACM-only gadget"
    dmesg | tail -20
    rm -f $G/configs/c.1/ffs.adb
    echo "" > $G/UDC 2>/dev/null
    printf "$UDC" > $G/UDC 2>/dev/null && echo "vgadb: ACM-only bound"
fi

# adbd supervisor: independent of the console shell. 'adb root' makes a
# manually-started adbd exit (it expects init to restart it); with the
# supervisor blocked behind a foreground vgsh this never happens and the
# phone loses USB entirely (seen on v40). Keep it in its own loop.
( while :; do adbd_running || start_adbd; sleep 3; done ) &
echo "vgadb: adbd supervisor started"

i=0
while [ ! -c /dev/ttyGS0 ] && [ $i -lt 120 ]; do
    sleep 1
    i=$((i + 1))
done
ln -sf /system/bin/sh /dev/vgsh
while :; do
    if [ -c /dev/ttyGS0 ]; then
        /dev/vgsh -i </dev/ttyGS0 >/dev/ttyGS0 2>&1
    else
        # If the ACM tty vanished, cycle the gadget so enumeration restarts.
        echo "" > $G/UDC 2>/dev/null
        sleep 1
        printf "$UDC" > $G/UDC 2>/dev/null
        sleep 1
    fi
done
