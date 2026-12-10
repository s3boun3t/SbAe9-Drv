# Experimental Sound Blaster ZxR

The ZxR code is compiled into `snd-hda-codec-creative-ae9`. It is off
unless the module gets `zxr=<PCI address>` and the selected unbound PCI
function is handed to the driver before the native HDA driver binds it.
The supported candidates are PCI `1102:0012`, subsystem `1102:0010` or
`1102:0033`. Both require the main HDA codec subsystem ID `0x11020033`.
The ZxR adds no PCI module alias. The AE-7 still uses its own `ae7=` option.

## Source build and boot

Use the source DKMS installer or a DKMS package built from this branch.
For the default Linux firmware path, the ZxR uses `ctefx.bin` from the
distribution's `linux-firmware` package.

### udev hand-over

The packages install `01-zxr-override.rules` and its helper. For a source
installation, place `config/01-zxr-override.rules` in the udev rules
directory and install `scripts/zxr-early-probe.sh` as the executable
`/usr/lib/udev/zxr-handover`.

On the boot entry for the experimental driver, pass
`snd_hda_codec_creative_ae9.zxr=<PCI address>` on the kernel command line.
The installed module for that kernel must support the `zxr` parameter.
To carry over an explicit D0 wait, add
`snd_hda_codec_creative_ae9.zxr_d0_wait=1` on the same entry. Boot entries
without the slot parameter leave the ZxR to the usual driver selection.

At the PCI add event, the helper attempts the hand-over before udev's
modalias loader for that device. Another PCI event can still load
`snd_hda_intel` first. The helper leaves an already-bound card alone.
This path needs only the base initrd if the card is unbound when the
helper runs. If the native driver consistently wins the bind at boot,
use the early-boot addon below.

### Optional early-boot addon

For initramfs-tools systems with modular HDA,
`scripts/zxr-initramfs-addon.sh` can package the built `.ko`
and the firmware alongside the existing boot image. The Debian package
ships the script and its early-probe companion in
`/usr/share/creative-ae9/zxr/`. If the kernel ships compressed audio
dependencies, the builder uses the matching `zstd`, `xz` or `gzip` tool
and puts uncompressed copies in the addon.
Pass the target kernel release, the base initrd, the built module,
`/lib/firmware/ctefx.bin`, and an output path to the script. Load the
resulting addon after the base initrd and set `zxr_acm=<PCI address>` on
the experimental boot entry. The early probe uses that address for
`zxr=` and passes through `zxr_d0_wait=0` or `zxr_d0_wait=1` when supplied.

The packages install the ZxR PipeWire profile and short labels. For a
source installation, `config/89-zxr-pipewire.rules` selects
`config/creative-zxr.conf` when the ZxR is bound to this driver. Install
the rule under the distribution's udev rules directory, the profile
under the ALSA card profile `mixer/profile-sets` directory and the two
`creative-zxr-*.conf` paths under `mixer/paths`. With WirePlumber 0.5 or
later, install `config/61-zxr-names.conf` under `wireplumber.conf.d`.
Use the analog 5.1 profile with the speaker route in DSP mode.

## Hardware validation

Record the build commit, kernel, PCI and codec subsystem IDs, and whether
DBpro is present. For each of the following, record what worked, failed,
or could not be exercised.

- DKMS installation, cold boot, warm reboot and suspend/resume.
- ACM headphone and front RCA playback at each advertised rate, switching
  outputs under playback, Direct mode and playback effects.
- ACM microphone capture, including 48 kHz, simultaneous playback and
  capture, input effects and What U Hear.
- DBpro optical playback and capture, line capture and encoded passthrough
  when a compatible receiver is available.

The earlier ZXR fork tests are evidence for their build. This branch needs
its own runs on both contributors' cards. The AE-9 and AE-7 regression
comparison belongs to the upstream card test campaign.
