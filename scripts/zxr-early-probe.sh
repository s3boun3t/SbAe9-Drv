#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Called with a PCI address by udev, or without arguments by the addon.
set -f

log()
{
	printf '<6>zxr-acm: %s\n' "$*" > /dev/kmsg
}

read -r cmdline < /proc/cmdline
bdf=
d0_wait=0
case "$#" in
	0) opt=zxr_acm ;;
	1) opt=snd_hda_codec_creative_ae9.zxr ;;
	*) exit 2 ;;
esac
for arg in $cmdline; do
	case "$arg" in
		"$opt"=*) bdf=${arg#*=} ;;
		zxr_d0_wait=0|zxr_d0_wait=1)
			[ "$#" -ne 0 ] || d0_wait=${arg#*=}
			;;
		snd_hda_codec_creative_ae9.zxr_d0_wait=0|snd_hda_codec_creative_ae9.zxr_d0_wait=1)
			[ "$#" -ne 1 ] || d0_wait=${arg#*=}
			;;
	esac
done
[ "$#" -eq 0 ] || [ "$1" = "$bdf" ] || exit 0
case "$bdf" in
	[0-9a-f][0-9a-f][0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f].[0-7]) ;;
	*) exit 0 ;;
esac

device=/sys/bus/pci/devices/$bdf
override=$device/driver_override
driver=snd-hda-codec-creative-ae9
module=snd_hda_codec_creative_ae9

if [ ! -w "$override" ] || [ -L "$device/driver" ]; then
	log "$bdf absent or already bound; skipping"
	exit 0
fi
if [ "$(cat "$device/vendor")" != 0x1102 ] ||
   [ "$(cat "$device/device")" != 0x0012 ] ||
   [ "$(cat "$device/subsystem_vendor")" != 0x1102 ]; then
	log "$bdf does not match the expected PCI IDs; skipping"
	exit 0
fi
case "$(cat "$device/subsystem_device")" in
	0x0010|0x0033) ;;
	*) log "$bdf does not match a ZxR PCI subsystem ID; skipping"; exit 0 ;;
esac
case "$(cat "$override")" in
	''|'(null)') ;;
	*) log "$bdf already has a driver override; skipping"; exit 0 ;;
esac
loaded=0
if [ -d "/sys/module/$module" ]; then
	loaded=1
	if [ "$(cat "/sys/module/$module/parameters/zxr" 2>/dev/null)" != "$bdf" ]; then
		log "loaded module did not opt in to $bdf; leaving it alone"
		exit 0
	fi
fi

clear_override()
{
	[ "$(cat "$override" 2>/dev/null)" = "$driver" ] || return 0
	if ! printf '\n' > "$override"; then
		log "could not clear driver override for $bdf"
		return 1
	fi
}

trap clear_override EXIT
if ! printf '%s\n' "$driver" > "$override"; then
	log "could not set driver override for $bdf"
	exit 0
fi

log "starting ZxR probe at $bdf (zxr_d0_wait=$d0_wait)"
if [ "$loaded" = 1 ]; then
	printf '%s\n' "$bdf" > /sys/bus/pci/drivers_probe
elif [ "$#" -eq 1 ]; then
	# If modules-load registered the driver in the meantime, it might
	# have missed this override. Reprobe only when that module opted in.
	if ! /sbin/modprobe --first-time -b "$module" "zxr=$bdf" "zxr_d0_wait=$d0_wait" &&
	   [ ! -L "$device/driver" ] &&
	   [ "$(cat "/sys/module/$module/parameters/zxr" 2>/dev/null)" = "$bdf" ]; then
		printf '%s\n' "$bdf" > /sys/bus/pci/drivers_probe
	fi
else
	modprobe -C /zxr-acm/options.conf -d /zxr-acm "$module" "zxr=$bdf" "zxr_d0_wait=$d0_wait"
fi
bound=$(readlink "$device/driver" 2>/dev/null)
if [ "${bound##*/}" = "$driver" ]; then
	log "ZxR driver bound to $bdf"
else
	log "ZxR probe failed at $bdf; continuing native boot"
	# If HDA is already registered, its modalias load alone will not
	# reprobe this device. Release the override before requesting a probe.
	if [ "$#" -eq 1 ]; then
		clear_override || exit 1
		trap - EXIT
		[ -L "$device/driver" ] ||
			printf '%s\n' "$bdf" > /sys/bus/pci/drivers_probe
	fi
fi
