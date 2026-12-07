# Experimental Sound Blaster ZxR

The front RCA output, ACM headphones and ACM microphone use the stereo
duplex PCM `hw:CARD=ZxR,DEV=0`. ALSA exposes the rates reported by
each converter in the ZxR Windows traces.

| Endpoint | Sample rates (kHz) | PCM format |
| --- | --- | --- |
| Headphones and front RCA | 44.1, 48, 88.2, 96, 192 | `S16_LE` or 24 valid bits in `S32_LE` |
| Front RCA Direct Stereo (device 1) | 44.1, 48, 88.2, 96, 192 | `S16_LE` or 24 valid bits in `S32_LE` |
| Microphone | 16, 44.1, 48, 88.2, 96 | `S16_LE` or 24 valid bits in `S32_LE` |
| What U Hear (device 2) | 48 | 24 valid bits in `S32_LE` |
| DBpro optical playback (device 4) | 44.1, 48, 88.2, 96 | `S16_LE` or 24 valid bits in `S32_LE` |
| DBpro optical capture (device 3) and rear RCA capture (device 6) | 44.1, 48, 88.2, 96 | 24 valid bits in `S32_LE` |

Playback and capture negotiate independently. For 24-bit audio the
sample occupies the high 24 bits of a 32-bit word. PipeWire can resample
applications to its graph rate. During playback or capture, read
`/proc/asound/ZxR/pcm0p/sub0/hw_params` or
`/proc/asound/ZxR/pcm0c/sub0/hw_params` to see the actual ALSA stream
format. The converter rates describe the host interface. The DSP keeps
its own processing rates, including 16 kHz for the mic voice processor.
The new combinations still need end-to-end testing on the card.

The headphone relay starts in low gain. The hardware Master Playback Volume
starts at -36 dB on a fresh probe and can reach 0 dB. Start with the ACM
knob low when testing because the desktop can restore a saved volume. The
microphone uses analog bias. On a fresh probe, both channels start with
+30 dB pin boost and +3 dB ADC and DSP capture level.
DBPro identity is reported when it responds.

Choose Headphones or Speakers in the desktop sound settings when the
ZxR PipeWire profile is installed, or use `Output Select` in alsamixer.
Speakers routes playback to the front RCA connectors. A fresh driver
probe starts on headphones. Switching between the two processed outputs
briefly mutes playback while the existing PCM stream keeps running.
If the switch and restoration of the previous route both fail, the
driver stops playback. The selected output is reapplied on resume.
If the playback clock cannot be verified at startup or resume, the driver
keeps the outputs muted and continues microphone setup. Once the codec
confirms the mute, select the desired output again with the ALSA
`Output Select` control in alsamixer to retry playback.

`ACM 600 Ohm Gain` switches the headphone relay to high gain for
high-impedance headphones. Set both Master channels to -36 dB or lower
before enabling the switch. The driver briefly disables the headphone
pin during a change. The driver restores the requested gain after resume
or when returning to the headphones. The gain switch is available with
the headphone output.
If a gain change fails, select Off again to retry the pin. After an
output change fails, reselect Headphones to recover the route before
retrying the gain switch. ALSA can replay a saved mixer switch setting
before WirePlumber restores the output level. Save the switch off for
low-impedance headphones.

### Playback SBX and equalizer

Select the ZxR in alsamixer and press F5. `SBX` enables the selected
Surround, Dialog Plus, Smart Volume, Crystalizer and Bass effects on the
stereo playback stream on headphones or front RCA. Each has a switch and
a level. Smart Volume has Normal, Loud and Night modes. Each step on
`FX Bass Crossover (10 Hz)`
adds 10 Hz (1 to 100 on the control, 10 to 1000 Hz). Playback Smart
Volume and Mic Smart Volume are separate.

`EQ` independently enables the pre-gain and ten bands from 31 Hz to
16 kHz, adjustable from -12 to +12 dB in 0.1 dB steps. `EQ Preset`
offers the ten curves from the native Linux Z-series driver. It shows
`Custom` when the bands differ from every preset. SBX and EQ start off
and EQ starts flat. Set Master low before comparing effects that increase
levels. Settings edited while an effect is off take effect when it is
enabled. The driver restores the saved effects before releasing the DSP
output mute on resume. If restoration fails, it tries to bypass all
six effects and logs the error. The controls show the saved settings.
Writing a setting again retries after a transport error. If the RCA
effects cannot be recovered, the driver stops playback and tries to mute
the RCA pin. Select Speakers again to retry the route. DSP effect writes
are sent without an individual acknowledgment.

Multichannel virtualization, Sound Blaster Command headphone profiles and
the audible response of each effect at each host rate remain unverified.

### RCA Direct Stereo

In pavucontrol, stop playback and select **RCA Direct Stereo** in the
**Configuration** tab. Start at a low speaker volume for the first
test. PipeWire applies volume and mute in software for this profile.
The profile selects the RCA destination with the `Direct Output` control.
The normal stereo duplex profile uses hardware Master volume and
offers the Headphones and Speakers ports.

Direct Stereo uses converter `0x06` and bypasses SBX and EQ. Their
controls retain the requested settings for the next processed playback.
Returning to Speakers restores the saved SBX and EQ settings
independently, including an EQ preset with SBX off. The output change
requires the playback stream to prepare again. Explicitly ALSA-linked
streams can also be stopped by the transition. Both Direct profiles
include the microphone. The profile with What U Hear also includes
loopback when PCM 2 is available. The loopback signal during Direct
playback needs hardware validation.

For raw ALSA use, select `Direct Stereo` with `Output Select` and use
`hw:CARD=ZxR,DEV=1`. Direct starts on RCA. Select `Headphones` with
`Direct Output` to use the ACM. The raw Direct PCM is at line level. Reduce the
analog speaker volume or use a software volume control before playing.
Only one playback PCM can open at a time because they share the DMA
descriptor. Use Speakers or Headphones with PCM 0. Select the matching
output before preparing a raw stream. An inactive PCM accepts format
probing for PipeWire and rejects playback until it is selected and prepared.

To check the HDA format while analog audio is playing, read the diagnostic
file for the card's PCI address (replace `0000:06:00.0` as needed):

```sh
sudo cat /sys/kernel/debug/0000:06:00.0/playback_stream_format
```

`prepared_format` is the format chosen by the driver. `converter_format`
is the reply to `GET_STREAM_FORMAT` from the converter bound to playback
(`nid=0x06` in Direct Stereo, `nid=0x02` in other analog modes). For
stereo 24-bit audio at 96 kHz, expect `0x0831` for both. The file requires
debugfs and returns `ENODATA` when no analog stream is prepared.

### DBpro optical playback

The DBpro output is exposed as `hw:ZxR,4` when the daughterboard and its
playback descriptor are detected. The driver wakes and configures the
optical path when a stream is prepared. Setup preserves the requested
`Optical Out Playback Switch` state, including after resume. Select
**Analog Stereo Duplex + Optical Out** in the desktop sound settings
to expose the **Optical Out** sink alongside the analog output.
The profile with microphone only is also available if PCM 2 is absent.

The DBpro capture PCMs require the daughterboard to be detected at probe
and the corresponding HDA input descriptor to be available. The supplied
desktop profiles do not expose these inputs. Open PCM 3 or PCM 6 directly
through ALSA. If the codec no longer responds, capture prepare can fail
while the main codec remains accessible. With no signal on a responsive
optical input, capture supplies silence until a signal is detected.

The receiver sets the listening level. The optical PCM sends stereo
audio directly and supports Dolby Digital (AC-3) and DTS passthrough.
To send a compatible track to an optical receiver:

```sh
ae9-optical-passthrough movie.mkv hw:ZxR,4
```

The tool temporarily suspends the optical sink and opens `hw:ZxR,5` for
the encoded stream. PCM 4 and PCM 5 share one DMA descriptor and can only
be opened one at a time. The driver selects non-audio for PCM 5 without
changing the IEC958 default for PCM 4. Use the script and kernel module
from the same revision. An application using PCM 4 directly with the
IEC958 control must still set the stream type before preparing the stream.

### Microphone

`Mic Gain Capture Volume` adjusts both input pin channels together in
10 dB steps up to +30 dB. `Capture Volume` adjusts the ADC and DSP together in 1 dB
steps from -90 to +9 dB. `Capture Switch` mutes both ADC channels.
The driver reapplies these settings after resume. PipeWire may use
`Capture Volume` for its input slider.

If the codec's audio function group reaches D0 while a microphone widget
remains asleep, the driver starts the headphones and registers the PCMs.
It retries the microphone setup at capture preparation. If the mic is
still unavailable, the headphone-only PipeWire profile remains available.

Select the ZxR in alsamixer and open the capture controls (F4), or show
all controls with F5. `Enable InFX` selects the voice processor. Each
optional effect starts off, so the master alone gives an InFX baseline.

| Control | Setting |
| --- | --- |
| Noise Reduction | Switch and level from 0 to 100, default 10 |
| Acoustic Echo Cancellation | Switch, experimental on the ZxR |
| Mic Smart Volume | Switch and level from 0 to 100, default 74 |
| Voice Focus | Switch and width from 20 to 180 degrees, default 20 |
| Voice Morphing | Independent switch and voice preset, default Neutral |

Voice Morphing can select the voice route with `Enable InFX` off. Its
18 presets are selected through `Voice Morphing Preset` and use the
driver's existing Sound Blaster Command data. The
Neutral coefficients match the ZxR Windows capture. Voice Focus selects
the two-channel voice route observed on the ZxR, with the same host PCM
format. The
[ZxR Sound Blaster Command recording screen](https://support.creative.com/kb/ShowArticle.aspx?sid=200404)
shows these five effect groups.

Settings chosen while capture is idle take effect at the next capture
prepare. A prepared capture applies changes immediately. Route changes
detach and reattach the ADC, including a Focus switch. Noise Reduction
and its level can be compared live with the route left in place. Suspend
preserves the settings and the next capture prepare applies them again.
The mixer shows the requested settings. A saved switch can still show
on if the DSP could not apply the setting during capture prepare.
After a failed route change, repeat the setting or reopen capture. A new
capture cannot start with an unconfirmed route.

For a Noise Reduction comparison, keep `Enable InFX` on and the other
effects off. Compare Noise Reduction off and on at a fixed mic boost and
capture volume. Check echo cancellation separately. The native CA0132
driver hides it on PCI MMIO cards and the ZxR setting needs hardware
validation.

For an optional live mic return to the headphones on PipeWire, run
`wpctl status -n` to find the ZxR microphone source and headphone
sink. Substitute their node names in the command below. These example
names use a ZxR at PCI address `06:00.0`. Start with the headphone knob
low. Stop the return with Ctrl-C.

```sh
pw-loopback -C alsa_input.pci-0000_06_00.0.stereo-fallback \
            -P alsa_output.pci-0000_06_00.0.stereo-fallback \
            --capture-props='node.dont-fallback=true' \
            --playback-props='node.dont-fallback=true'
```

PipeWire carries the microphone signal to the selected output for as
long as the command runs. Use the microphone source here, since feeding
What U Hear into the same output creates a feedback loop.

## What U Hear

What U Hear is the main codec's stereo playback mix exposed as a separate
ALSA capture device, `hw:CARD=ZxR,DEV=2`. The first implementation uses
48 kHz and 24 significant bits in an `S32_LE` container. The PCM has its
own input descriptor, DMA buffer and converter. The ACM playback and
microphone endpoints remain on device 0. The loopback's position in the
playback processing chain and its signal level need hardware validation.

For desktop exposure, stage `config/creative-zxr.conf` in
`/usr/share/alsa-card-profile/mixer/profile-sets/`,
`config/creative-zxr-output.conf` and `config/creative-zxr-direct.conf` in
`/usr/share/alsa-card-profile/mixer/paths/`, and
`config/89-zxr-pipewire.rules` in `/etc/udev/rules.d/` before booting the
ZxR kit. The rule matches the standalone driver only. PipeWire exposes
Headphones and Speakers as two ports on the stereo playback device.
In pavucontrol, select either one under **Output Devices → Port**.
The **Analog Stereo Duplex + What U Hear** profile exposes the mic and
the loopback as separate sources, and the mic-only duplex profile is
available as a fallback. The boot addon and the desktop files are
separate artifacts.

If the udev rule is already installed, the profile and its mixer paths
can also be installed in the corresponding
`~/.config/alsa-card-profile/mixer/` subdirectories. Restart the user
WirePlumber service to apply the updated files in an active session.

For WirePlumber 0.5, install `config/50-ae9-safe-volume.conf` in
`/etc/wireplumber/wireplumber.conf.d/` when setting up the ZxR from source.
It starts new output routes at -36 dB. WirePlumber 0.4 uses
`config/51-ae9-safe-volume.lua` in `/etc/wireplumber/main.lua.d/` for the
same default on all new output routes. WirePlumber can still restore a
previously saved volume.

Build the module for the kernel you intend to boot. The addon below is for
an initramfs-tools image with uncompressed stock audio modules and
`snd_hda_intel` built as a module. It reads the base image and prepends an
early probe in its init-top order, ahead of udev. It packages the already
installed Linux `ctefx.bin` and the matching module dependencies locally.

```sh
kernel=$(uname -r)
scripts/zxr-initramfs-addon.sh "$kernel" "/boot/initrd.img-$kernel" \
    ./snd-hda-codec-creative-ae9.ko /lib/firmware/ctefx.bin \
    /tmp/zxr-acm.cpio
```

For a one-shot boot, add `zxr_acm=0000:06:00.0` to the kernel command
line, using the ZxR's actual PCI address, and load the addon after the
unchanged base initrd with the bootloader. Keep the normal boot entry
available. The address opts in only the selected PCI slot. Both the early
addon and the module accept PCI device `1102:0012` with subsystem
`1102:0010` or `1102:0033`. Both variants require the main HDA codec
subsystem ID `0x11020033` before programming ZxR-specific registers.
The shared PCI subsystem `0010` requires `zxr=<PCI address>` and the
early binding rule. The dedicated PCI subsystem `0033` also has a
module alias. If `zxr=` is supplied, it limits either variant to that slot.
An AE-9 and an enabled AE-7 can bind independently. The early addon
snapshots the installed Creative module options and available AE firmware.
Rebuild it after changing them. The early probe clears its
override after attempting the bind. On failure it releases the slot
for normal modalias probing.

Verify the driver at the chosen PCI address with `lspci -nnk`, then
check the boot log for the ZxR codec, DSP ready marker and PCM
registration. PipeWire should expose a playback and capture endpoint.
At low volume, verify left and right independently on the ACM, verify
the microphone level with speech, and check simultaneous playback and
capture. Boot the ordinary entry again to return to the native driver.
