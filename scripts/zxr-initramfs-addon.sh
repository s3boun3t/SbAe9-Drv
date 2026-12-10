#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build a standalone initramfs-tools addon for one experimental boot.
set -euo pipefail

if (( $# != 5 )); then
	echo "Usage: $0 KERNEL BASE_INITRD ZXR_MODULE CTEFX_BIN OUTPUT_CPIO" >&2
	exit 2
fi
kernel=$1
base=$(realpath -e -- "$2")
module=$(realpath -e -- "$3")
firmware=$(realpath -e -- "$4")
output=$(realpath -m -- "$5")
scripts=$(dirname -- "$(realpath -- "$0")")
driver=snd-hda-codec-creative-ae9

[[ $(modinfo -F vermagic "$module") == "$kernel "* ]]
depends=$(modinfo -F depends "$module" | tr "," "\n" | LC_ALL=C sort)
[[ $depends == "$(printf '%s\n' snd snd-hda-core snd-pcm)" ]]
module_firmware=$(modinfo -F firmware "$module")
module_params=$(modinfo -F parm "$module")
grep -qx 'ctefx.bin' <<< "$module_firmware"
grep -q '^zxr:' <<< "$module_params"
[[ -s "$firmware" && ! -e "$output" ]]

scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
mkdir "$scratch/base"
TMPDIR="$scratch" unmkinitramfs "$base" "$scratch/base"
root="$scratch/base"
if [[ -f $root/main/scripts/init-top/ORDER ]]; then
	root="$root/main"
fi
order="$root/scripts/init-top/ORDER"
grep -q '^/scripts/init-top/udev ' "$order"
[[ $(readlink "$root/lib") == usr/lib ]]

overlay="$scratch/overlay"
install -d -m 0755 "$overlay/zxr-acm" "$overlay/scripts/init-top" \
	"$overlay/usr/lib/firmware"
{
	printf '/zxr-acm/probe || true\n'
	cat "$order"
} > "$overlay/scripts/init-top/ORDER"
install -m 0755 "$scripts/zxr-early-probe.sh" "$overlay/zxr-acm/probe"
tree="$overlay/zxr-acm"
modules="$tree/lib/modules/$kernel"
install -d "$modules"
install -m 0644 "$module" "$modules/$driver.ko"
# Use kmod to interpret the host's enabled/parked AE options at early probe.
modprobe -c | awk '
	{ name = $2; gsub(/-/, "_", name) }
	name ~ /^(snd_hda_codec_creative_ae9|soundcore|snd|snd_timer|snd_pcm|snd_hda_core)$/ {
		if ($1 == "blacklist" || ($1 == "install" &&
		    (name == "snd_hda_codec_creative_ae9" || $3 ~ /(^|\/)(true|false)$/))) {
			print "Early probe conflicts with local kmod policy for " $2 > "/dev/stderr"
			exit 1
		}
		if ($1 == "options") print
	}' > "$tree/options.conf"
# A companion AE card can probe as soon as kmod registers the PCI driver.
for image in ctefx-desktop.bin ctefx-ae9-overlay.bin; do
	for prefix in creative-ae9/ ""; do
		path="/lib/firmware/$prefix$image"
		if [[ -f $path ]]; then
			install -Dm 0644 "$path" "$overlay/usr/lib/firmware/$prefix$image"
		fi
	done
done
install -m 0644 "$firmware" "$overlay/usr/lib/firmware/ctefx.bin"

for name in soundcore snd snd-timer snd-pcm snd-hda-core; do
	file=$(modinfo -k "$kernel" -F filename "$name")
	target="$modules/$name.ko"
	if [[ $file != /lib/modules/"$kernel"/kernel/* ]]; then
		echo "Unexpected module path for $name: $file" >&2
		exit 1
	fi
	case $file in
		*/"$name.ko") install -m 0644 "$file" "$target" ;;
		*/"$name.ko.zst") zstd -dc -- "$file" > "$target" ;;
		*/"$name.ko.xz") xz -dc -- "$file" > "$target" ;;
		*/"$name.ko.gz") gzip -dc -- "$file" > "$target" ;;
		*) echo "Unsupported module format for $name: $file" >&2; exit 1 ;;
	esac
	[[ $(modinfo -F vermagic "$target") == "$kernel "* ]]
done
for metadata in modules.order modules.builtin modules.builtin.modinfo; do
	touch "$modules/$metadata"
done
depmod -b "$tree" "$kernel"

(
	cd "$overlay"
	find scripts/init-top/ORDER usr/lib/firmware zxr-acm -print0 |
		LC_ALL=C sort -z | cpio --null --quiet -o -H newc --owner=0:0
) > "$scratch/addon.cpio"
# noclobber also protects an output created while the archive was being built.
(set -o noclobber; cat "$scratch/addon.cpio" > "$output")
