#!/bin/sh
# stick_fix.sh: the handheld's driver takes each stick's centre from one reading as it boots. When that reading is off, the
# stick reports "fully up" (or another direction) until the next reboot: menus scroll and the player walks by themselves.
# This sees a stored centre that is far from the middle while the stick itself rests near it, and has the driver take the
# centres again. A stick that is held while its centre is right is left alone. Only on the RG CubeXX, where it was tried;
# STICK_FIX=1 tries it on another handheld, STICK_FIX=0 turns it off. It takes a third of a second.
cal=${STICK_CAL:-'/sys/devices/platform/soc/soc@03000000:gpio_keys/adc_cal'}
[ "$STICK_FIX" = 0 ] && exit 0
[ -w "$cal" ] || exit 0
[ "$STICK_FIX" = 1 ] || grep -aqi 'cubexx' /proc/device-tree/model 2>/dev/null || exit 0

# "<time> <axis> <centre> <now>" of the four axes: the driver answers in the kernel's log
readings() {
	cat "$cal" > /dev/null 2>&1
	${STICK_LOG:-dmesg} | sed -n 's/^\[ *\([0-9.]*\)\].*adc\[\([0-9]*\)\]->cal = \([0-9]*\),read=\([0-9]*\).*/\1 \2 \3 \4/p' | tail -n 4
}

before=$(${STICK_LOG:-dmesg} | sed -n '$s/^\[ *\([0-9.]*\)\].*/\1/p')
first=$(readings); sleep 0.3; second=$(readings)
printf '%s\n%s\n' "$first" "$second" | awk -v before="${before:-0}" '
	function far(a, b) { return a > b ? a - b : b - a }
	NF == 4 { n++; if ($1 <= (n > 4 ? last : before)) old = 1; seen[$2]++; if (n == 4) last = $1
	          rest = far($4, 6270); if (rest > 400) held = 1; if (far($3, 6270) > rest + 300) off = 1
	          if (n > 4 && far($4, now[$2]) > 60) held = 1; now[$2] = $4 }
	END { for (axis in seen) axes++; exit !(n == 8 && axes == 4 && !old && off && !held) }' || exit 0
echo 1 > "$cal"
echo "stick_fix: a stick's centre was off, taken again"
