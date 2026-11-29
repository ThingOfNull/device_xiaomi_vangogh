#!/system/bin/sh
# vangogh bring-up: disarm the boot beacon once the system is actually up.
# Since ADR-027 removed /proc/vg_beacon (replaced by dry-contact recovery),
# exit immediately when the proc node does not exist instead of polling
# pidof every 5 s and flooding SELinux AVC audit logs.
[ -e /proc/vg_beacon ] || exit 0
while :; do
    if [ "$(getprop sys.boot_completed)" = "1" ] && pidof system_server >/dev/null 2>&1; then
        echo 0 > /proc/vg_beacon 2>/dev/null && exit 0
    fi
    sleep 5
done
