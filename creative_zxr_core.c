// SPDX-License-Identifier: GPL-2.0-or-later
// ZxR board hooks for the shared CA0132 controller driver.
// ZxR sequences adapted from Linux v7.3.3 sound/hda/codecs/ca0132.c.
// Copyright (c) 2011 Creative Technology Ltd. (original CA0132 code)

#include <linux/bitfield.h>
#include <linux/iopoll.h>
#include <linux/sizes.h>
#include <sound/hda_verbs.h>
#include "ca0132_regs.h"

MODULE_INFO(zxr_revision, "22");

#define ZXR_CODEC_ID		0x11020011
#define ZXR_CODEC_SUBSYS	0x11020033
#define ZXR_DBPRO_SUBSYS	0x1102003f
#define ZXR_FRONT_PIN		0x0b
#define ZXR_REAR_HP_PIN		0x0f
#define ZXR_ACM_HP_PIN		0x10
#define ZXR_CENTER_LFE_PIN	0x10	/* same widget as the ACM headphone pin */
#define ZXR_REAR_SURR_PIN	0x11
#define ZXR_MIC_PIN		0x12
#define ZXR_DAC			0x02
#define ZXR_ACM_PIN_DAC		0x03	/* ZxR center/LFE DAC */
#define ZXR_REAR_DAC		0x04	/* ZxR rear surround DAC */
#define ZXR_DIRECT_DAC		0x06
#define ZXR_DECODE_LOOP		0x0c
#define ZXR_ADC			0x07
#define ZXR_WUH_PIN		0x13
#define ZXR_WUH_CONN		0x0a
#define ZXR_SR_16		0x04
#define ZXR_SR_44_1		0x08
#define ZXR_SR_48		0x09
#define ZXR_SR_88_2		0x0a
#define ZXR_SR_96		0x0b
#define ZXR_SR_192		0x0e
#define ZXR_ROUTE_WORDS		256
#define ZXR_VOLUME_MAX		0x5a /* 0 dB, 1 dB per step */
#define ZXR_VOLUME_DEFAULT	(ZXR_VOLUME_MAX - 36)
#define ZXR_GPIO_CTL		0x320
#define ZXR_HP_GAIN_PIN		1
#define ZXR_GPIO_CMD_MASK	(GENMASK(3, 0) | BIT(8))
/*
 * Pin-sense bit 31 is the HDA presence-detect bit. The ACM jack is sampled
 * three times 10 ms apart and the majority is reported, so a single noisy
 * read cannot flip the read-only "Headphone Jack" control. A delayed work
 * polls it every 250 ms and notifies the control on a change, so the
 * getter only reads the cache and never sleeps under zxr_mutex.
 */
#define ZXR_PIN_SENSE_PRESENT	BIT(31)
#define ZXR_JACK_PIN		ZXR_ACM_HP_PIN
#define ZXR_JACK_SAMPLES	3
#define ZXR_JACK_SAMPLE_US	10000
#define ZXR_JACK_SAMPLE_US_MAX	12000
#define ZXR_JACK_CACHE_MS	250
#define ZXR_HEADPHONE_PIN_ON	(AC_PINCTL_OUT_EN | AC_PINCTL_HP_EN)
#define ZXR_CAPTURE_ZERO_DB	0x5a
#define ZXR_CAPTURE_MAX		0x63 /* +9 dB */
#define ZXR_LINE_IN_ADC		0x08 /* DBpro RCA line-in converter */
#define ZXR_LINE_IN_PIN		0x11 /* DBpro RCA line-in pin (codec 2) */
/*
 * ADC 0x08's input-amp register (caps 0x00031700: offset 0, 23 steps of
 * 0.75 dB) reads back exactly what is written but is not in the RCA audio
 * path: the captured level is identical at every step. Pin 0x11 has no
 * amp, so only its input enable is a real control (the mute switch).
 */
#define ZXR_LINE_IN_PIN_ON	(AC_PINCTL_IN_EN | AC_PINCTL_VREF_80)
#define ZXR_MIC_BOOST_MAX	3 /* +30 dB */

static bool zxr_d0_wait;
module_param(zxr_d0_wait, bool, 0444);
MODULE_PARM_DESC(zxr_d0_wait,
		 "ZxR: wait 2000 ms after D0 on initial probe (diagnostic)");

/*
 * Windows routes the Mixer/Playback "Speakers" slider through the DSP
 * (module 0x32, requests 2/3/4, float dB) and keeps the DAC amp at unity.
 * Our default keeps the long-standing DAC-amp path; this option selects the
 * Windows path for an A/B on hardware.
 */
static bool zxr_dsp_volume;
module_param(zxr_dsp_volume, bool, 0644);
MODULE_PARM_DESC(zxr_dsp_volume,
		 "ZxR: Master volume through the DSP 0x32 block like Windows (default: DAC amp)");

/* Diagnostic for the DAC-amp vs DSP-volume A/B: log the gain the Master
 * value maps to and read the three DAC amps back from the codec. */
static bool zxr_volume_debug;
module_param(zxr_volume_debug, bool, 0644);
MODULE_PARM_DESC(zxr_volume_debug,
		 "ZxR: log the applied Master gain and the DAC amp readback");
static int zxr_dsp_spk_volume(struct creative_chip *chip,
			      const u8 volume[2]);

/*
 * Direct Stereo follows the output that was selected before it: Headphones
 * routes converter 0x06 to the ACM pin 0x10 (DAC2PORT 0x21, headphone relay),
 * Speakers keeps the front RCA pin 0x0b (DAC2PORT 0x24). This is decided at
 * the Direct transition and kept until the next one, so the pin that carries
 * a Direct stream is always known when the route is torn down.
 */
static u8 zxr_direct_pin(struct creative_chip *chip)
{
	return chip->zxr_direct_hp ? ZXR_ACM_HP_PIN : ZXR_FRONT_PIN;
}

static int zxr_read(struct creative_chip *chip, u8 cad, u8 nid, u16 verb,
		    u16 value, u32 *response)
{
	int err = creative_ae9_corb_send_verb_sync(chip,
				creative_ae9_verb(cad, nid, verb, value), response);

	if (err)
		return err;
	return *response == U32_MAX ? -EIO : 0;
}

static int zxr_write(struct creative_chip *chip, u8 nid, u16 verb, u16 val)
{
	u32 response;

	return zxr_read(chip, ZXR_MAIN_CAD, nid, verb, val, &response);
}

static int zxr_chip_verb(struct creative_chip *chip, u16 verb, u8 val)
{
	return zxr_write(chip, WIDGET_CHIP_CTRL, verb, val);
}

/* Defined in creative_zxr_seq.c; used by the Master mute below. */
static int zxr_set_output_pin(struct creative_chip *chip, u8 nid, u16 mode);
static int zxr_enable_acm_hp_pins(struct creative_chip *chip, bool direct);
static int zxr_enable_rca_pins(struct creative_chip *chip, bool direct);

static int zxr_codec_id(struct creative_chip *chip, u8 cad, u32 *ssid)
{
	u32 vendor;
	int err;

	err = zxr_read(chip, cad, 0, AC_VERB_PARAMETERS, AC_PAR_VENDOR_ID,
		       &vendor);
	if (err || vendor != ZXR_CODEC_ID)
		return err ?: -ENODEV;
	err = zxr_read(chip, cad, 0, AC_VERB_PARAMETERS, AC_PAR_SUBSYSTEM_ID,
		       ssid);
	if (!err && *ssid)
		return 0;
	return zxr_read(chip, cad, 1, AC_VERB_GET_SUBSYSTEM_ID, 0, ssid);
}

/*
 * Is the DBpro on the HDA link? STATESTS keeps a bit for every codec the
 * controller has seen, and is set when one connects after boot. The bit is
 * sticky, so a codec that disappears without a bus reset still shows here:
 * a verb timeout is what tells the capture path that it is really gone.
 */
static bool zxr_dbpro_present(struct creative_chip *chip)
{
	u16 statests;

	if (READ_ONCE(chip->codec_mask) & BIT(ZXR_DBPRO_CAD))
		return true;
	if (!chip->corb_buf || pci_dev_is_disconnected(chip->pci) ||
	    creative_ae9_dead(chip))
		return false;
	statests = creative_hda_readw(chip, AZX_REG_STATESTS);
	if (statests == U16_MAX || !(statests & BIT(ZXR_DBPRO_CAD)))
		return false;
	WRITE_ONCE(chip->codec_mask,
		   READ_ONCE(chip->codec_mask) | BIT(ZXR_DBPRO_CAD));
	WRITE_ONCE(chip->zxr_dbpro_hotplug, chip->zxr_dbpro_hotplug + 1);
	dev_info(chip->dev, "ZxR: DBpro connected (STATESTS %#06x)\n",
		 statests);
	return true;
}

/*
 * Confirm that the DBpro is present, wake its audio function group, and
 * identify it if probe/resume could not do so while it was asleep. The
 * capture path (creative_ae9_xcap_prepare) calls this before every
 * optical/line-in prepare, which also picks up a late hotplug. Returns
 * -ENODEV when it is absent or does not answer, so capture fails cleanly
 * instead of hanging on a dead codec address.
 */
int creative_zxr_dbpro_ready(struct creative_chip *chip)
{
	bool stayed_asleep = false;
	ktime_t deadline;
	unsigned int tries;
	u32 ssid = 0, generation;
	unsigned long flags;
	int err;

	if (!chip->corb_buf || pci_dev_is_disconnected(chip->pci) ||
	    creative_ae9_dead(chip) || READ_ONCE(chip->unloading))
		return -ENODEV;
	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	generation = chip->zxr_dbpro_generation;
	err = chip->zxr_dbpro_quiescing ? -EBUSY : 0;
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
	if (err)
		return err;
	if (!zxr_dbpro_present(chip)) {
		WRITE_ONCE(chip->zxr_dbpro_gone, chip->zxr_dbpro_gone + 1);
		return -ENODEV;
	}

	/* Its AFG can still be in D3 after a reload, resume or hotplug. */
	deadline = ktime_add_ms(ktime_get(), 2000);
	err = creative_zxr_wake_dbpro_node(chip, 0x01, deadline,
					   &stayed_asleep);
	if (err) {
		dev_warn_ratelimited(chip->dev,
				     "ZxR: DBpro did not wake (%d); capture needs it\n",
				     err);
		WRITE_ONCE(chip->zxr_dbpro_gone, chip->zxr_dbpro_gone + 1);
		return -ENODEV;
	}

	if (READ_ONCE(chip->zxr_dbpro_unresponsive) ||
	    !(READ_ONCE(chip->codec_ok_mask) & BIT(ZXR_DBPRO_CAD))) {
		/* A just-woken codec can need another try to answer its ID. */
		for (tries = 0; tries < 5; tries++) {
			err = zxr_codec_id(chip, ZXR_DBPRO_CAD, &ssid);
			if (!err && ssid == ZXR_DBPRO_SUBSYS)
				break;
			if (tries < 4)
				msleep(20);
		}
		if (err || ssid != ZXR_DBPRO_SUBSYS) {
			dev_warn_ratelimited(chip->dev,
					     "ZxR: DBpro awake but not identified (%d, SSID %#010x)\n",
					     err, ssid);
			WRITE_ONCE(chip->zxr_dbpro_gone,
				   chip->zxr_dbpro_gone + 1);
			return -ENODEV;
		}
		WRITE_ONCE(chip->codec_ok_mask,
			   READ_ONCE(chip->codec_ok_mask) |
			   BIT(ZXR_DBPRO_CAD));
		dev_info(chip->dev,
			 "ZxR: DBpro confirmed (SSID %#010x)\n", ssid);
	}
	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	if (generation != chip->zxr_dbpro_generation || chip->zxr_dbpro_quiescing) {
		spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
		return -EAGAIN;
	}
	WRITE_ONCE(chip->zxr_dbpro_unresponsive, false);
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
	WRITE_ONCE(chip->zxr_dbpro_wakes, chip->zxr_dbpro_wakes + 1);
	return 0;
}

static int zxr_identify(struct creative_chip *chip)
{
	u32 ssid = 0;
	int err;

	err = zxr_codec_id(chip, ZXR_MAIN_CAD, &ssid);
	if (err || ssid != ZXR_CODEC_SUBSYS) {
		dev_err(chip->dev, "ZxR: main codec rejected (SSID %#010x)\n", ssid);
		return err ?: -ENODEV;
	}
	chip->codec_ok_mask = BIT(ZXR_MAIN_CAD);
	chip->zxr_codec_valid = true;
	dev_info(chip->dev, "ZxR: main codec confirmed (SSID %#010x)\n", ssid);

	/*
	 * Wake the DBpro before reading its identity: after a reload, resume
	 * or a cold probe its AFG can be in D3 and its vendor/subsystem reads
	 * then fail, which used to leave codec_ok_mask without bit 2 and the
	 * capture PCMs unregistered for the whole session.
	 */
	if (!zxr_dbpro_present(chip))
		return 0;
	err = creative_zxr_dbpro_ready(chip);
	if (err)
		dev_warn(chip->dev,
			 "ZxR: DBpro present but not ready (%d); capture will retry\n",
			 err);
	return 0;
}

static int zxr_set_dac_volume(struct creative_chip *chip, u8 nid,
			      const u8 volume[2])
{
	u8 mute = chip->zxr_muted ? AC_AMP_MUTE : 0;
	int err;

	/*
	 * Master Playback Switch is the DAC amp mute bit on the two channels,
	 * not a DSP request: the gain word keeps the stored Master volume so
	 * unmuting restores the same level without a volume round-trip.
	 */
	err = zxr_write(chip, nid, AC_VERB_SET_AMP_GAIN_MUTE,
			AC_AMP_SET_OUTPUT | AC_AMP_SET_LEFT | mute | volume[0]);
	return err ?: zxr_write(chip, nid, AC_VERB_SET_AMP_GAIN_MUTE,
				AC_AMP_SET_OUTPUT | AC_AMP_SET_RIGHT | mute |
				volume[1]);
}

static void zxr_volume_dump(struct creative_chip *chip, const char *when,
			    const u8 volume[2])
{
	static const u8 nids[] = { ZXR_DAC, ZXR_ACM_PIN_DAC, ZXR_REAR_DAC };
	unsigned int i;

	if (!zxr_volume_debug)
		return;
	dev_info(chip->dev,
		 "ZxR volume %s: mode=%s raw=%u,%u muted=%d dsp_db=%+d,%+d\n",
		 when, zxr_dsp_volume ? "dsp" : "dac", volume[0], volume[1],
		 chip->zxr_muted, (int)volume[0] - ZXR_VOLUME_MAX,
		 (int)volume[1] - ZXR_VOLUME_MAX);
	for (i = 0; i < ARRAY_SIZE(nids); i++) {
		u32 left = U32_MAX, right = U32_MAX;
		int err;

		err = zxr_read(chip, ZXR_MAIN_CAD, nids[i],
			       AC_VERB_GET_AMP_GAIN_MUTE,
			       AC_AMP_GET_OUTPUT | AC_AMP_GET_LEFT, &left);
		err = err ?: zxr_read(chip, ZXR_MAIN_CAD, nids[i],
				      AC_VERB_GET_AMP_GAIN_MUTE,
				      AC_AMP_GET_OUTPUT | AC_AMP_GET_RIGHT,
				      &right);
		if (err)
			dev_info(chip->dev, "ZxR volume %s: nid %02x read %d\n",
				 when, nids[i], err);
		else
			dev_info(chip->dev,
				 "ZxR volume %s: nid %02x amp L=%#x R=%#x\n",
				 when, nids[i], left, right);
	}
}

/*
 * Direct Stereo bypasses the processed DACs, so Master Playback Switch has
 * to mute its analog pin too. Outside Direct the pin belongs to the
 * Headphones/Speakers route and the DAC amp mute already covers it.
 * Called from the Master put and the Direct Output/bind sync points; a
 * plain volume write must never change the Direct pin state.
 */
static void zxr_output_valid(struct creative_chip *chip, bool valid);
static void zxr_force_amps_off(struct creative_chip *chip);
static int zxr_mute_pins(struct creative_chip *chip);

static void zxr_level_invalid(struct creative_chip *chip)
{
	zxr_output_valid(chip, false);
	creative_zxr_stop_playback(chip, true);
	zxr_mute_pins(chip);
	zxr_force_amps_off(chip);
}

static int zxr_set_direct_mute(struct creative_chip *chip)
{
	if (chip->zxr_output != ZXR_DIRECT || !chip->zxr_output_valid)
		return 0;
	if (chip->zxr_muted)
		return zxr_set_output_pin(chip, zxr_direct_pin(chip), 0);
	return chip->zxr_direct_hp ? zxr_enable_acm_hp_pins(chip, true) :
				     zxr_enable_rca_pins(chip, true);
}

static bool zxr_speakers_use_rear(struct creative_chip *chip)
{
	return chip->zxr_speaker_cfg >= ZXR_SPK_4_0;
}

static int zxr_set_route_volume(struct creative_chip *chip, const u8 volume[2],
				enum zxr_output output)
{
	u8 unity[2] = { ZXR_VOLUME_MAX, ZXR_VOLUME_MAX };
	const u8 *dac_volume = zxr_dsp_volume ? unity : volume;
	int err = 0;

	zxr_volume_dump(chip, "before", volume);
	if (zxr_dsp_volume)
		err = zxr_dsp_spk_volume(chip, volume);
	err = err ?: zxr_set_dac_volume(chip, ZXR_DAC, dac_volume);
	err = err ?: zxr_set_dac_volume(chip, ZXR_ACM_PIN_DAC, dac_volume);
	if (err)
		return err;

	err = zxr_set_dac_volume(chip, ZXR_REAR_DAC, dac_volume);
	if (err) {
		dev_warn_ratelimited(chip->dev,
				     "ZxR: rear DAC volume not applied (%d)\n", err);
		if (output == ZXR_SPEAKERS && zxr_speakers_use_rear(chip))
			return err;
	} else {
		zxr_volume_dump(chip, "after", volume);
	}
	return 0;
}

static int zxr_set_volume(struct creative_chip *chip, const u8 volume[2])
{
	return zxr_set_route_volume(chip, volume, chip->zxr_output);
}

static const DECLARE_TLV_DB_SCALE(zxr_volume_tlv, -9000, 100, 0);

static int zxr_volume_info(struct snd_kcontrol *kc,
			   struct snd_ctl_elem_info *info)
{
	info->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	info->count = 2;
	info->value.integer.min = 0;
	info->value.integer.max = ZXR_VOLUME_MAX;
	return 0;
}

static int zxr_volume_get(struct snd_kcontrol *kc,
			  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	if (!chip->zxr_output_valid) {
		mutex_unlock(&chip->zxr_mutex);
		return -EIO;
	}
	value->value.integer.value[0] = chip->zxr_volume[0];
	value->value.integer.value[1] = chip->zxr_volume[1];
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_mixer_ready(struct creative_chip *chip)
{
	if (creative_ae9_dead(chip) || READ_ONCE(chip->unloading))
		return -ENODEV;
	if (READ_ONCE(chip->suspended) || !READ_ONCE(chip->dsp_done))
		return -EBUSY;
	return 0;
}

static int zxr_volume_put(struct snd_kcontrol *kc,
			  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long left = value->value.integer.value[0];
	long right = value->value.integer.value[1];
	u8 volume[2];
	bool changed;
	int err;

	if (left < 0 || left > ZXR_VOLUME_MAX ||
	    right < 0 || right > ZXR_VOLUME_MAX)
		return -EINVAL;
	volume[0] = left;
	volume[1] = right;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	changed = memcmp(chip->zxr_volume, volume, sizeof(volume)) != 0;
	err = zxr_set_volume(chip, volume);
	if (err) {
		/* A failed verb may have left only part of the new level set. */
		if (zxr_set_volume(chip, chip->zxr_volume))
			zxr_level_invalid(chip);
	} else {
		memcpy(chip->zxr_volume, volume, sizeof(volume));
		err = changed;
	}
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const struct snd_kcontrol_new zxr_master_volume = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Master Playback Volume",
	.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
	.info = zxr_volume_info,
	.get = zxr_volume_get,
	.put = zxr_volume_put,
	.tlv.p = zxr_volume_tlv,
};

/*
 * Windows has a Master Playback switch next to the volume (the panel's
 * Mixer page). It is the DAC amp mute, the same SET_AMP_GAIN_MUTE path the
 * volume uses, not a DSP mute (0x96/0x3a has separate speaker-tune
 * semantics). The stored volume is never changed, so a route change or a
 * resume can re-send it and unmuting returns to the same level.
 */
static int zxr_master_switch_get(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	if (!chip->zxr_output_valid) {
		mutex_unlock(&chip->zxr_mutex);
		return -EIO;
	}
	/* ALSA Playback Switch: 1 = on (unmuted), 0 = off (muted). */
	value->value.integer.value[0] = !chip->zxr_muted;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_master_switch_put(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	bool on = !!value->value.integer.value[0];
	bool was_muted;
	bool changed;
	int err;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	was_muted = chip->zxr_muted;
	changed = was_muted != !on;
	chip->zxr_muted = !on;
	err = zxr_set_volume(chip, chip->zxr_volume);
	if (!err)
		err = zxr_set_direct_mute(chip);
	if (err) {
		/* A partial write can leave one DAC (or the Direct pin) in the
		 * new state: put the old state back before reporting the
		 * failure.
		 */
		int volume_err, pin_err;

		chip->zxr_muted = was_muted;
		volume_err = zxr_set_volume(chip, chip->zxr_volume);
		pin_err = zxr_set_direct_mute(chip);
		if (volume_err || pin_err)
			zxr_level_invalid(chip);
	} else {
		err = changed;
	}
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const struct snd_kcontrol_new zxr_master_switch = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Master Playback Switch",
	.info = snd_ctl_boolean_mono_info,
	.get = zxr_master_switch_get,
	.put = zxr_master_switch_put,
};

static int zxr_gpio_command(struct creative_chip *chip, u16 command)
{
	u16 reply;

	lockdep_assert_held(&chip->zxr_mutex);
	creative_ext_writew(chip, ZXR_GPIO_CTL, command);
	/* This register echoes the last GPIO command. */
	reply = creative_ext_readw(chip, ZXR_GPIO_CTL);
	if (reply == U16_MAX)
		return -ENODEV;
	return (reply & ZXR_GPIO_CMD_MASK) == command ? 0 : -EIO;
}

static int zxr_set_headphone_gain(struct creative_chip *chip, bool high)
{
	int err = zxr_gpio_command(chip, ZXR_HP_GAIN_PIN | (high ? BIT(8) : 0));

	if (err) {
		chip->zxr_hp_gain_valid = false;
		return err;
	}
	chip->zxr_hp_high_gain = high;
	chip->zxr_hp_gain_valid = true;
	return 0;
}

/* The ACM (front-panel) headphones carry either the processed Headphones
 * output or a Direct Stereo stream routed to the ACM pin. */
static bool zxr_acm_headphones_active(const struct creative_chip *chip)
{
	return chip->zxr_output == ZXR_HEADPHONES ||
	       (chip->zxr_output == ZXR_DIRECT && chip->zxr_direct_hp);
}

/*
 * Re-apply the user's 600 ohm request. HPLoad_Sel is an independent line in
 * Windows: SetOutputMode does not reset it (06-gpio-relay.md 4.3), so an
 * output switch must never force it low. Skip the write when the confirmed
 * relay state already matches to avoid an unnecessary relay click.
 */
static int zxr_apply_headphone_load(struct creative_chip *chip)
{
	if (chip->zxr_hp_gain_valid &&
	    chip->zxr_hp_high_gain == chip->zxr_hp_load_requested)
		return 0;
	return zxr_set_headphone_gain(chip, chip->zxr_hp_load_requested);
}

static void zxr_headphone_gain_notify(struct creative_chip *chip,
				      bool was_valid, bool was_high)
{
	if (chip->card && chip->zxr_hp_gain_ctl &&
	    (was_valid != chip->zxr_hp_gain_valid ||
	     (chip->zxr_hp_gain_valid && was_high != chip->zxr_hp_high_gain)))
		snd_ctl_notify(chip->card, SNDRV_CTL_EVENT_MASK_VALUE,
			       &chip->zxr_hp_gain_ctl->id);
}

/*
 * Read one pin's presence with a small majority-vote debounce. HDA pin
 * sense is GET_PIN_SENSE (0xf09); bit 31 is presence detect, the low bits
 * are the measured impedance. Callers must NOT hold zxr_mutex: the 10-12 ms
 * sleep between samples would block every mixer operation. Each verb takes
 * the mutex only for itself and checks that the codec is still responsive.
 */
static int zxr_jack_sample(struct creative_chip *chip, u8 nid,
			   u32 *sense_out, bool *present)
{
	unsigned int i, present_samples = 0;
	u32 sense = 0;
	int err;

	for (i = 0; i < ZXR_JACK_SAMPLES; i++) {
		mutex_lock(&chip->zxr_mutex);
		if (!READ_ONCE(chip->dsp_done) || READ_ONCE(chip->suspended) ||
		    READ_ONCE(chip->unloading) || creative_ae9_dead(chip) ||
		    !chip->corb_buf)
			err = -ENODEV;
		else
			err = zxr_read(chip, ZXR_MAIN_CAD, nid,
				       AC_VERB_GET_PIN_SENSE, 0, &sense);
		mutex_unlock(&chip->zxr_mutex);
		if (err)
			return err;
		if (sense & ZXR_PIN_SENSE_PRESENT)
			present_samples++;
		if (i + 1 < ZXR_JACK_SAMPLES)
			usleep_range(ZXR_JACK_SAMPLE_US,
				     ZXR_JACK_SAMPLE_US_MAX);
	}
	if (sense_out)
		*sense_out = sense;
	*present = present_samples >= (ZXR_JACK_SAMPLES + 1) / 2;
	return 0;
}

/*
 * Poll the ACM jack outside the control path, so a mixer get does not hold
 * zxr_mutex for the 20 ms debounce and a change reaches user space as an
 * ALSA notify. The notify itself runs after the mutex is dropped: a mixer
 * read holds controls_rwsem and then takes zxr_mutex, so notifying under
 * the mutex would invert that order. The work is drained before the
 * card and its controls are freed.
 */
static void zxr_jack_work(struct work_struct *work)
{
	struct creative_chip *chip = container_of(to_delayed_work(work),
						  struct creative_chip,
						  zxr_jack_work);
	struct snd_kcontrol *kc;
	struct snd_card *card;
	bool present = false, changed = false, requeue;
	int err;

	err = zxr_jack_sample(chip, ZXR_JACK_PIN, NULL, &present);
	mutex_lock(&chip->zxr_mutex);
	if (!err) {
		changed = chip->zxr_jack_valid &&
			  present != chip->zxr_jack_present;
		chip->zxr_jack_present = present;
		chip->zxr_jack_valid = true;
	}
	kc = chip->zxr_jack_ctl;
	card = chip->card;
	requeue = READ_ONCE(chip->dsp_done) && !READ_ONCE(chip->suspended) &&
		  !READ_ONCE(chip->unloading);
	if (requeue)
		queue_delayed_work(chip->wq, &chip->zxr_jack_work,
				   msecs_to_jiffies(ZXR_JACK_CACHE_MS));
	mutex_unlock(&chip->zxr_mutex);
	if (changed && kc && card)
		snd_ctl_notify(card, SNDRV_CTL_EVENT_MASK_VALUE, &kc->id);
}

static void zxr_jack_start(struct creative_chip *chip)
{
	if (chip->zxr_jack_ctl && !READ_ONCE(chip->unloading))
		queue_delayed_work(chip->wq, &chip->zxr_jack_work, 0);
}

static void zxr_cancel_works(struct creative_chip *chip)
{
	if (chip->zxr_jack_work.work.func)
		cancel_delayed_work_sync(&chip->zxr_jack_work);
	if (chip->zxr_dbpro_work.func)
		flush_work(&chip->zxr_dbpro_work);
}

/* The PCM trigger runs in atomic context. Never hold this lock across HDA I/O. */
static void zxr_route_valid(struct creative_chip *chip, bool valid)
{
	unsigned long flags;

	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	chip->zxr_infx_valid = valid;
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
}

static void zxr_output_valid(struct creative_chip *chip, bool valid)
{
	unsigned long flags;

	lockdep_assert_held(&chip->zxr_mutex);
	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	chip->zxr_output_valid = valid;
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
}

/* Capture close and hw_free serialize with mixer updates on zxr_mutex. */
static void zxr_capture_xrun(struct creative_chip *chip)
{
	struct snd_pcm_substream *substream = READ_ONCE(chip->capture_substream);

	lockdep_assert_held(&chip->zxr_mutex);
	if (substream)
		snd_pcm_stop_xrun(substream);
}

static void zxr_capture_unprepare(struct creative_chip *chip)
{
	unsigned long flags;
	bool prepared;

	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	prepared = chip->cap_format != 0;
	WRITE_ONCE(chip->cap_format, 0);
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
	if (prepared)
		zxr_capture_xrun(chip);
}

static int zxr_apply_infx(struct creative_chip *chip,
			  const struct zxr_infx_state *requested, u8 binding);
static int zxr_outfx_restore(struct creative_chip *chip, bool speakers);
static int zxr_headphone_config(struct creative_chip *chip);

#include "creative_zxr_seq.c"
#include "creative_zxr_infx.c"
#include "creative_zxr_outfx.c"

int creative_zxr_unbind_playback(struct creative_chip *chip)
{
	int detach = 0, mute = 0, stop = 0;

	lockdep_assert_held(&chip->zxr_mutex);
	if (chip->zxr_direct_cleanup)
		mute = zxr_set_output_pin(chip, zxr_direct_pin(chip), 0);
	if (chip->zxr_playback_nid) {
		detach = zxr_write(chip, chip->zxr_playback_nid,
				   AC_VERB_SET_CHANNEL_STREAMID, 0);
		if (!detach)
			chip->zxr_playback_nid = 0;
	}
	if (chip->zxr_direct_cleanup) {
		stop = zxr_stop_playback_route(chip);
		chip->zxr_direct_cleanup = mute || stop;
	}
	/* Windows clears 0x18b008 bit 3 at stop (ctHda.sys 0xf637). This is
	 * an opt-in ABI extra: an unreadable hold register must not make every
	 * playback unbind fail, so log it and keep the route teardown result.
	 */
	if (creative_zxr_winfw_abi(chip) &&
	    zxr_win_hold_update(chip, false, "playback stop"))
		dev_warn_ratelimited(chip->dev,
				     "ZxR winfw-abi: playback stop hold clear failed; continuing\n");
	if (mute || detach || stop)
		dev_warn_ratelimited(chip->dev,
				     "ZxR: unbind failed mute %d detach %d stop %d\n",
				     mute, detach, stop);
	return mute ?: detach ?: stop;
}

int creative_zxr_bind_playback(struct creative_chip *chip, u16 format,
			       u8 tag, unsigned int rate)
{
	bool direct = chip->zxr_output == ZXR_DIRECT;
	u8 nid = direct ? ZXR_DIRECT_DAC : ZXR_DAC;
	const char *phase = "mute output";
	u32 binding;
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	/* Keep RCA off until the Direct clock, tag and routes are ready. */
	if (chip->zxr_playback_nid && chip->zxr_playback_nid != nid) {
		err = creative_zxr_unbind_playback(chip);
		if (err)
			return err;
	}
	/* Windows' 0x18b008 bit-3 set-then-clear pulse at a playback start. */
	if (creative_zxr_winfw_abi(chip)) {
		err = zxr_win_hold_pulse(chip, "playback start");
		if (err)
			return err;
	}
	if (direct)
		chip->zxr_direct_cleanup = true;
	err = direct ? zxr_set_output_pin(chip, zxr_direct_pin(chip), 0) : 0;
	if (direct && !err) {
		phase = "wake DAC";
		err = zxr_wake_node(chip, nid, NULL);
	}
	/* The converter's SDnFMT carries the host channel count. Leave DSP
	 * stream 0x14 at two channels: on the ZxR it is the DAC0 front L/R
	 * stream (upstream sbz_connect_streams() always programs 2). The
	 * firmware feeds the host's 6 channels to the DSP through stream
	 * 0x05, and the processed DSP output (stream 0x0c) is already six.
	 */
	if (!err) {
		phase = "set format";
		err = zxr_write(chip, nid, AC_VERB_SET_STREAM_FORMAT, format);
	}
	if (direct && !err) {
		phase = "configure DAC";
		err = zxr_write(chip, nid, AC_VERB_SET_DIGI_CONVERT_1, 0x15);
		err = err ?: zxr_write(chip, nid, AC_VERB_SET_DIGI_CONVERT_2, 0x12);
		err = err ?: zxr_write(chip, nid, AC_VERB_SET_DIGI_CONVERT_3, 0x80);
		/* Windows clears the CA0132 decode-loop flag for this PCM. */
		err = err ?: zxr_chip_verb(chip, VENDOR_CHIPIO_FLAG_SET, ZXR_DECODE_LOOP);
	}
	if (direct && !err) {
		phase = "stop old route";
		err = zxr_stop_playback_route(chip);
	}
	if (direct && !err) {
		phase = "set clock";
		err = zxr_direct_clock(chip, rate == 192000);
	}
	if (!err) {
		phase = "set tag";
		/* A timeout can leave the tag programmed. Keep the NID for cleanup. */
		chip->zxr_playback_nid = nid;
		err = zxr_write(chip, nid, AC_VERB_SET_CHANNEL_STREAMID, tag << 4);
	}
	if (direct && !err) {
		phase = "verify tag";
		err = zxr_read(chip, ZXR_MAIN_CAD, nid, AC_VERB_GET_CONV, 0, &binding);
		if (!err && binding != (u32)tag << 4)
			err = -EIO;
	}
	if (direct && !err) {
		phase = "build route";
		err = zxr_direct_route(chip, rate);
	}
	if (direct && !err) {
		phase = "enable output";
		err = chip->zxr_direct_hp ? zxr_enable_acm_hp_pins(chip, true) :
					   zxr_enable_rca_pins(chip, true);
	}
	if (direct && err) {
		int cleanup = creative_zxr_unbind_playback(chip);

		dev_warn_ratelimited(chip->dev,
				     "ZxR: Direct prepare failed (%d), cleanup %d, phase %s, %s, tag %u, format %#x, rate %u\n",
				     err, cleanup, phase,
				     chip->zxr_direct_hp ? "ACM" : "RCA",
				     tag, format, rate);
	}
	return err;
}

static int zxr_playback_stream_format_show(struct seq_file *m, void *unused)
{
	struct creative_chip *chip = m->private;
	u32 response;
	u16 format;
	u8 nid;
	int err;

	/* Keep the format and converter binding stable across the codec read. */
	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto unlock;
	if (!chip->corb_buf || pci_dev_is_disconnected(chip->pci)) {
		err = -ENODEV;
		goto unlock;
	}
	format = READ_ONCE(chip->pb_format);
	nid = chip->zxr_playback_nid;
	if (!format || !nid) {
		err = -ENODATA;
		goto unlock;
	}
	err = zxr_read(chip, ZXR_MAIN_CAD, nid, AC_VERB_GET_STREAM_FORMAT, 0,
		       &response);
	if (err)
		goto unlock;

	seq_printf(m, "codec=0x%02x\nnid=0x%02x\n", ZXR_MAIN_CAD, nid);
	seq_printf(m, "prepared_format=0x%04x\nconverter_format=0x%04x\n",
		   format, response);
unlock:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}
DEFINE_SHOW_ATTRIBUTE(zxr_playback_stream_format);

/*
 * debugfs "cmd": send a read-only HDA verb and keep the response for the
 * next read of the file. Unlike the AE-9's cmd there are no register or
 * verb writes here: only selected standard HDA queries and BAR reads
 * are accepted. Vendor verbs share the HDA command space.
 *
 *   echo 'verb 112f0900' > cmd     one raw verb (hex, CAD/NID included)
 *   echo 'r 1 0x12 0xf09 0' > cmd  CAD NID verb [payload]
 *   echo 'params 2 0x08 0x0a' > cmd  AC_VERB_PARAMETERS shorthand
 *   echo 'r0 0x40' > cmd / 'r2 0x8fc' > cmd  one BAR0/BAR2 register read
 *   cat cmd
 */
static bool zxr_dbg_read_verb(u32 v)
{
	unsigned int cad = v >> 28;
	unsigned int nid = (v >> 20) & 0xff;
	u16 verb = (v >> 8) & 0xfff;

	if (cad != ZXR_MAIN_CAD && cad != ZXR_DBPRO_CAD)
		return false;
	/* Accept direct NIDs only. Standard queries can have vendor
	 * meanings on the two CA0132 control widgets.
	 */
	if (nid > 0x7f || nid == WIDGET_CHIP_CTRL || nid == WIDGET_DSP_CTRL)
		return false;

	/* GET_AMP_GAIN_MUTE encodes the amp selection in a 16-bit payload. */
	if ((verb & 0xf00) == AC_VERB_GET_AMP_GAIN_MUTE)
		return !(v & (0xfff & ~AC_AMP_GET_INDEX));

	switch (verb) {
	case AC_VERB_PARAMETERS:
	case AC_VERB_GET_CONNECT_LIST:
		return true;	/* index in the payload */
	case AC_VERB_GET_STREAM_FORMAT:
	case AC_VERB_GET_CONNECT_SEL:
	case AC_VERB_GET_POWER_STATE:
	case AC_VERB_GET_CONV:
	case AC_VERB_GET_PIN_WIDGET_CONTROL:
	case AC_VERB_GET_UNSOLICITED_RESPONSE:
	case AC_VERB_GET_PIN_SENSE:
	case AC_VERB_GET_EAPD_BTLENABLE:
	case AC_VERB_GET_DIGI_CONVERT_1:
	case AC_VERB_GET_CONFIG_DEFAULT:
	case AC_VERB_GET_SUBSYSTEM_ID:
	case AC_VERB_GET_CVT_CHAN_COUNT:
		return !(v & 0xff);
	default:
		return false;
	}
}

static bool zxr_dbg_accessible(struct creative_chip *chip)
{
	lockdep_assert_held(&chip->zxr_mutex);
	return chip->hda_regs && !READ_ONCE(chip->suspended) &&
	       !READ_ONCE(chip->unloading) &&
	       !pci_dev_is_disconnected(chip->pci) && !creative_ae9_dead(chip);
}

static ssize_t zxr_dbg_cmd_write(struct file *f, const char __user *ubuf,
				 size_t len, loff_t *ppos)
{
	struct creative_chip *chip = file_inode(f)->i_private;
	char buf[128];
	u32 v = 0, resp = 0;
	unsigned int cad, nid, vid, payload = 0;
	int n, ret;

	if (!chip)
		return -ENODEV;
	if (!len || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';

	if (!strncmp(buf, "verb ", 5)) {
		if (kstrtou32(strim(buf + 5), 16, &v))
			return -EINVAL;
	} else if (!strncmp(buf, "r ", 2)) {
		n = sscanf(buf + 2, "%x %x %x %x", &cad, &nid, &vid, &payload);
		if (n < 3 || cad > 0xf || nid > 0x7f || vid > 0xfff)
			return -EINVAL;
		if (vid == AC_VERB_GET_AMP_GAIN_MUTE) {
			if (payload & ~(AC_AMP_GET_OUTPUT | AC_AMP_GET_LEFT |
					AC_AMP_GET_INDEX))
				return -EINVAL;
		} else if (payload > 0xff) {
			return -EINVAL;
		}
		v = creative_ae9_verb(cad, nid, vid, payload);
	} else if (!strncmp(buf, "params ", 7)) {
		n = sscanf(buf + 7, "%x %x %x", &cad, &nid, &payload);
		if (n != 3 || cad > 0xf || nid > 0x7f || payload > 0xff)
			return -EINVAL;
		v = creative_ae9_verb(cad, nid, AC_VERB_PARAMETERS, payload);
	} else if (!strncmp(buf, "r0 ", 3) || !strncmp(buf, "r2 ", 3)) {
		bool bar2 = buf[1] == '2';
		resource_size_t size;
		unsigned int off;

		size = min_t(resource_size_t, SZ_16K,
			     pci_resource_len(chip->pci, bar2 ? 2 : 0));
		if (kstrtouint(strim(buf + 3), 16, &off) ||
		    !IS_ALIGNED(off, sizeof(u32)) ||
		    off > size || size - off < sizeof(u32))
			return -EINVAL;
		mutex_lock(&chip->zxr_mutex);
		if (!zxr_dbg_accessible(chip) || (bar2 && !chip->ext_regs)) {
			mutex_unlock(&chip->zxr_mutex);
			return -ENODEV;
		}
		resp = bar2 ? creative_ext_readl(chip, off) :
			      creative_hda_readl(chip, off);
		scnprintf(chip->dbg_result, sizeof(chip->dbg_result),
			  "r%c 0x%x = 0x%x\n", bar2 ? '2' : '0', off, resp);
		mutex_unlock(&chip->zxr_mutex);
		return len;
	} else {
		return -EINVAL;
	}

	if (!zxr_dbg_read_verb(v))
		return -EINVAL;
	mutex_lock(&chip->zxr_mutex);
	if (!chip->corb_buf || !zxr_dbg_accessible(chip)) {
		mutex_unlock(&chip->zxr_mutex);
		return -ENODEV;
	}
	if ((v >> 28) == ZXR_DBPRO_CAD &&
	    (!(READ_ONCE(chip->codec_ok_mask) & BIT(ZXR_DBPRO_CAD)) ||
	     !(READ_ONCE(chip->codec_mask) & BIT(ZXR_DBPRO_CAD)) ||
	     READ_ONCE(chip->zxr_dbpro_unresponsive))) {
		mutex_unlock(&chip->zxr_mutex);
		return -ENODEV;
	}
	ret = creative_ae9_corb_send_verb_sync(chip, v, &resp);
	scnprintf(chip->dbg_result, sizeof(chip->dbg_result),
		  "verb 0x%08x -> ret=%d response=0x%08x\n", v, ret, resp);
	mutex_unlock(&chip->zxr_mutex);
	return ret ?: len;
}

static ssize_t zxr_dbg_cmd_read(struct file *f, char __user *ubuf,
				size_t len, loff_t *ppos)
{
	struct creative_chip *chip = file_inode(f)->i_private;
	char result[sizeof(chip->dbg_result)];

	if (!chip)
		return -ENODEV;
	mutex_lock(&chip->zxr_mutex);
	strscpy(result, chip->dbg_result, sizeof(result));
	mutex_unlock(&chip->zxr_mutex);
	return simple_read_from_buffer(ubuf, len, ppos, result, strlen(result));
}

static const struct file_operations zxr_dbg_cmd_fops = {
	.owner = THIS_MODULE,
	.write = zxr_dbg_cmd_write,
	.read  = zxr_dbg_cmd_read,
};

/* One pin or converter as the codec reports it; false when it does not
 * answer (a sleeping/absent DBpro: skip that codec's remaining nodes). */
static bool zxr_dbg_node(struct seq_file *m, struct creative_chip *chip,
			 unsigned int cad, u8 nid, const char *label)
{
	u32 power = 0, ctl = 0, fmt = 0, conv = 0, sense = 0;
	int ep, ec, ef, ev, es;

	ep = zxr_read(chip, cad, nid, AC_VERB_GET_POWER_STATE, 0, &power);
	if (ep) {
		seq_printf(m, "  cad%u nid 0x%02x %-14s no response (%d)\n",
			   cad, nid, label, ep);
		return false;
	}
	ec = zxr_read(chip, cad, nid, AC_VERB_GET_PIN_WIDGET_CONTROL, 0, &ctl);
	ef = zxr_read(chip, cad, nid, AC_VERB_GET_STREAM_FORMAT, 0, &fmt);
	ev = zxr_read(chip, cad, nid, AC_VERB_GET_CONV, 0, &conv);
	es = zxr_read(chip, cad, nid, AC_VERB_GET_PIN_SENSE, 0, &sense);
	seq_printf(m, "  cad%u nid 0x%02x %-14s pwr 0x%02x%s ctl 0x%08x%s fmt 0x%04x%s conv 0x%08x%s sense 0x%08x%s\n",
		   cad, nid, label, power & 0xf, zxr_power_is_d0(power) ? " D0" : "",
		   ctl, ec ? "?" : "", fmt, ef ? "?" : "", conv, ev ? "?" : "",
		   sense, es ? "?" : "");
	return true;
}

static void zxr_dbg_sd(struct seq_file *m, struct creative_chip *chip,
		       unsigned int base, const char *label)
{
	if (!base || base >= 0x4000)
		return;
	seq_printf(m, "  %-14s base 0x%03x ctl 0x%08x sts 0x%02x lpib 0x%08x cbl 0x%08x lvi 0x%04x fmt 0x%04x\n",
		   label, base,
		   creative_hda_readl(chip, base + AZX_REG_SD_CTL),
		   readb(chip->hda_regs + base + AZX_REG_SD_STS),
		   creative_hda_readl(chip, base + AZX_REG_SD_LPIB),
		   creative_hda_readl(chip, base + AZX_REG_SD_CBL),
		   creative_hda_readw(chip, base + AZX_REG_SD_LVI),
		   creative_hda_readw(chip, base + AZX_REG_SD_FORMAT));
}

/*
 * debugfs "state": the ZxR's pins, ADC converters and HDA stream
 * descriptors, plus what the driver believes. Read-only: only GET verbs
 * and SDn register reads, under zxr_mutex. A sleeping/absent DBpro is
 * reported as one "no response" line, not probed node by node.
 */
static int zxr_dbg_state_show(struct seq_file *m, void *unused)
{
	struct creative_chip *chip = m->private;
	static const struct {
		u8 nid;
		const char *name;
	} main_pins[] = {
		{ ZXR_FRONT_PIN, "front out" },
		{ ZXR_REAR_HP_PIN, "rear headphone" },
		{ ZXR_ACM_HP_PIN, "ACM hp/C-LFE" },
		{ ZXR_REAR_SURR_PIN, "rear surround" },
		{ ZXR_MIC_PIN, "mic in" },
		{ ZXR_WUH_PIN, "What U Hear" },
	}, main_adcs[] = {
		{ ZXR_ADC, "mic ADC 0x07" },
		{ ZXR_WUH_ADC, "WUH ADC 0x0a" },
	}, dbpro_pins[] = {
		{ 0x0c, "optical out" },
		{ 0x0e, "optical in" },
		{ 0x11, "RCA line in" },
	}, dbpro_adcs[] = {
		{ 0x09, "optical ADC 0x09" },
		{ 0x08, "line ADC 0x08" },
	};
	bool dbpro_ok;
	unsigned int i;
	u16 gcap, statests;

	if (!chip)
		return -ENODEV;

	mutex_lock(&chip->zxr_mutex);
	seq_printf(m, "driver %s, ZxR\n", CREATIVE_AE9_DRV_VERSION);
	seq_printf(m, "state: %s%s%s, output %s%s, pb fmt 0x%04x nid 0x%02x, cap fmt 0x%04x, WUH fmt 0x%04x\n",
		   READ_ONCE(chip->suspended) ? "suspended" :
		   READ_ONCE(chip->dsp_done) ? "up" : "down",
		   chip->card_hung ? ", card STOPPED ANSWERING" : "",
		   chip->card_gone ? ", card GONE" : "",
		   chip->zxr_output == ZXR_DIRECT ? "Direct Stereo" :
		   chip->zxr_output == ZXR_SPEAKERS ? "Speakers" : "Headphones",
		   chip->zxr_output_valid ? "" : " (invalid)",
		   READ_ONCE(chip->pb_format), chip->zxr_playback_nid,
		   READ_ONCE(chip->cap_format), READ_ONCE(chip->zxr_wuh_format));
	seq_printf(m, "optical: ready %d touched %d retry-blocked %d nonaudio %d\n",
		   READ_ONCE(chip->zxr_optical_ready), chip->zxr_optical_touched,
		   chip->zxr_optical_retry_blocked, chip->zxr_optical_nonaudio);
	seq_printf(m, "DBpro: wakes %u, gone/failed %u, hotplug %u, optical-in %s, line-in %s\n",
		   READ_ONCE(chip->zxr_dbpro_wakes),
		   READ_ONCE(chip->zxr_dbpro_gone),
		   READ_ONCE(chip->zxr_dbpro_hotplug),
		   chip->xcap[ZXR_XCAP_OPTICAL_IN].substream ? "open" : "-",
		   chip->xcap[ZXR_XCAP_LINE_IN].substream ? "open" : "-");

	if (!zxr_dbg_accessible(chip)) {
		seq_puts(m, "registers and codec state: unavailable\n");
		goto out;
	}

	gcap = creative_hda_readw(chip, AZX_REG_GCAP);
	statests = creative_hda_readw(chip, AZX_REG_STATESTS);
	seq_printf(m, "codecs: STATESTS 0x%04x, mask 0x%x, identified 0x%x\n",
		   statests, READ_ONCE(chip->codec_mask),
		   READ_ONCE(chip->codec_ok_mask));
	seq_printf(m, "GCAP 0x%04x, input descriptors %u, playback base 0x%x\n",
		   gcap, FIELD_GET(AZX_GCAP_ISS, gcap),
		   chip->playback_stream_base);

	creative_ae9_pcm_fifo_show(m, chip);
	seq_puts(m, "streams (SD registers):\n");
	zxr_dbg_sd(m, chip, chip->playback_stream_base, "playback");
	zxr_dbg_sd(m, chip, CREATIVE_CAP_STREAM_BASE, "mic capture");
	if (chip->zxr_wuh_pcm)
		zxr_dbg_sd(m, chip, CREATIVE_CAP_STREAM_BASE + 0x20 * AE9_WUH_STREAM_IDX,
			   "What U Hear");
	if (chip->zxr_optical_pcm)
		zxr_dbg_sd(m, chip, CREATIVE_OPT_STREAM_BASE, "optical out");
	if (CREATIVE_CAP_STREAM_BASE + 0x20 < chip->playback_stream_base)
		zxr_dbg_sd(m, chip, CREATIVE_CAP_STREAM_BASE + 0x20,
			   "optical in");
	if (CREATIVE_CAP_STREAM_BASE + 0x60 < chip->playback_stream_base)
		zxr_dbg_sd(m, chip, CREATIVE_CAP_STREAM_BASE + 0x60, "line in");

	if (!chip->corb_buf || !zxr_dbg_accessible(chip)) {
		seq_puts(m, "codec state: not readable now (suspended, gone or not up)\n");
		goto out;
	}

	seq_puts(m, "codec 1:\n");
	for (i = 0; i < ARRAY_SIZE(main_pins); i++)
		if (!zxr_dbg_node(m, chip, ZXR_MAIN_CAD, main_pins[i].nid,
				  main_pins[i].name))
			goto out;
	for (i = 0; i < ARRAY_SIZE(main_adcs); i++)
		if (!zxr_dbg_node(m, chip, ZXR_MAIN_CAD, main_adcs[i].nid,
				  main_adcs[i].name))
			goto out;

	seq_puts(m, "codec 2 (DBpro):\n");
	dbpro_ok = (READ_ONCE(chip->codec_mask) & BIT(ZXR_DBPRO_CAD)) &&
		   (READ_ONCE(chip->codec_ok_mask) & BIT(ZXR_DBPRO_CAD)) &&
		   !READ_ONCE(chip->zxr_dbpro_unresponsive);
	if (dbpro_ok)
		for (i = 0; i < ARRAY_SIZE(dbpro_pins) && dbpro_ok; i++)
			dbpro_ok = zxr_dbg_node(m, chip, ZXR_DBPRO_CAD,
						dbpro_pins[i].nid,
						dbpro_pins[i].name);
	for (i = 0; i < ARRAY_SIZE(dbpro_adcs) && dbpro_ok; i++)
		dbpro_ok = zxr_dbg_node(m, chip, ZXR_DBPRO_CAD,
					dbpro_adcs[i].nid,
					dbpro_adcs[i].name);
	if (!dbpro_ok)
		seq_puts(m, "  absent, asleep or not identified\n");
out:
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(zxr_dbg_state);

/*
 * debugfs "jack": debounced pin-sense presence for the two HP-configured
 * pins. Read-only, like "state"; it updates the same cache the ALSA control
 * uses but never touches routing, relays or DAC2PORT.
 */
static int zxr_dbg_jack_show(struct seq_file *m, void *unused)
{
	struct creative_chip *chip = m->private;
	static const struct {
		u8 nid;
		const char *label;
	} pins[] = {
		{ ZXR_ACM_HP_PIN, "ACM headphone" },
		{ ZXR_REAR_HP_PIN, "rear headphone" },
	};
	unsigned int i;
	bool ready;
	int err;

	if (!chip)
		return -ENODEV;

	mutex_lock(&chip->zxr_mutex);
	ready = !READ_ONCE(chip->suspended) && !READ_ONCE(chip->unloading) &&
		!pci_dev_is_disconnected(chip->pci) &&
		!creative_ae9_dead(chip) && chip->corb_buf;
	mutex_unlock(&chip->zxr_mutex);
	if (!ready) {
		seq_puts(m, "jack: not readable now (suspended, gone or not up)\n");
		return 0;
	}
	seq_printf(m, "debounce: %u samples, %u ms apart, poll %u ms\n",
		   ZXR_JACK_SAMPLES, ZXR_JACK_SAMPLE_US / 1000,
		   ZXR_JACK_CACHE_MS);
	for (i = 0; i < ARRAY_SIZE(pins); i++) {
		struct snd_kcontrol *kc = NULL;
		struct snd_card *card = NULL;
		u32 sense = 0;
		bool present = false, notify = false;

		err = zxr_jack_sample(chip, pins[i].nid, &sense, &present);
		if (err) {
			seq_printf(m, "%s (nid 0x%02x): no response (%d)\n",
				   pins[i].label, pins[i].nid, err);
			continue;
		}
		if (pins[i].nid == ZXR_JACK_PIN) {
			mutex_lock(&chip->zxr_mutex);
			notify = chip->zxr_jack_valid &&
				 present != chip->zxr_jack_present;
			kc = chip->zxr_jack_ctl;
			card = chip->card;
			chip->zxr_jack_present = present;
			chip->zxr_jack_valid = true;
			mutex_unlock(&chip->zxr_mutex);
			/* Never notify while holding zxr_mutex: a mixer read
			 * holds controls_rwsem and then takes it. */
			if (notify && kc && card)
				snd_ctl_notify(card, SNDRV_CTL_EVENT_MASK_VALUE,
					       &kc->id);
		}
		seq_printf(m, "%s (nid 0x%02x): sense 0x%08x, present: %s\n",
			   pins[i].label, pins[i].nid, sense,
			   present ? "yes" : "no");
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(zxr_dbg_jack);

static void zxr_debugfs_init(struct creative_chip *chip)
{
	chip->dbg_dir = debugfs_create_dir(pci_name(chip->pci), NULL);
	if (IS_ERR(chip->dbg_dir))
		return;
	debugfs_create_file("playback_stream_format", 0400, chip->dbg_dir, chip,
			    &zxr_playback_stream_format_fops);
	debugfs_create_file("cmd", 0600, chip->dbg_dir, chip,
			    &zxr_dbg_cmd_fops);
	debugfs_create_file("state", 0400, chip->dbg_dir, chip,
			    &zxr_dbg_state_fops);
	debugfs_create_file("router", 0400, chip->dbg_dir, chip,
			    &creative_dbg_router_fops);
	debugfs_create_file("jack", 0400, chip->dbg_dir, chip,
			    &zxr_dbg_jack_fops);
	if (vlog_buf && READ_ONCE(vlog_owner) == chip)
		debugfs_create_file("verblog", 0400, chip->dbg_dir, NULL,
				    &vlog_seq_fops);
}

static int zxr_apply_output(struct creative_chip *chip, enum zxr_output output,
			    bool previous_valid)
{
	int err;

	err = zxr_mute_pins(chip);
	err = err ?: zxr_scp(chip, 0x96, 0x3a, 0x3f800000);
	if (output == ZXR_DIRECT) {
		err = err ?: zxr_outfx_bypass(chip);
		if (!err) {
			/* A timed-out stop may already have removed the route. */
			chip->zxr_processed_route_ready = false;
			err = zxr_stop_playback_route(chip);
		}
		err = err ?: zxr_set_dsp_playback_ref(chip, false);
		/*
		 * Entering Direct from the same live output leaves the relay,
		 * DAC2PORT and headphone gain exactly as the processed path set
		 * them. Do not re-drive that GPIO (or reset 600 Ohm); only a
		 * Direct entry from the other output, or from an output whose
		 * setup failed, needs the relay switch. output_valid itself is
		 * already clear for the switch, so the caller passes the
		 * previous output's validity.
		 */
		if (previous_valid &&
		    ((chip->zxr_direct_hp && chip->zxr_output == ZXR_HEADPHONES) ||
		     (!chip->zxr_direct_hp && chip->zxr_output == ZXR_SPEAKERS)))
			return err;
		/* Unmute during prepare, once the new converter is ready. */
		return err ?: (chip->zxr_direct_hp ?
			       zxr_select_acm_hp(chip) : zxr_select_rca(chip));
	}
	if (!chip->zxr_processed_route_ready)
		err = err ?: zxr_restore_processed_route(chip);
	/* Headphones: 0 plain, 1.0 when SBX drives the virtualizer. */
	if (output == ZXR_HEADPHONES)
		err = err ?: zxr_headphone_config(chip);
	err = err ?: zxr_outfx_send_xbass(chip);
	return err ?: zxr_setup_output(chip, output == ZXR_SPEAKERS);
}

static int zxr_output_info(struct snd_kcontrol *kc,
			   struct snd_ctl_elem_info *info)
{
	static const char * const names[] = {
		[ZXR_HEADPHONES] = "Headphones",
		[ZXR_SPEAKERS] = "Speakers",
		[ZXR_DIRECT] = "Direct Stereo",
	};

	return snd_ctl_enum_info(info, 1, ARRAY_SIZE(names), names);
}

static int zxr_output_get(struct snd_kcontrol *kc,
			  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.enumerated.item[0] = chip->zxr_output;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_output_put(struct snd_kcontrol *kc,
			  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	unsigned int output = value->value.enumerated.item[0];
	struct snd_pcm_runtime *runtime;
	enum zxr_output previous;
	bool previous_direct_hp;
	bool previous_valid;
	bool change_dac;
	bool renegotiate;
	int err, recovery, retries = 0;

	if (output > ZXR_DIRECT)
		return -EINVAL;
retry:
	mutex_lock(&chip->zxr_mutex);
	previous = chip->zxr_output;
	previous_direct_hp = chip->zxr_direct_hp;
	previous_valid = chip->zxr_output_valid;
	change_dac = (previous == ZXR_DIRECT) != (output == ZXR_DIRECT);
	err = zxr_mixer_ready(chip);
	if (err || (chip->zxr_output_valid && output == previous))
		goto out;

	runtime = chip->playback_substream ? chip->playback_substream->runtime : NULL;
	/* ALSA publishes PREPARED after our prepare callback returns. Never
	 * wait for its transaction lock while holding the driver's mutex.
	 */
	if (change_dac && runtime && !mutex_trylock(&runtime->buffer_mutex)) {
		mutex_unlock(&chip->zxr_mutex);
		if (++retries == 20)
			return -EBUSY;
		usleep_range(1000, 2000);
		goto retry;
	}
	/*
	 * Leaving Direct changes the DAC (0x06 -> 0x02) and the DSP route, so
	 * a held stream has to be stopped either way. Above 96 kHz it is also
	 * a format change: the processed path runs at 96 kHz. Match Windows,
	 * which restarts the audio engine when the output format changes:
	 * creative_zxr_stop_playback() xruns the stream and
	 * creative_zxr_unbind_playback() tears the Direct route down before
	 * zxr_restore_processed_route() switches the 192->96 kHz clock, so the
	 * teardown cannot race the clock change. The app then reopens at
	 * 96 kHz on the newly selected output. A stream that hw_free left at
	 * OPEN keeps a stale rate; there is nothing to stop, let it through.
	 * hw_params cannot change runtime->rate while buffer_mutex is held.
	 */
	renegotiate = previous == ZXR_DIRECT && output != ZXR_DIRECT && runtime &&
		      runtime->state != SNDRV_PCM_STATE_OPEN &&
		      runtime->rate > 96000;
	if (renegotiate) {
		/* The app may try to recover the stopped stream; refuse its
		 * 192 kHz re-prepare until the next hw_params or close. */
		chip->zxr_reneg_runtime = runtime;
		dev_info_ratelimited(chip->dev,
				     "ZxR: leaving Direct with a %u Hz stream on PCM %u; stopping it for the %s, reopen at 96 kHz\n",
				     runtime->rate,
				     chip->playback_substream->pcm->device,
				     output == ZXR_HEADPHONES ? "headphones" :
				     output == ZXR_SPEAKERS ? "speakers" : "new output");
	}
	if (change_dac || !chip->zxr_output_valid) {
		zxr_output_valid(chip, false);
		err = creative_zxr_stop_playback(chip, true);
		if (change_dac && runtime)
			mutex_unlock(&runtime->buffer_mutex);
		if (!err && change_dac)
			err = creative_zxr_unbind_playback(chip);
		if (err) {
			zxr_mute_pins(chip);
			goto out;
		}
	}
	/* Direct starts on RCA. Direct Output can select the ACM afterwards. */
	if (output == ZXR_DIRECT && previous != ZXR_DIRECT)
		chip->zxr_direct_hp = false;
	/* Both processed outputs use the same DAC and DMA stream. */
	zxr_outfx_xbass_swap(chip, previous, output);
	err = zxr_apply_output(chip, output, previous_valid);
	if (err) {
		dev_warn_ratelimited(chip->dev,
				     "ZxR: output switch to %s failed (%d); trying %s\n",
				     output == ZXR_HEADPHONES ? "Headphones" :
				     output == ZXR_SPEAKERS ? "Speakers" : "Direct",
				     err,
				     previous == ZXR_HEADPHONES ? "Headphones" :
				     previous == ZXR_SPEAKERS ? "Speakers" : "Direct");
		chip->zxr_direct_hp = previous_direct_hp;
		zxr_outfx_xbass_swap(chip, output, previous);
		recovery = zxr_apply_output(chip, previous, false);
		if (recovery) {
			int stop_err, mute_err;

			zxr_output_valid(chip, false);
			zxr_monitor_apply(chip, false);
			stop_err = creative_zxr_stop_playback(chip, false);
			mute_err = zxr_mute_pins(chip);
			dev_warn_ratelimited(chip->dev,
					     "ZxR: output recovery failed (%d), DMA stop %d, output mute %d\n",
					     recovery, stop_err, mute_err);
		} else {
			zxr_output_valid(chip, true);
		}
		goto out;
	}
	chip->zxr_output = output;
	if (output != ZXR_DIRECT)
		chip->zxr_direct_hp = output == ZXR_HEADPHONES;
	/* A Direct Stereo selection mutes the monitor loopbacks; returning to
	 * a DSP output enables them again if the switch is still on. */
	zxr_monitor_sync(chip);
	zxr_output_valid(chip, true);
	err = 1;
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

/* Direct Stereo's own output, independent of the Output Select value. */
static const char * const zxr_direct_output_names[] = { "Headphones", "Speakers" };

static int zxr_direct_output_info(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_info *info)
{
	return snd_ctl_enum_info(info, 1, ARRAY_SIZE(zxr_direct_output_names),
				 zxr_direct_output_names);
}

static int zxr_direct_output_get(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.enumerated.item[0] = chip->zxr_direct_hp ? 0 : 1;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_switch_direct_pin(struct creative_chip *chip, bool hp)
{
	int err, front_err;

	/* Always attempt to mute both paths before moving the relay. */
	err = zxr_set_output_pin(chip, ZXR_ACM_HP_PIN, 0);
	front_err = zxr_set_output_pin(chip, ZXR_FRONT_PIN, 0);
	if (err || front_err)
		return err ?: front_err;

	err = hp ? zxr_select_acm_hp(chip) : zxr_select_rca(chip);
	return err ?: (hp ? zxr_enable_acm_hp_pins(chip, true) :
			    zxr_enable_rca_pins(chip, true));
}

static int zxr_direct_output_put(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	unsigned int item = value->value.enumerated.item[0];
	bool hp, was_hp;
	int err, recovery;

	if (item > 1)
		return -EINVAL;
	hp = item == 0;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	/* Output Select owns the route until it enters Direct. */
	if (chip->zxr_output != ZXR_DIRECT)
		goto out;
	was_hp = chip->zxr_direct_hp;
	if (!chip->zxr_output_valid) {
		err = -EIO; /* reselect Output Select to rebuild the whole route */
		goto out;
	}
	if (hp == was_hp)
		goto out;

	zxr_output_valid(chip, false);
	err = zxr_switch_direct_pin(chip, hp);
	if (!err) {
		chip->zxr_direct_hp = hp;
		zxr_output_valid(chip, true);
		err = 1;
		goto out;
	}

	recovery = zxr_switch_direct_pin(chip, was_hp);
	if (!recovery) {
		zxr_output_valid(chip, true);
	} else {
		int stop_err = creative_zxr_stop_playback(chip, false);
		int mute_err = zxr_mute_pins(chip);

		dev_warn_ratelimited(chip->dev,
				     "ZxR: Direct recovery failed (%d), DMA stop %d, output mute %d\n",
				     recovery, stop_err, mute_err);
	}
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const struct snd_kcontrol_new zxr_direct_output = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Direct Output",
	.info = zxr_direct_output_info,
	.get = zxr_direct_output_get,
	.put = zxr_direct_output_put,
};

static const struct snd_kcontrol_new zxr_output = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Output Select",
	.info = zxr_output_info,
	.get = zxr_output_get,
	.put = zxr_output_put,
};

/*
 * Read-only headphone-jack presence. This is the Windows default behaviour:
 * report the pin-sense state without changing Output Select, DAC2PORT or any
 * relay. Windows' auto-mute is an opt-in control-panel policy
 * (HeadphoneMuteSpeaker), not something the INF enables. zxr_jack_work()
 * samples and notifies; a get only copies the cached answer and never
 * sleeps under zxr_mutex. An unknown jack reads as not present.
 */
static int zxr_jack_get(struct snd_kcontrol *kc,
			struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] =
		chip->zxr_jack_valid && chip->zxr_jack_present;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static const struct snd_kcontrol_new zxr_headphone_jack = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Headphone Jack",
	.access = SNDRV_CTL_ELEM_ACCESS_READ,
	.info = snd_ctl_boolean_mono_info,
	.get = zxr_jack_get,
};

/*
 * The AE-9's hardware mic monitor, same control name and semantics: the DSP
 * mixes the captured mic into what the selected output plays, with no host
 * round trip. On the ZxR the path is the two internal loopback words above.
 * The switch is independent of a capture client and stays selected across
 * capture close and suspend; the DSP route itself is turned off in Direct
 * Stereo (which bypasses the DSP) and at shutdown.
 */
static int zxr_monitor_get(struct snd_kcontrol *kc,
			   struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] = chip->zxr_monitor;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_monitor_put(struct snd_kcontrol *kc,
			   struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	bool on = !!value->value.integer.value[0];
	int err;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	if (on == chip->zxr_monitor) {
		err = 0;
		goto out;
	}
	if (on && chip->zxr_mic_needs_setup) {
		/* The monitor needs the mic path even with no recording open;
		 * try the same wake-up a capture prepare would. */
		err = creative_zxr_recover_capture(chip);
		if (err)
			goto out;
	}
	err = zxr_monitor_apply(chip, on);
	if (!err) {
		chip->zxr_monitor = on;
		err = 1;
		dev_info(chip->dev, "ZxR: Mic Monitor %s%s\n", on ? "on" : "off",
			 on && chip->zxr_output == ZXR_DIRECT ?
			 " (stored; Direct Stereo has no DSP monitor)" : "");
	}
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const struct snd_kcontrol_new zxr_monitor_control = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Mic Monitor Playback Switch",
	.info = snd_ctl_boolean_mono_info,
	.get = zxr_monitor_get,
	.put = zxr_monitor_put,
};

/*
 * Windows' "Mic Monitoring Volume" next to the switch. The DSP loopback
 * words only have the proven 0 = full mix and 1.0 = off endpoints, so this
 * is a driver-side linear scale of the loopback value (see
 * zxr_monitor_value()): 100 is the full mix and keeps the current hardware
 * write exactly, 0 is the same value as the switch off. The Windows slider
 * itself is an endpoint monitor volume, not a DSP parameter, so a level
 * change here is only sent while the ALSA switch is on.
 */
static int zxr_monitor_level_info(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = 0;
	ui->value.integer.max = 100;
	ui->value.integer.step = 1;
	return 0;
}

static int zxr_monitor_level_get(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] = chip->zxr_monitor_level;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_monitor_level_put(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long level = value->value.integer.value[0];
	u8 old;
	int err;

	if (level < 0 || level > 100)
		return -EINVAL;
	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	if (chip->zxr_monitor_level == level) {
		err = 0;
		goto out;
	}
	old = chip->zxr_monitor_level;
	chip->zxr_monitor_level = level;
	if (chip->zxr_monitor) {
		err = zxr_monitor_apply(chip, true);
		if (err) {
			int apply_err = err;

			chip->zxr_monitor_level = old;
			/* Re-apply the previous level; a failure there switches
			 * the monitor off and notifies its control. Keep the
			 * original error for the caller: the restore must not
			 * stand in for the failed level change.
			 */
			zxr_monitor_sync(chip);
			err = apply_err;
			goto out;
		}
	}
	err = 1;
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const struct snd_kcontrol_new zxr_monitor_level_control = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Mic Monitor Playback Volume",
	.info = zxr_monitor_level_info,
	.get = zxr_monitor_level_get,
	.put = zxr_monitor_level_put,
};

static int zxr_add_playback_controls(struct creative_chip *chip)
{
	struct snd_kcontrol *kc;
	int err = zxr_add_outfx_controls(chip);

	err = err ?: snd_ctl_add(chip->card, snd_ctl_new1(&zxr_output, chip));
	if (err)
		return err;
	/* Add last: keeps the mixer IDs of the controls above unchanged. */
	kc = snd_ctl_new1(&zxr_monitor_control, chip);
	err = snd_ctl_add(chip->card, kc);
	if (!err)
		chip->zxr_monitor_ctl = kc;
	/* The level follows the switch, so its mixer number also stays late. */
	err = err ?: snd_ctl_add(chip->card,
				snd_ctl_new1(&zxr_monitor_level_control, chip));
	/* Speaker tuning comes after the existing controls for the same reason.
	 * Keep an earlier add error: the next registration must not hide it. */
	err = err ?: zxr_add_speaker_controls(chip);
	if (err)
		return err;
	/* Read-only presence late, so existing mixer IDs do not move. */
	kc = snd_ctl_new1(&zxr_headphone_jack, chip);
	err = snd_ctl_add(chip->card, kc);
	if (err)
		return err;
	chip->zxr_jack_ctl = kc;
	/*
	 * Direct Output is added after every control that existed before it,
	 * so their mixer numids do not move. It used to follow Output Select
	 * and shifted Mic Monitor, speaker tuning and Headphone Jack.
	 */
	err = snd_ctl_add(chip->card, snd_ctl_new1(&zxr_direct_output, chip));
	if (err)
		return err;
	/*
	 * Master Playback Switch stays last, so no mixer ID moves. Its DAC amp
	 * mute is applied by zxr_set_volume() on output changes and bring-up;
	 * zxr_set_direct_mute() owns the Direct pin from its own put.
	 */
	return snd_ctl_add(chip->card, snd_ctl_new1(&zxr_master_switch, chip));
}

static int zxr_headphone_gain_get(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	/* This is the user's requested 600 ohm state, not the last relay
	 * write. Reading it must not turn it into 0 after an output switch,
	 * resume or a protection-forced low. */
	value->value.integer.value[0] = chip->zxr_hp_load_requested;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_headphone_gain_put(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long high = value->value.integer.value[0];
	bool was_valid = false, was_high = false, changed = false;
	bool direct;
	int err, recovery;

	if (high != 0 && high != 1)
		return -EINVAL;

	mutex_lock(&chip->zxr_mutex);
	direct = chip->zxr_output == ZXR_DIRECT;
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	changed = chip->zxr_hp_load_requested != high;
	if (!zxr_acm_headphones_active(chip)) {
		/* Not on the ACM headphones: keep the request for the next
		 * selection, but do not drive a relay that is out of path. */
		chip->zxr_hp_load_requested = high;
		err = changed;
		goto out;
	}
	if (!chip->zxr_output_valid) {
		err = -EBUSY;
		goto out;
	}
	/* Record the choice before touching the relay: it is the property
	 * that survives an output switch, suspend or a failed write. */
	chip->zxr_hp_load_requested = high;
	was_valid = chip->zxr_hp_gain_valid;
	was_high = chip->zxr_hp_high_gain;
	if (was_valid && high == was_high) {
		/* Off can reopen the pin after a failed change. On Direct the
		 * Master switch keeps a muted pin parked. */
		if (!high) {
			err = zxr_enable_acm_hp_pins(chip, direct);
			if (err) {
				zxr_level_invalid(chip);
				goto notify;
			}
		}
		err = changed;
		goto out;
	}
	/* Mute only the analog headphone pin while the relay changes. */
	err = zxr_set_output_pin(chip, ZXR_ACM_HP_PIN, 0);
	if (err) {
		/* The pin may be muted even if the readback failed. */
		chip->zxr_hp_gain_valid = false;
		zxr_level_invalid(chip);
		goto notify;
	}
	if (high) {
		err = zxr_set_volume(chip, chip->zxr_volume);
		if (err)
			goto recover_low;
	}
	err = zxr_set_headphone_gain(chip, high);
	err = err ?: zxr_enable_acm_hp_pins(chip, direct);
	if (err)
		goto recover_low;
	err = changed;
	goto out;

recover_low:
	/* An unverified pin enable may have taken effect. Mute again first. */
	recovery = zxr_set_output_pin(chip, ZXR_ACM_HP_PIN, 0);
	recovery = recovery ?: zxr_set_headphone_gain(chip, false);
	recovery = recovery ?: zxr_set_volume(chip, chip->zxr_volume);
	recovery = recovery ?: zxr_enable_acm_hp_pins(chip, direct);
	if (recovery) {
		chip->zxr_hp_gain_valid = false;
		zxr_level_invalid(chip);
		dev_warn_ratelimited(chip->dev,
				     "ZxR: headphone gain recovery failed (%d); retry Low gain\n",
				     recovery);
	}
notify:
	zxr_headphone_gain_notify(chip, was_valid, was_high);
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const struct snd_kcontrol_new zxr_headphone_gain = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "ACM 600 Ohm Gain",
	.info = snd_ctl_boolean_mono_info,
	.get = zxr_headphone_gain_get,
	.put = zxr_headphone_gain_put,
};

static int zxr_gain_applied_info(struct snd_kcontrol *kc,
				 struct snd_ctl_elem_info *info)
{
	static const char * const names[] = { "Unknown", "Low", "High" };

	return snd_ctl_enum_info(info, 1, ARRAY_SIZE(names), names);
}

static int zxr_gain_applied_get(struct snd_kcontrol *kc,
				struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.enumerated.item[0] = !chip->zxr_hp_gain_valid ? 0 :
					  chip->zxr_hp_high_gain ? 2 : 1;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static const struct snd_kcontrol_new zxr_gain_applied = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "ACM Gain Applied",
	.access = SNDRV_CTL_ELEM_ACCESS_READ | SNDRV_CTL_ELEM_ACCESS_VOLATILE,
	.info = zxr_gain_applied_info,
	.get = zxr_gain_applied_get,
};

static int zxr_add_applied_gain(struct creative_chip *chip)
{
	return snd_ctl_add(chip->card, snd_ctl_new1(&zxr_gain_applied, chip));
}

static int zxr_mic_boost_info(struct snd_kcontrol *kc,
			      struct snd_ctl_elem_info *info)
{
	info->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	info->count = 1;
	info->value.integer.min = 0;
	info->value.integer.max = ZXR_MIC_BOOST_MAX;
	return 0;
}

static int zxr_mic_boost_get(struct snd_kcontrol *kc,
			     struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	int err;

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] = chip->zxr_mic_boost;
	err = chip->zxr_boost_dirty && !chip->zxr_mic_needs_setup ? -EIO : 0;
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static int zxr_mic_boost_put(struct snd_kcontrol *kc,
			     struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long boost = value->value.integer.value[0];
	int err;

	if (boost < 0 || boost > ZXR_MIC_BOOST_MAX)
		return -EINVAL;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	if (chip->zxr_mic_needs_setup) {
		err = boost != chip->zxr_mic_boost;
		chip->zxr_mic_boost = boost;
		goto out;
	}
	if (!chip->zxr_boost_dirty && boost == chip->zxr_mic_boost)
		goto out;
	err = zxr_set_mic_boost(chip, boost);
	if (err) {
		chip->zxr_boost_dirty = !!zxr_set_mic_boost(chip, chip->zxr_mic_boost);
		if (chip->zxr_boost_dirty)
			zxr_capture_unprepare(chip);
		goto out;
	}
	chip->zxr_boost_dirty = false;
	chip->zxr_mic_boost = boost;
	err = 1;
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static int zxr_capture_volume_info(struct snd_kcontrol *kc,
				   struct snd_ctl_elem_info *info)
{
	info->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	info->count = 2;
	info->value.integer.min = 0;
	info->value.integer.max = ZXR_CAPTURE_MAX;
	return 0;
}

static int zxr_capture_volume_get(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	int err;

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] = chip->zxr_capture_volume[0];
	value->value.integer.value[1] = chip->zxr_capture_volume[1];
	err = chip->zxr_capture_dirty && !chip->zxr_mic_needs_setup ? -EIO : 0;
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

/* Call with zxr_mutex held and try to restore settings after a failed write. */
static int zxr_capture_update(struct creative_chip *chip, const u8 volume[2],
			       bool enabled)
{
	int err = zxr_mixer_ready(chip);

	if (err)
		return err;
	if ((!chip->zxr_capture_dirty || chip->zxr_mic_needs_setup) &&
	    !memcmp(chip->zxr_capture_volume, volume,
		    sizeof(chip->zxr_capture_volume)) &&
	    chip->zxr_capture_enabled == enabled)
		return 0;

	if (!chip->zxr_mic_needs_setup) {
		err = zxr_set_capture(chip, volume, enabled);
		if (err) {
			chip->zxr_capture_dirty = !!zxr_set_capture(chip,
				chip->zxr_capture_volume, chip->zxr_capture_enabled);
			if (chip->zxr_capture_dirty)
				zxr_capture_unprepare(chip);
			return err;
		}
		chip->zxr_capture_dirty = false;
	}
	chip->zxr_capture_volume[0] = volume[0];
	chip->zxr_capture_volume[1] = volume[1];
	chip->zxr_capture_enabled = enabled;
	return 1;
}

static int zxr_capture_volume_put(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long left = value->value.integer.value[0];
	long right = value->value.integer.value[1];
	u8 volume[2];
	int err;

	if (left < 0 || left > ZXR_CAPTURE_MAX ||
	    right < 0 || right > ZXR_CAPTURE_MAX)
		return -EINVAL;
	volume[0] = left;
	volume[1] = right;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_capture_update(chip, volume, chip->zxr_capture_enabled);
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static int zxr_capture_switch_get(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	int err;

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] = chip->zxr_capture_enabled;
	err = chip->zxr_capture_dirty && !chip->zxr_mic_needs_setup ? -EIO : 0;
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static int zxr_capture_switch_put(struct snd_kcontrol *kc,
				  struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long enabled = value->value.integer.value[0];
	int err;

	if (enabled != 0 && enabled != 1)
		return -EINVAL;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_capture_update(chip, chip->zxr_capture_volume, enabled);
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

/*
 * "Rear RCA In Mute Switch": DBpro RCA line-in (PCM 6) only.
 *
 * There is no usable capture gain on this path. ADC 0x08's input-amp
 * register accepts 0..23 (caps 0x00031700: offset 0, 23 steps of 0.75 dB)
 * and reads back exactly what is written, but it is not in the RCA audio
 * path: the captured level is bit-identical at every step. Pin 0x11 has
 * no amp (caps 0x0) and the converter's only connection is [0x11], so
 * there is no other gain element to program. The one real control is
 * pin 0x11's input enable: 0x24 = unmuted, 0x00 = muted. Exposing an
 * inert volume slider would be misleading, so only the mute is exposed.
 * The switch stores its state even when the line-in is closed and is
 * applied at prepare and on put while the stream is open. It does not
 * touch ADC 0x09 (optical in) or ADC 0x07 (mic).
 */
static int zxr_line_in_mute_get(struct snd_kcontrol *kc,
				struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);

	mutex_lock(&chip->zxr_mutex);
	value->value.integer.value[0] = chip->zxr_line_in_enabled;
	mutex_unlock(&chip->zxr_mutex);
	return 0;
}

static int zxr_line_in_mute_put(struct snd_kcontrol *kc,
				struct snd_ctl_elem_value *value)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	long enabled = value->value.integer.value[0];
	bool changed;
	int err = 0;

	if (enabled != 0 && enabled != 1)
		return -EINVAL;

	mutex_lock(&chip->zxr_mutex);
	changed = chip->zxr_line_in_enabled != enabled;
	if (chip->zxr_line_in_prepared) {
		err = zxr_mixer_ready(chip);
		if (err)
			goto out;
		err = zxr_line_in_write(chip, enabled);
		if (err)
			goto out;
	}
	chip->zxr_line_in_enabled = enabled;
	err = changed;
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static const DECLARE_TLV_DB_SCALE(zxr_capture_tlv, -9000, 100, 0);

static const struct snd_kcontrol_new zxr_capture_controls[] = {
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Mic Gain Capture Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE |
			  SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.info = zxr_mic_boost_info,
		.get = zxr_mic_boost_get,
		.put = zxr_mic_boost_put,
		.tlv.p = mic_boost_tlv,
	}, {
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Capture Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE |
			  SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.info = zxr_capture_volume_info,
		.get = zxr_capture_volume_get,
		.put = zxr_capture_volume_put,
		.tlv.p = zxr_capture_tlv,
	}, {
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Capture Switch",
		.info = snd_ctl_boolean_mono_info,
		.get = zxr_capture_switch_get,
		.put = zxr_capture_switch_put,
	}, {
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Rear RCA In Mute Switch",
		.info = snd_ctl_boolean_mono_info,
		.get = zxr_line_in_mute_get,
		.put = zxr_line_in_mute_put,
	},
};

static int zxr_add_controls(struct creative_chip *chip)
{
	struct snd_kcontrol *gain;
	unsigned int i;
	int err;

	err = snd_ctl_add(chip->card, snd_ctl_new1(&zxr_master_volume, chip));
	for (i = 0; !err && i < ARRAY_SIZE(zxr_capture_controls); i++)
		err = snd_ctl_add(chip->card,
				  snd_ctl_new1(&zxr_capture_controls[i], chip));
	for (i = 0; !err && i < ARRAY_SIZE(zxr_infx_controls); i++)
		err = snd_ctl_add(chip->card,
				  snd_ctl_new1(&zxr_infx_controls[i], chip));
	if (err)
		return err;

	gain = snd_ctl_new1(&zxr_headphone_gain, chip);
	err = snd_ctl_add(chip->card, gain);
	if (!err)
		chip->zxr_hp_gain_ctl = gain;
	return err;
}

int creative_zxr_hold_reset(struct creative_chip *chip)
{
	u32 ctl;
	int err;

	creative_zxr_dbpro_invalidate(chip, false);
	chip->zxr_in_reset = false;
	if (chip->pci->current_state != PCI_D0 ||
	    pci_dev_is_disconnected(chip->pci))
		return -ETIMEDOUT;
	creative_hda_writel(chip, AZX_REG_GCTL, 0);
	err = readl_poll_timeout(chip->hda_regs + AZX_REG_GCTL, ctl,
				 !(ctl & AZX_GCTL_RESET), 1000, 20000);
	if (!err && !ae9_pci_pending_clear(chip->pci))
		err = -ETIMEDOUT;
	if (!err && READ_ONCE(chip->dma_fault) &&
	    !creative_ae9_dma_contain(chip))
		err = -ETIMEDOUT;
	chip->zxr_in_reset = !err;
	if (!err)
		creative_ae9_release_retained_dma(chip);
	return err;
}

static int zxr_hda_start(struct creative_chip *chip)
{
	u16 gcap = creative_hda_readw(chip, AZX_REG_GCAP);
	unsigned int inputs = FIELD_GET(AZX_GCAP_ISS, gcap);
	u16 statests;
	int err;

	if (gcap == U16_MAX || !FIELD_GET(AZX_GCAP_OSS, gcap) || !inputs)
		return -ENODEV;
	if (chip->zxr_wuh_pcm && inputs <= AE9_WUH_STREAM_IDX)
		return -ENODEV;
	chip->playback_stream_base = 0x80 + 0x20 * inputs;
	chip->playback_stream_tag = 1;

	creative_hda_writel(chip, AZX_REG_INTCTL, 0);
	err = creative_zxr_hold_reset(chip);
	if (err)
		return err;
	chip->zxr_in_reset = false;
	err = creative_ae9_hw_reset(chip);
	if (err)
		return err;

	/* Accept DSP reply announcements before starting the CORB and RIRB. */
	creative_hda_writel(chip, AZX_REG_GCTL, AZX_GCTL_RESET | AZX_GCTL_UNSOL);
	chip->unsol_parked = false;
	msleep(CREATIVE_CODEC_PROBE_DELAY_MS);
	statests = creative_hda_readw(chip, AZX_REG_STATESTS);
	if (statests == U16_MAX)
		return -ENODEV;
	chip->codec_mask = statests & 0x0f;
	creative_hda_writew(chip, AZX_REG_STATESTS, chip->codec_mask);
	dev_info(chip->dev, "ZxR: GCAP %#06x, STATESTS %#06x, output SD base %#x\n",
		 gcap, statests, chip->playback_stream_base);
	if (READ_ONCE(chip->dma_fault) || READ_ONCE(chip->unloading))
		return -EIO;
	pci_set_master(chip->pci);
	if (READ_ONCE(chip->dma_fault) || READ_ONCE(chip->unloading)) {
		creative_ae9_dma_contain(chip);
		return -EIO;
	}
	err = creative_ae9_corb_init(chip);
	if (err)
		return err;
	return zxr_identify(chip);
}

static int zxr_bringup(struct creative_chip *chip)
{
	int err, clock_err = 0;

	mutex_lock(&chip->zxr_mutex);
	if (READ_ONCE(chip->dma_fault) || READ_ONCE(chip->unloading)) {
		err = -EIO;
		goto out;
	}
	if (!chip->card) {
		INIT_DELAYED_WORK(&chip->zxr_jack_work, zxr_jack_work);
		INIT_WORK(&chip->zxr_dbpro_work, creative_zxr_dbpro_work);
		chip->zxr_volume[0] = ZXR_VOLUME_DEFAULT;
		chip->zxr_volume[1] = ZXR_VOLUME_DEFAULT;
		/* Windows starts with the Master switch on; the value is kept
		 * across suspend so bring-up re-applies the same mute state.
		 */
		chip->zxr_muted = false;
		/*
		 * Windows VolumeSettings: Mic1Topo_Volume=+3 dB and
		 * Mic1Topo_Boost=+30 dB. Capture Volume is 1 dB/step with
		 * 0 dB at ZXR_CAPTURE_ZERO_DB (0x5a); the boost control is
		 * 0..ZXR_MIC_BOOST_MAX in 10 dB steps. The 0.75 dB/step
		 * register is the inert DBpro RCA line-in amp, not this path.
		 */
		chip->zxr_capture_volume[0] = ZXR_CAPTURE_ZERO_DB + 3;
		chip->zxr_capture_volume[1] = ZXR_CAPTURE_ZERO_DB + 3;
		chip->zxr_mic_boost = ZXR_MIC_BOOST_MAX;
		chip->zxr_capture_enabled = true;
		chip->zxr_line_in_enabled = true;
		/*
		 * Windows' monitoring slider is an endpoint volume with no
		 * static default; 100% keeps the proven full-mix loopback
		 * value (0) so the new control changes nothing until used.
		 */
		chip->zxr_monitor_level = 100;
		chip->zxr_infx_requested = zxr_infx_defaults;
		err = zxr_outfx_init(chip);
		if (err)
			goto out;
	}
	chip->zxr_codec_valid = false;
	chip->zxr_streams_touched = false;
	chip->zxr_mic_needs_setup = false;
	zxr_route_valid(chip, false);
	zxr_output_valid(chip, false);
	chip->zxr_jack_valid = false;
	chip->zxr_capture_primed = false;
	chip->zxr_line_in_prepared = false;
	chip->zxr_capture_diag_done = false;
	chip->zxr_winfw_unmute_logged = false;
	chip->card_hung = false;
	chip->card_gone = false;
	chip->corb_to_run = 0;
	chip->codec_ok_mask = 0;
	WRITE_ONCE(chip->pb_format, 0);
	chip->zxr_playback_nid = 0;
	chip->zxr_direct_cleanup = false;
	chip->zxr_dsp_playback_ref = ZXR_DSP_REF_ABSENT;
	chip->zxr_processed_route_ready = false;
	chip->zxr_src_clock = 0;
	WRITE_ONCE(chip->cap_format, 0);
	WRITE_ONCE(chip->zxr_wuh_format, 0);
	chip->zxr_wuh_pin_touched = false;
	chip->zxr_monitor_active = false;
	WRITE_ONCE(chip->dsp_done, 0);
	creative_dsp_chipio_addr_invalidate();

	err = zxr_hda_start(chip);
	if (err) {
		dev_err(chip->dev, "ZxR: HDA/codec probe failed (%d)\n", err);
		goto out;
	}
	err = zxr_prepare_codec(chip);
	if (err) {
		dev_err(chip->dev, "ZxR: codec setup failed (%d)\n", err);
		goto out;
	}
	/* Enable the DSP widget after the group resets, before DSP_INIT. */
	err = zxr_write(chip, WIDGET_DSP_CTRL, AC_VERB_SET_UNSOLICITED_ENABLE,
			AC_USRSP_EN);
	if (err)
		dev_warn(chip->dev,
			 "ZxR: DSP reply announcement setup failed (%d)\n", err);
	err = creative_zxr_load_firmware(chip);
	if (err)
		goto out;
	chip->zxr_streams_touched = true;
	/*
	 * Windows firmware ABI (zxr_winfw=1, zxr_winfw_abi=1): release the
	 * stream-engine hold at DSP start and send the two post-load defaults
	 * before route init, exactly as the Windows DSP-load path does.
	 */
	if (creative_zxr_winfw_abi(chip)) {
		err = zxr_win_hold_pulse(chip, "DSP start");
		if (!err)
			err = zxr_win_post_load_defaults(chip);
		if (err) {
			dev_err(chip->dev,
				"ZxR: Windows firmware ABI setup failed (%d)\n",
				err);
			goto out;
		}
	}
	err = zxr_route_init(chip, &clock_err);
	if (err) {
		dev_err(chip->dev, "ZxR: routing failed (%d)\n", err);
		goto out;
	}
	if (clock_err)
		err = clock_err;
	else if (chip->zxr_output == ZXR_DIRECT)
		err = zxr_apply_output(chip, ZXR_DIRECT, false);
	else
		err = zxr_setup_output(chip, chip->zxr_output == ZXR_SPEAKERS);
	if (creative_ae9_dead(chip))
		err = -ENODEV;
	if (err) {
		int mute_err;

		if (err == -ENODEV) {
			dev_err(chip->dev, "ZxR: output routing failed (%d)\n", err);
			goto out;
		}
		/* Keep capture available only after confirming the outputs are off. */
		mute_err = zxr_mute_pins(chip);
		if (creative_ae9_dead(chip))
			mute_err = -ENODEV;
		if (mute_err) {
			dev_err(chip->dev,
				"ZxR: output routing failed (%d), output mute failed (%d)\n",
				err, mute_err);
			err = mute_err;
			goto out;
		}
		dev_warn(chip->dev, "ZxR: playback unavailable (%d); reselect the output to retry\n",
			 err);
	} else {
		zxr_output_valid(chip, true);
	}
	memset(&chip->zxr_infx_applied, 0, sizeof(chip->zxr_infx_applied));
	zxr_route_valid(chip, !chip->zxr_mic_needs_setup);
	err = creative_ae9_dead(chip) ? -ENODEV : 0;
	if (err)
		goto out;
	/*
	 * The firmware/DSP bring-up resets the codec side and wipes the pin
	 * configuration defaults written by zxr_prepare_codec(). Apply the
	 * table again now that DSP setup is complete; the readback here is the
	 * one that reports a real mismatch.
	 */
	err = zxr_set_pin_configs(chip);
	if (err)
		goto out;
	WRITE_ONCE(chip->dsp_done, 1);
	WRITE_ONCE(chip->suspended, false);
	/* The bring-up reset the DSP: put a requested hardware monitor back. */
	zxr_monitor_sync(chip);
	dev_info(chip->dev, "ZxR: %s, microphone %s\n",
		 !chip->zxr_output_valid ? "playback unavailable" :
		 chip->zxr_output == ZXR_DIRECT ? "RCA Direct Stereo selected" :
		 chip->zxr_output == ZXR_SPEAKERS ? "RCA speakers configured" :
		 "ACM headphones configured",
		 chip->zxr_mic_needs_setup ? "waiting for D0" : "configured");
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static void zxr_shutdown(struct creative_chip *chip, const char *why)
{
	bool codec_io, was_valid, was_high, contained;
	unsigned int i;
	int err = 0, mic_err, gain_err, mon_err;

	zxr_cancel_works(chip);
	/* Remove and probe unwind can reach here after snd_card_free(). */
	if (chip->card) {
		for (i = 0; i < chip->npcms; i++)
			snd_pcm_suspend_all(chip->pcms[i]);
	}
	mutex_lock(&chip->zxr_mutex);
	zxr_output_valid(chip, false);
	chip->zxr_jack_valid = false;
	/* Never leave the internal mic loopbacks armed across suspend or
	 * unload; the requested switch state is restored on the next bring-up. */
	if (READ_ONCE(chip->dsp_done) && !creative_ae9_dead(chip)) {
		mon_err = zxr_monitor_write(chip, false);
		if (mon_err)
			dev_warn(chip->dev,
				 "ZxR: mic monitor shutdown failed (%d)\n",
				 mon_err);
	}
	chip->zxr_monitor_active = false;
	WRITE_ONCE(chip->dsp_done, 0);
	ae9_irq_hands_off(chip);
	if (chip->zxr_irq_registered)
		synchronize_irq(chip->pci->irq);
	/* Stop the optical-in signal watch before the DBpro powers down. */
	creative_ae9_sense_stop(chip);
	creative_zxr_optical_shutdown(chip);
	codec_io = chip->corb_buf && chip->zxr_codec_valid &&
		   !creative_ae9_dead(chip);
	was_valid = chip->zxr_hp_gain_valid;
	was_high = chip->zxr_hp_high_gain;
	if (codec_io) {
		err = zxr_mute_pins(chip);
		/* A different pin may have failed after the ACM pin was muted. */
		gain_err = err ? zxr_set_output_pin(chip, ZXR_ACM_HP_PIN, 0) : 0;
		/* Protection sequence: park the relay low, but keep the user's
		 * 600 ohm request so bring-up can re-apply it. */
		gain_err = gain_err ?: zxr_set_headphone_gain(chip, false);
		if (gain_err) {
			chip->zxr_hp_gain_valid = false;
			dev_warn(chip->dev,
				 "ZxR: headphone gain shutdown incomplete (%d)\n",
				 gain_err);
		}
	} else {
		chip->zxr_hp_gain_valid = false;
	}
	zxr_headphone_gain_notify(chip, was_valid, was_high);
	if (codec_io) {
		if (!err) {
			mic_err = zxr_write(chip, ZXR_MIC_PIN,
					    AC_VERB_SET_PIN_WIDGET_CONTROL, 0);
			if (mic_err)
				dev_warn(chip->dev,
					 "ZxR: mic pin shutdown failed (%d)\n", mic_err);
		}
		/* Leave line-in at 0 dB, muted; prepare restores the slider. */
		zxr_line_in_restore_locked(chip);
		if (!err && chip->zxr_streams_touched) {
			err = zxr_stream(chip, 0x03, false);
			err = err ?: zxr_stream(chip, 0x04, false);
			err = err ?: zxr_stop_playback_route(chip);
			if (chip->zxr_dsp_playback_ref == ZXR_DSP_REF_OWNED)
				err = err ?: zxr_stream(chip, ZXR_DSP_PLAYBACK_STREAM, false);
			err = err ?: zxr_rate(chip, 0x41, ZXR_SR_192);
			err = err ?: zxr_rate(chip, 0x91, ZXR_SR_192);
			err = err ?: creative_dsp_chipio_write(chip, 0x18a020, 0x83);
		}
		zxr_release_wuh(chip);
		err = err ?: zxr_write(chip, 1, AC_VERB_SET_POWER_STATE, AC_PWRST_D3);
		err = err ?: zxr_chip_verb(chip, VENDOR_CHIPIO_CT_EXTENSIONS_ENABLE, 0);
		if (err)
			dev_warn(chip->dev, "ZxR: codec shutdown incomplete (%d)\n", err);
	} else {
		chip->zxr_line_in_prepared = false;
	}
	if (chip->corb_buf)
		creative_ae9_corb_free(chip);
	err = creative_zxr_hold_reset(chip);
	contained = creative_ae9_dma_contain(chip);
	if (err)
		dev_warn(chip->dev, "ZxR: controller reset timed out (%d)\n", err);
	if ((err || !contained) && !pci_dev_is_disconnected(chip->pci)) {
		chip->zxr_in_reset = false;
		creative_ae9_dma_fault(chip);
	}
	dev_info(chip->dev, "ZxR: %s, reset %s, PCI containment %s\n",
		 why, err ? "unconfirmed" : "confirmed",
		 contained ? "confirmed" : "unconfirmed");
	mutex_unlock(&chip->zxr_mutex);
	if (chip->zxr_dbpro_work.func)
		flush_work(&chip->zxr_dbpro_work);
}

static const struct ae9_board_ops zxr_ops = {
	.pcm_init = creative_zxr_pcm_init,
	.cancel_works = zxr_cancel_works,
};

const struct ae9_board ae9_board_zxr = {
	.subsys = CREATIVE_SUBSYS_ZXR_PCI,
	.name = "Sound Blaster ZxR",
	.ops = &zxr_ops,
};
