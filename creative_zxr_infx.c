// SPDX-License-Identifier: GPL-2.0-or-later
// ZxR CrystalVoice mixer settings and application to the microphone path.

#define ZXR_CV_MODULE		0x95
#define ZXR_CV_AEC		0x00
#define ZXR_CV_NR		0x04
#define ZXR_CV_NR_LEVEL		0x05
#define ZXR_CV_FOCUS		0x06
#define ZXR_CV_FOCUS_SETUP	0x07
#define ZXR_CV_FOCUS_WIDTH	0x08
#define ZXR_CV_MORPH		0x0a
#define ZXR_CV_SVM		0x2c
#define ZXR_CV_SVM_LEVEL	0x2d
#define ZXR_CV_MICEQ		0x13
#define ZXR_CV_MICEQ_BAND0	0x14
#define ZXR_MICEQ_BANDS		8
/*
 * The Windows DSP command map proves the Mic EQ gain group is a float in
 * dB with 0.1 dB panel resolution (13-dsp-command-map.md 3.1), but the
 * slider limits come from the driver's runtime GetParamInfo and are not
 * in the static files. The recovered Windows preset curves span -5..+12 dB,
 * so expose +/-12 dB in 0.1 dB steps, the same convention as the proven
 * Graphic EQ control. Flat is 0 and the equalizer starts off.
 */
#define ZXR_MICEQ_GAIN_MIN	(-120)	/* tenths of a dB */
#define ZXR_MICEQ_GAIN_MAX	120

static const struct zxr_infx_state zxr_infx_defaults = {
	.value = {
		[ZXR_INFX_NR] = 1,
		[ZXR_INFX_AEC] = 1,
		[ZXR_INFX_NR_LEVEL] = 50,
		[ZXR_INFX_SVM_LEVEL] = 74,
		[ZXR_INFX_FOCUS_WIDTH] = 30,
	},
};

static int zxr_voice_switch(struct creative_chip *chip, u8 request, bool on)
{
	return zxr_effect_scp(chip, ZXR_CV_MODULE, request, on ? 0x3f800000 : 0);
}

static bool zxr_voice_changed(const s16 *old, const s16 *next,
			      enum zxr_infx_control id)
{
	return !old || old[id] != next[id];
}

static bool zxr_voice_param_changed(const s16 *old, const s16 *next,
				    enum zxr_infx_control sw,
				    enum zxr_infx_control param)
{
	return next[sw] && (zxr_voice_changed(old, next, sw) ||
			    zxr_voice_changed(old, next, param));
}

static int zxr_voice_morph(struct creative_chip *chip, const s16 *next,
			   const s16 *old)
{
	const struct creative_ae9_voicefx_preset *presets;
	unsigned int count, i, preset = next[ZXR_INFX_MORPH_PRESET];
	int err = 0;

	if (!zxr_voice_param_changed(old, next, ZXR_INFX_MORPH,
				     ZXR_INFX_MORPH_PRESET)) {
		if (zxr_voice_changed(old, next, ZXR_INFX_MORPH))
			return zxr_voice_switch(chip, ZXR_CV_MORPH, false);
		return 0;
	}

	presets = creative_ae9_voicefx_presets(&count);
	if (preset >= count)
		return -EINVAL;
	if (old && old[ZXR_INFX_MORPH])
		err = zxr_voice_switch(chip, ZXR_CV_MORPH, false);
	/* The hardware switch is independent of the selected voice. */
	for (i = 1; !err && i < ARRAY_SIZE(presets[preset].vals); i++)
		err = zxr_effect_scp(chip, ZXR_CV_MODULE, ZXR_CV_MORPH + i,
				    presets[preset].vals[i]);
	return err ?: zxr_voice_switch(chip, ZXR_CV_MORPH, true);
}

/*
 * Mic EQ, module 0x95: the enable word at request 0x13 and the eight band
 * gains at 0x14..0x1b, each an IEEE-754 float in dB. The map recovered the
 * whole group (table + feature definition + AE-9 code); the centre
 * frequency (0x1c..0x23) and width (0x24..0x2b) groups are only [D] and
 * have no documented range, so this driver leaves them at the firmware
 * defaults Windows' own boot relies on and does not write them.
 *
 * Bands go before the enable so the first processed frame does not use
 * stale gains. A single band change is sent on its own; enabling sends all
 * eight, matching the Windows preset-apply path.
 */
static int zxr_miceq_apply(struct creative_chip *chip, const s16 *next,
			   const s16 *old)
{
	bool enable = zxr_voice_changed(old, next, ZXR_INFX_MICEQ);
	unsigned int i;
	int err = 0;

	if (!next[ZXR_INFX_MICEQ])
		return enable ? zxr_voice_switch(chip, ZXR_CV_MICEQ, false) : 0;

	for (i = 0; i < ZXR_MICEQ_BANDS; i++) {
		enum zxr_infx_control id = ZXR_INFX_MICEQ_BAND0 + i;

		if (!enable && !zxr_voice_changed(old, next, id))
			continue;
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE,
					    ZXR_CV_MICEQ_BAND0 + i,
					    fx_f32(next[id], 10));
	}
	if (!err && enable)
		err = zxr_voice_switch(chip, ZXR_CV_MICEQ, true);
	return err;
}

static int zxr_program_voice(struct creative_chip *chip, const s16 *next,
			     const s16 *old)
{
	int err;

	/*
	 * Windows' voice/factory block starts with the fixed three-band
	 * VoiceFX setup: 400/1400/2000 Hz, all three bands enabled, the two
	 * following slots off (0x95/0b..12, captured in the factory reset).
	 */
	if (!old) {
		err = zxr_effect_scp(chip, ZXR_CV_MODULE, 0x0b, ae9_int_f32(400));
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x0c, ae9_int_f32(1400));
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x0d, ae9_int_f32(2000));
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x0e, 0x3f800000);
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x0f, 0x3f800000);
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x10, 0x3f800000);
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x11, 0);
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, 0x12, 0);
		if (err)
			return err;
	}

	err = zxr_voice_morph(chip, next, old);
	if (zxr_voice_param_changed(old, next, ZXR_INFX_NR, ZXR_INFX_NR_LEVEL))
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, ZXR_CV_NR_LEVEL,
					   fx_f32(next[ZXR_INFX_NR_LEVEL], 100));
	if (zxr_voice_changed(old, next, ZXR_INFX_NR)) {
		err = err ?: zxr_voice_switch(chip, ZXR_CV_NR, next[ZXR_INFX_NR]);
		err = err ?: zxr_effect_scp(chip, 0x47, 0x00,
					   next[ZXR_INFX_NR] ? 0x3f800000 : 0);
	}
	if (zxr_voice_changed(old, next, ZXR_INFX_AEC))
		err = err ?: zxr_voice_switch(chip, ZXR_CV_AEC, next[ZXR_INFX_AEC]);
	if (zxr_voice_param_changed(old, next, ZXR_INFX_SVM, ZXR_INFX_SVM_LEVEL))
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, ZXR_CV_SVM_LEVEL,
					   fx_f32(next[ZXR_INFX_SVM_LEVEL], 100));
	if (zxr_voice_changed(old, next, ZXR_INFX_SVM))
		err = err ?: zxr_voice_switch(chip, ZXR_CV_SVM, next[ZXR_INFX_SVM]);
	if (next[ZXR_INFX_FOCUS] && zxr_voice_changed(old, next, ZXR_INFX_FOCUS))
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, ZXR_CV_FOCUS_SETUP,
					   0x3d4ccccd); /* Windows' 0.05 */
	if (zxr_voice_param_changed(old, next, ZXR_INFX_FOCUS, ZXR_INFX_FOCUS_WIDTH))
		err = err ?: zxr_effect_scp(chip, ZXR_CV_MODULE, ZXR_CV_FOCUS_WIDTH,
					   ae9_int_f32(next[ZXR_INFX_FOCUS_WIDTH]));
	if (zxr_voice_changed(old, next, ZXR_INFX_FOCUS))
		err = err ?: zxr_voice_switch(chip, ZXR_CV_FOCUS, next[ZXR_INFX_FOCUS]);
	err = err ?: zxr_miceq_apply(chip, next, old);
	return err;
}

static bool zxr_infx_reroute(const s16 *old, const s16 *next)
{
	return zxr_voice_changed(old, next, ZXR_INFX_MASTER) ||
	       zxr_voice_changed(old, next, ZXR_INFX_FOCUS);
}

/* Called with zxr_mutex held, after the mic power and binding checks. */
static int zxr_switch_infx(struct creative_chip *chip, const s16 *next,
			   const s16 *old, u8 binding)
{
	static const s16 off[ZXR_INFX_COUNT];
	int err;

	if (!zxr_infx_reroute(old, next))
		return next[ZXR_INFX_MASTER] ? zxr_program_voice(chip, next, old) : 0;

	err = zxr_write(chip, ZXR_ADC, AC_VERB_SET_CHANNEL_STREAMID, 0);
	err = err ?: zxr_program_voice(chip, off, NULL);
	if (err)
		return err;
	if (next[ZXR_INFX_MASTER]) {
		err = zxr_enable_infx(chip, next[ZXR_INFX_FOCUS],
				      !old || old[ZXR_INFX_MASTER]);
		err = err ?: zxr_program_voice(chip, next, off);
	} else {
		err = zxr_setup_mic(chip);
	}
	return err ?: zxr_write(chip, ZXR_ADC, AC_VERB_SET_CHANNEL_STREAMID,
				binding);
}

static int zxr_apply_infx(struct creative_chip *chip,
			  const struct zxr_infx_state *requested, u8 binding)
{
	struct zxr_infx_state next = *requested, previous = { };
	const s16 *old = NULL;
	bool reroute;
	int err, restore;

	lockdep_assert_held(&chip->zxr_mutex);
	if (!next.value[ZXR_INFX_MASTER]) {
		next.value[ZXR_INFX_NR] = 0;
		next.value[ZXR_INFX_AEC] = 0;
		next.value[ZXR_INFX_SVM] = 0;
		next.value[ZXR_INFX_FOCUS] = 0;
		/* The VIP voice processor, Mic EQ included, is bypassed. */
		next.value[ZXR_INFX_MICEQ] = 0;
		/* Windows can route Voice Morph with Voice Clarity off. */
		next.value[ZXR_INFX_MASTER] = next.value[ZXR_INFX_MORPH];
	}
	if (chip->zxr_infx_valid) {
		previous = chip->zxr_infx_applied;
		old = previous.value;
	}
	reroute = zxr_infx_reroute(old, next.value);
	zxr_route_valid(chip, false);
	err = zxr_switch_infx(chip, next.value, old, binding);
	if (err) {
		restore = zxr_switch_infx(chip, previous.value,
					  reroute ? NULL : next.value, binding);
		zxr_route_valid(chip, old && !restore);
		if (restore)
			dev_warn(chip->dev, "ZxR: InFX rollback failed (%d)\n",
				 restore);
		else
			chip->zxr_infx_applied = previous;
		return err;
	}

	chip->zxr_infx_applied = next;
	zxr_route_valid(chip, true);
	if (zxr_voice_changed(old, next.value, ZXR_INFX_MASTER))
		dev_info(chip->dev, "ZxR: InFX %s (ADC stream/channel %#x)\n",
			 next.value[ZXR_INFX_MASTER] ? "enabled" : "disabled",
			 binding);
	if (zxr_voice_changed(old, next.value, ZXR_INFX_NR))
		dev_info(chip->dev, "ZxR: Noise Reduction %s (level %u%%)\n",
			 next.value[ZXR_INFX_NR] ? "enabled" : "disabled",
			 next.value[ZXR_INFX_NR_LEVEL]);
	if (zxr_voice_changed(old, next.value, ZXR_INFX_MICEQ))
		dev_info(chip->dev, "ZxR: Mic EQ %s\n",
			 next.value[ZXR_INFX_MICEQ] ? "enabled" : "disabled");
	return 0;
}

static void zxr_infx_range(enum zxr_infx_control id, int *min, int *max)
{
	*min = 0;
	switch (id) {
	case ZXR_INFX_NR_LEVEL:
	case ZXR_INFX_SVM_LEVEL:
		*max = 100;
		break;
	case ZXR_INFX_FOCUS_WIDTH:
		*min = 20;
		*max = 180;
		break;
	case ZXR_INFX_MICEQ_BAND0 ... ZXR_INFX_MICEQ_BAND7:
		*min = ZXR_MICEQ_GAIN_MIN;
		*max = ZXR_MICEQ_GAIN_MAX;
		break;
	case ZXR_INFX_MORPH_PRESET: {
		unsigned int count;

		creative_ae9_voicefx_presets(&count);
		*max = count - 1;
		break;
	}
	default:
		*max = 1;
		break;
	}
}

static int zxr_infx_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *info)
{
	const struct creative_ae9_voicefx_preset *presets;
	unsigned int count, item;
	int min, max;

	if (kc->private_value == ZXR_INFX_MORPH_PRESET) {
		presets = creative_ae9_voicefx_presets(&count);
		item = min_t(unsigned int, info->value.enumerated.item, count - 1);
		info->type = SNDRV_CTL_ELEM_TYPE_ENUMERATED;
		info->count = 1;
		info->value.enumerated.items = count;
		info->value.enumerated.item = item;
		strscpy(info->value.enumerated.name, presets[item].name);
		return 0;
	}
	zxr_infx_range(kc->private_value, &min, &max);
	if (max == 1)
		return snd_ctl_boolean_mono_info(kc, info);
	info->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	info->count = 1;
	info->value.integer.min = min;
	info->value.integer.max = max;
	info->value.integer.step = 1;
	return 0;
}

static int zxr_infx_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *val)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	enum zxr_infx_control id = kc->private_value;
	s16 value;

	mutex_lock(&chip->zxr_mutex);
	value = chip->zxr_infx_requested.value[id];
	mutex_unlock(&chip->zxr_mutex);
	if (id == ZXR_INFX_MORPH_PRESET)
		val->value.enumerated.item[0] = value;
	else
		val->value.integer.value[0] = value;
	return 0;
}

static int zxr_infx_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *val)
{
	struct creative_chip *chip = snd_kcontrol_chip(kc);
	enum zxr_infx_control id = kc->private_value;
	struct zxr_infx_state requested;
	int min, max;
	u32 binding;
	long value;
	bool changed;
	int err;

	if (id == ZXR_INFX_MORPH_PRESET)
		value = val->value.enumerated.item[0];
	else
		value = val->value.integer.value[0];
	zxr_infx_range(id, &min, &max);
	if (value < min || value > max)
		return -EINVAL;

	mutex_lock(&chip->zxr_mutex);
	err = zxr_mixer_ready(chip);
	if (err)
		goto out;
	requested = chip->zxr_infx_requested;
	changed = requested.value[id] != value;
	requested.value[id] = value;
	/* With no prepared PCM, keep the request for the next prepare. */
	if (READ_ONCE(chip->cap_format) && (changed || !chip->zxr_infx_valid)) {
		err = zxr_log_codec_power(chip, "infx-control", true);
		err = err ?: zxr_read(chip, ZXR_MAIN_CAD, ZXR_ADC,
				       AC_VERB_GET_CONV, 0, &binding);
		if (err)
			goto out;
		/* A failed reroute can leave this prepared ADC detached. */
		if (!binding && !chip->zxr_infx_valid)
			binding = ZXR_CAPTURE_TAG << 4;
		if (binding != (ZXR_CAPTURE_TAG << 4)) {
			zxr_route_valid(chip, false);
			err = -EIO;
			goto out;
		}
		err = zxr_apply_infx(chip, &requested, binding);
		if (err)
			goto out;
		/* InFX reroutes the mic: keep the hardware monitor in step. */
		zxr_monitor_sync(chip);
	}
	chip->zxr_infx_requested = requested;
	err = changed;
out:
	if (err < 0 && READ_ONCE(chip->cap_format) && !chip->zxr_infx_valid)
		zxr_capture_xrun(chip);
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

#define ZXR_INFX_CTL(_name, _id) {		\
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,	\
	.name = (_name),			\
	.private_value = (_id),			\
	.info = zxr_infx_info,			\
	.get = zxr_infx_get,			\
	.put = zxr_infx_put,			\
}

/* Mic EQ gains are tenths of a dB, so show the decoder the same scale. */
static const DECLARE_TLV_DB_SCALE(zxr_miceq_tlv, ZXR_MICEQ_GAIN_MIN * 10,
				  10, 0);

#define ZXR_INFX_DB_CTL(_name, _id) {		\
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,	\
	.name = (_name),			\
	.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | \
		  SNDRV_CTL_ELEM_ACCESS_TLV_READ, \
	.tlv.p = zxr_miceq_tlv,			\
	.private_value = (_id),			\
	.info = zxr_infx_info,			\
	.get = zxr_infx_get,			\
	.put = zxr_infx_put,			\
}

static const struct snd_kcontrol_new zxr_infx_controls[] = {
	ZXR_INFX_CTL("Enable InFX Capture Switch", ZXR_INFX_MASTER),
	ZXR_INFX_CTL("Noise Reduction Capture Switch", ZXR_INFX_NR),
	ZXR_INFX_CTL("Noise Reduction Capture Volume", ZXR_INFX_NR_LEVEL),
	ZXR_INFX_CTL("Acoustic Echo Cancellation Capture Switch", ZXR_INFX_AEC),
	ZXR_INFX_CTL("Mic Smart Volume Capture Switch", ZXR_INFX_SVM),
	ZXR_INFX_CTL("Mic Smart Volume Capture Volume", ZXR_INFX_SVM_LEVEL),
	ZXR_INFX_CTL("Voice Focus Capture Switch", ZXR_INFX_FOCUS),
	ZXR_INFX_CTL("Voice Focus Capture Volume", ZXR_INFX_FOCUS_WIDTH),
	ZXR_INFX_CTL("Voice Morphing Capture Switch", ZXR_INFX_MORPH),
	/* A distinct mixer name keeps alsamixer from merging it with the switch. */
	ZXR_INFX_CTL("Voice Morphing Preset Capture Enum", ZXR_INFX_MORPH_PRESET),
	/*
	 * Mic EQ, from the recovered Windows command map: enable 0x95/0x13,
	 * band gains 0x95/0x14..0x1b. The centre frequency and width groups
	 * (0x95/0x1c..0x2b) are only deduced and undocumented in range, so
	 * they are deliberately not exposed; the firmware/Windows boot
	 * defaults stay in place.
	 */
	ZXR_INFX_CTL("Mic EQ Capture Switch", ZXR_INFX_MICEQ),
	ZXR_INFX_DB_CTL("Mic EQ Band 0 Capture Volume", ZXR_INFX_MICEQ_BAND0),
	ZXR_INFX_DB_CTL("Mic EQ Band 1 Capture Volume", ZXR_INFX_MICEQ_BAND1),
	ZXR_INFX_DB_CTL("Mic EQ Band 2 Capture Volume", ZXR_INFX_MICEQ_BAND2),
	ZXR_INFX_DB_CTL("Mic EQ Band 3 Capture Volume", ZXR_INFX_MICEQ_BAND3),
	ZXR_INFX_DB_CTL("Mic EQ Band 4 Capture Volume", ZXR_INFX_MICEQ_BAND4),
	ZXR_INFX_DB_CTL("Mic EQ Band 5 Capture Volume", ZXR_INFX_MICEQ_BAND5),
	ZXR_INFX_DB_CTL("Mic EQ Band 6 Capture Volume", ZXR_INFX_MICEQ_BAND6),
	ZXR_INFX_DB_CTL("Mic EQ Band 7 Capture Volume", ZXR_INFX_MICEQ_BAND7),
};

#undef ZXR_INFX_DB_CTL
#undef ZXR_INFX_CTL

