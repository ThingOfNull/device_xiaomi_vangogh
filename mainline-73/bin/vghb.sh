#!/system/bin/sh
# vangogh bring-up: disarm the boot beacon once the system is actually up.
# Until then the beacon (vg.beacon=<N>) resets a stalled boot into recovery,
# where root adb is available. Disarming also clears the BCB so a later
# intentional reboot does not land in recovery.
while :; do
    if [ "$(getprop sys.boot_completed)" = "1" ] && pidof system_server >/dev/null 2>&1; then
        echo 0 > /proc/vg_beacon 2>/dev/null && exit 0
    fi
    sleep 5
done
