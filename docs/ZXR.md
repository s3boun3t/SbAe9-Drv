# Experimental Sound Blaster ZxR

The ZxR code is compiled into `snd-hda-codec-creative-ae9`. It is off
unless the module gets `zxr=<PCI address>` and the selected unbound PCI
function is handed to the driver before the native HDA driver binds it.
The supported candidates are PCI `1102:0012`, subsystem `1102:0010` or
`1102:0033`. Both require the main HDA codec subsystem ID `0x11020033`.
The ZxR adds no PCI module alias. The AE-7 and AE-5 / AE-5 Plus keep their own `ae7=` and `ae5=`
options.

## Source build and boot

The review candidate uses module version `0.15.1-zxr1`. RPM specs expect
the local archive `SbAe9-Drv-0.15.1-zxr1.tar.gz` with that directory
prefix, generated from the exact integration commit. Its RPM version
`0.15.1~zxr1` and Debian version `0.15.1~zxr1` sort before the upstream
release; the DKMS module version follows the C definition. RPM builds
need verification on the target distributions. The temporary boot addon
is the procedure for qualification.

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
resulting addon after the base initrd on an experimental boot entry and set `zxr_acm=<PCI address>` on
the experimental boot entry. The early probe uses that address for
`zxr=` and passes through `zxr_d0_wait=0` or `zxr_d0_wait=1` when supplied.
The hand-over helper retains the PCI override even if probe fails.
Check the bound function's read-only `dma_state` attribute: only
`active` indicates a usable probe. A retained or faulted binding, or an
unbound function with the override set, must be left alone for recovery.
To return to the native driver, shut down and power off completely, then
boot the original entry without the addon and without either ZxR slot
option. Never clear the override or force an unbind on an unconfirmed
DMA fence. Follow the common detachment procedure for an ordinary unload.

The packages install the ZxR PipeWire profile and short labels. For a
source installation, `config/89-zxr-pipewire.rules` selects
`config/creative-zxr.conf` when the ZxR is bound to this driver. Install
the rule under the distribution's udev rules directory, the profile
under the ALSA card profile `mixer/profile-sets` directory and the three
`creative-zxr-*.conf` paths under `mixer/paths`. Install
`config/90-zxr-iec958.conf` under `/etc/alsa/conf.d` before using the
optical profile. With WirePlumber 0.5 or
later, install `config/61-zxr-names.conf` under `wireplumber.conf.d`.
Use the analog 5.1 profile with the speaker route in DSP mode.

## PCM and capture

The ZxR uses the common BDL builder: all entries end at 4 KiB bus
address boundaries or period ends. The previously advertised period and
buffer ranges remain. Capture uses the common LPIB correction; the first
5 ms of new microphone and What U Hear recordings are cleared before
ALSA receives them, including with S16_LE and short capture rings.
DBpro captures use position correction without this initial blank.
The Direct start changes for the AE series do not apply to the ZxR.
PCM 1 uses the ZxR clock and GPIO 4 for the 192 kHz range. Check
the start of each track at 44.1, 48, 88.2, 96 and 192 kHz both at
the same rate and after switching rates.

| PCM device | Path |
| --- | --- |
| 0 | Processed playback (ACM or speakers) and ACM mic |
| 1 | Direct Stereo playback |
| 2 | What U Hear capture, when a third input descriptor exists |
| 3 | DBpro optical input, if present |
| 4 | DBpro optical PCM output, if present and a separate output descriptor is free |
| 5 | DBpro encoded passthrough (S16_LE) sharing PCM 4's DMA |
| 6 | DBpro rear RCA input, if present and a fourth input descriptor exists |

For a receiver that supports Dolby Digital and DTS, select the profile
with Optical Output and choose the ZxR optical sink in the player. Enable
S/PDIF passthrough for the supported codecs. WirePlumber advertises PCM,
AC-3 and DTS on that sink. PipeWire uses the `iec958_zxr` ALSA alias,
which selects PCM 4 for stereo and PCM 5 for encoded streams. The two
devices share one DMA channel. Stop playback before testing another path.

On release or re-prepare of PCM 5, the driver disables the optical pin
and converter after stopping DMA. The next prepare sets up the output
again. The WirePlumber rule sets `node.pause-on-idle = true` on the ZxR
optical output. This stops playback when the sink goes idle, avoiding
repeated underruns while waiting for suspension. With Plex playing AC-3
on Logitech Z906 speakers, playback paused silently and resumed with
Dolby Digital decoding. DTS pause and resume still need receiver testing.

Use `ae-optical-passthrough FILE hw:ZxR,4` with a connected receiver and
an identified DBpro. The explicit device selects the same IEC958 control
used by the AE-series tool. PCM 5 also supports raw IEC61937. The optical
mirror uses the shared binding mechanism for stereo through 96 kHz when
its switch is enabled and no independent optical PCM is configured. With DBpro
absent the analog profiles work independently of the optional optical
mapping. The DBpro capture and optical playback devices are registered
only at probe; attaching the board after probe needs a new probe for
missing PCMs. The existing wake/recovery paths handle a registered DBpro
that has gone to sleep or stopped answering.

The Master starts at -36 dB on a fresh probe. The packaged per-card
route default applies on WirePlumber 0.5.14 and later; earlier 0.5 versions
use the global default. Saved ALSA and WirePlumber values can override
both. Check the actual volume and mute before starting playback. The
Direct Stereo PCM uses software volume; Master Playback Switch also
controls its pin. Raw ALSA clients on PCM 1 must control their sample level.
PCM 0 cannot bind the Direct DAC. An inactive playback endpoint may be
prepared for ACP probing without a converter binding; it refuses START
until the output is selected and prepare is repeated. A Direct stream
invalidated when changing to DSP above 96 kHz requires new hw_params or
close. The ACM Gain Applied control reports the last confirmed relay
state (Unknown, Low, or High), independently of the stored gain request.

The `direct-stereo` mapping exposes RCA and ACM headphones as two ports
on PCM 1. RCA has the higher priority. The two paths select `Direct Stereo`
and set `Direct Output` to `Speakers` or `Headphones`. Check the shared
software level before switching. A restored port or level can override
the default. Verify both ports and the active route on the target system.

The optional DBpro input profiles can be selected independently of the
other DBpro devices. Profile probing and saved volume restoration still
need hardware validation with ACP and WirePlumber. The 5.1 What U Hear
layout and optional speaker polarity, crossover and subwoofer gain are
experimental; receiver compatibility and effect response need measurement.

The ZxR debugfs directory is named by its PCI address. The `state` and
`jack` files, read-only command whitelist and the common 0.15 `router`
dump are available. Close all streams before reading `router` on a ZxR;
the read is refused or stopped if the card is busy or stops answering.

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
