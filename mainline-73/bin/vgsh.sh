#!/system/bin/sh
# vangogh bring-up: earliest serial lifeline.
# Only when the built-in g_serial owns the UDC (cmdline without vg.nogserial);
# /dev/ttyGS0 then exists ~4 s after kernel start, long before adbd/configfs,
# so an init stall in post-fs can still be debugged on the serial console.
grep -q 'vg.nogserial' /proc/cmdline && exit 0
i=0
while [ ! -c /dev/ttyGS0 ] && [ $i -lt 120 ]; do
    sleep 0.5
    i=$((i + 1))
done
[ -c /dev/ttyGS0 ] || exit 0
while [ -c /dev/ttyGS0 ] && ! grep -q 'vg.nogserial' /proc/cmdline; do
    /system/bin/sh -i < /dev/ttyGS0 > /dev/ttyGS0 2>&1
done
