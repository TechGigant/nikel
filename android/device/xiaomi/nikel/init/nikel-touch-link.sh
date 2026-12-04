#!/vendor/bin/sh
# SPDX-License-Identifier: Apache-2.0
# /dev/nikel_touch_inhibited -> the "inhibited" attribute of the touchscreen's input device
# (whichever of the three controllers the kernel found; not its wake-gesture device).
for d in /sys/devices/platform/nikel-ts-prober/touchscreen/input/input*; do
	case "$(cat "$d/name" 2>/dev/null)" in
	""|*Wake*) ;;
	*)
		chown system:system "$d/inhibited"
		ln -sf "$d/inhibited" /dev/nikel_touch_inhibited
		;;
	esac
done
