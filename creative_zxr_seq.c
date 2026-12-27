// SPDX-License-Identifier: GPL-2.0-or-later
// ZxR sequences adapted from Linux v7.3.3 sound/hda/codecs/ca0132.c.
// Copyright (c) 2011 Creative Technology Ltd. (original CA0132 code)
// Included by creative_zxr_core.c for its CORB verb helpers.

static void zxr_bar2_init(struct creative_chip *chip)
{
	static const struct { u16 offset; u32 value; } init[] = {
		{ 0x400, 0 }, { 0x408, 0 }, { 0x40c, 0 },
		{ 0x01c, 0x00880480 }, { 0xc0c, 0x80 },
		{ 0xc00, 0x30 }, { 0xc04, 0 }, { 0xc0c, 0 },
		{ 0xc0c, 3 }, { 0xc0c, 3 }, { 0xc0c, 3 },
		{ 0xc08, 1 }, { 0xc08, 0xf1 }, { 0xc08, 1 },
		{ 0xc08, 0xc7 }, { 0xc08, 0xc1 }, { 0xc04, 0x80 },
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(init); i++)
		creative_ext_writel(chip, init[i].offset, init[i].value);
}

static int zxr_chip_status(struct creative_chip *chip, u32 *status)
{
	return zxr_read(chip, ZXR_MAIN_CAD, WIDGET_CHIP_CTRL,
			VENDOR_CHIPIO_STATUS, 0, status);
}

static int zxr_param(struct creative_chip *chip, u8 id, u8 val)
{
	u32 status;
	int err, io_err;

	if (id < 32 && val < 8)
		return zxr_chip_verb(chip, VENDOR_CHIPIO_PARAM_SET,
				     (val << 5) | id);

	err = read_poll_timeout(zxr_chip_status, io_err, io_err || !status,
				1000, 100000, false, chip, &status);
	if (err && !io_err)
		dev_warn_ratelimited(chip->dev,
				     "ZxR: ChipIO parameter %#x=%#x timed out, status %#x\n",
				     id, val, status);
	if (err || io_err)
		return err ?: io_err;
	err = zxr_chip_verb(chip, VENDOR_CHIPIO_PARAM_EX_ID_SET, id);
	if (err)
		return err;
	return zxr_chip_verb(chip, VENDOR_CHIPIO_PARAM_EX_VALUE_SET, val);
}

static int zxr_rate(struct creative_chip *chip, u8 connection, u8 rate)
{
	int err = zxr_param(chip, CONTROL_PARAM_CONN_POINT_ID, connection);

	return err ?: zxr_param(chip, CONTROL_PARAM_CONN_POINT_SR, rate);
}

static int zxr_8051_write(struct creative_chip *chip, u16 addr,
			  u16 write_verb, u8 value)
{
	int err;

	err = zxr_chip_verb(chip, VENDOR_CHIPIO_8051_ADDRESS_LOW, addr & 0xff);
	if (!err)
		err = zxr_chip_verb(chip, VENDOR_CHIPIO_8051_ADDRESS_HIGH,
				    addr >> 8);
	return err ?: zxr_chip_verb(chip, write_verb, value);
}

static int zxr_pll(struct creative_chip *chip, u8 reg, u8 val)
{
	return zxr_8051_write(chip, reg, VENDOR_CHIPIO_PLL_PMU_WRITE, val);
}

static int zxr_set_output_pin(struct creative_chip *chip, u8 nid, u16 mode)
{
	u32 ctl;
	int err;

	err = zxr_write(chip, nid, AC_VERB_SET_PIN_WIDGET_CONTROL, mode);
	err = err ?: zxr_read(chip, ZXR_MAIN_CAD, nid,
			      AC_VERB_GET_PIN_WIDGET_CONTROL, 0, &ctl);
	if (err)
		return err;
	return (ctl & (AC_PINCTL_OUT_EN | AC_PINCTL_HP_EN)) == mode ? 0 : -EIO;
}

static int zxr_mute_pins(struct creative_chip *chip)
{
	static const u8 pins[] = { ZXR_ACM_HP_PIN, ZXR_REAR_HP_PIN,
				   ZXR_FRONT_PIN, ZXR_REAR_SURR_PIN };
	unsigned int i;
	int err = 0, ret;

	for (i = 0; i < ARRAY_SIZE(pins); i++) {
		ret = zxr_set_output_pin(chip, pins[i], 0);
		if (!err)
			err = ret;
	}
	ret = zxr_write(chip, ZXR_FRONT_PIN, AC_VERB_SET_EAPD_BTLENABLE, 0);
	return err ?: ret;
}

/*
 * Best-effort safety stop after a failed output switch: mute all three GPIO
 * amp lines and the two analog output pins. The caller returns the original
 * error, so the upper layer repeats its own mute.
 */
static void zxr_force_amps_off(struct creative_chip *chip)
{
	zxr_gpio_command(chip, 0x002); /* front amp off */
	zxr_gpio_command(chip, 0x003); /* surround amp off */
	zxr_gpio_command(chip, 0x005); /* HP amp off */
	zxr_set_output_pin(chip, ZXR_FRONT_PIN, 0);
	zxr_set_output_pin(chip, ZXR_ACM_HP_PIN, 0);
}

/* ca0132_init_verbs0/1 as used by QUIRK_ZXR, before the firmware. */
static int zxr_init_verbs(struct creative_chip *chip)
{
	static const struct { u16 verb; u8 value; } init[] = {
		{ 0x70d, 0xf0 }, { 0x70e, 0xfe }, { 0x707, 0x75 },
		{ 0x707, 0xd3 }, { 0x707, 0x09 }, { 0x707, 0x53 },
		{ 0x707, 0xd4 }, { 0x707, 0xef }, { 0x707, 0x75 },
		{ 0x707, 0xd3 }, { 0x707, 0x09 }, { 0x707, 0x02 },
		{ 0x707, 0x37 }, { 0x707, 0x78 }, { 0x53c, 0xce },
		{ 0x575, 0xc9 }, { 0x53d, 0xce }, { 0x5b7, 0xc9 },
		{ 0x70d, 0xe8 }, { 0x70e, 0xfe }, { 0x707, 0x02 },
		{ 0x707, 0x68 }, { 0x707, 0x62 }, { 0x53a, 0xce },
		{ 0x546, 0xc9 }, { 0x53b, 0xce }, { 0x5e8, 0xc9 },
		{ 0x70d, 0x20 }, { 0x70e, 0x19 }, { 0x707, 0x00 },
		{ 0x539, 0xce }, { 0x546, 0xc9 }, { 0x70d, 0xb7 },
		{ 0x70e, 0x09 }, { 0x707, 0x10 }, { 0x70d, 0xaf },
		{ 0x70e, 0x09 }, { 0x707, 0x01 }, { 0x707, 0x05 },
		{ 0x70d, 0x73 }, { 0x70e, 0x09 }, { 0x707, 0x14 },
		{ 0x6ff, 0xc4 },
	};
	unsigned int i;
	int err;

	for (i = 0; i < ARRAY_SIZE(init); i++) {
		err = zxr_chip_verb(chip, init[i].verb, init[i].value);
		if (err)
			return err;
	}
	return 0;
}

/*
 * ZxR pin configuration defaults from ctHda.inf [PinConfig.AddReg],
 * PinConfig\11020033 (byte-for-byte identical in the 2014 and 2020
 * packages). Windows applies these through ctHda!0x80dc (HDA verbs
 * 0x71c..0x71f) for every node; Linux used to leave the codec/BIOS
 * defaults, so pins 0x0c/0x0e (which the ZxR marks "no physical
 * connection") kept jack-detect-capable defaults.
 */
static const struct {
	u8 nid;
	u32 cfg;
} zxr_pin_configs[] = {
	{ 0x0b, 0x01047110 },	/* Port G: line out, RCA (front L/R) */
	{ 0x0c, 0x414510f0 },	/* S/PDIF out 1: no physical connection */
	{ 0x0d, 0x014510f0 },	/* digital out: optical */
	{ 0x0e, 0x41c520f0 },	/* S/PDIF in: no physical connection */
	{ 0x0f, 0x0122711f },	/* Port A: rear headphone */
	{ 0x10, 0x01017111 },	/* Port D: center/LFE or front-panel HP */
	{ 0x11, 0x01017114 },	/* Port B: line/mic in 2 or rear L/R */
	{ 0x12, 0x01a271f0 },	/* Port C: line in 1 */
	{ 0x13, 0x908700f0 },	/* What U Hear in */
};

static int zxr_set_pin_configs(struct creative_chip *chip)
{
	unsigned int i, byte;
	u32 cfg, got;
	int err;

	for (i = 0; i < ARRAY_SIZE(zxr_pin_configs); i++) {
		cfg = zxr_pin_configs[i].cfg;
		for (byte = 0; byte < 4; byte++, cfg >>= 8) {
			err = zxr_write(chip, zxr_pin_configs[i].nid,
					AC_VERB_SET_CONFIG_DEFAULT_BYTES_0 + byte,
					cfg & 0xff);
			if (err)
				return err;
		}
	}

	/* Read back, as mainline's set_pincfg() does; a mismatch is a
	 * diagnostic, not a reason to abort bring-up.
	 */
	for (i = 0; i < ARRAY_SIZE(zxr_pin_configs); i++) {
		err = zxr_read(chip, ZXR_MAIN_CAD, zxr_pin_configs[i].nid,
			       AC_VERB_GET_CONFIG_DEFAULT, 0, &got);
		if (err) {
			dev_warn(chip->dev,
				 "ZxR: pin 0x%02x config default read failed (%d)\n",
				 zxr_pin_configs[i].nid, err);
		} else if (got != zxr_pin_configs[i].cfg) {
			dev_warn(chip->dev,
				 "ZxR: pin 0x%02x config default %#010x, expected %#010x\n",
				 zxr_pin_configs[i].nid, got,
				 zxr_pin_configs[i].cfg);
		}
	}
	return 0;
}

static int zxr_set_clocks(struct creative_chip *chip)
{
	static const struct { u8 reg, value; } pll[] = {
		{ 0x43, 0x08 }, { 0x40, 0x0c }, { 0x41, 0x0b },
		{ 0x42, 0x07 }, { 0x45, 0x0d },
		/* chipio_enable_clocks() just before loading the DSP. */
		{ 0x00, 0xff }, { 0x05, 0x0b }, { 0x06, 0xff },
	};
	unsigned int i;
	int err;

	err = creative_dsp_chipio_write(chip, 0x189000, 0x1f100);
	if (err)
		return err;
	msleep(50);
	err = creative_dsp_chipio_write(chip, 0x18900c, 0x1f100);
	if (err)
		return err;
	msleep(50);
	/* Keep the ASI routing set by the driver (zxr_pre_dsp_setup). */
	err = zxr_8051_write(chip, 0xfa92, VENDOR_CHIPIO_8051_DATA_WRITE, 0x22);
	err = err ?: zxr_pll(chip, 0x51, 0x98);
	err = err ?: zxr_chip_verb(chip, 0x725, 0x82);
	err = err ?: zxr_param(chip, CONTROL_PARAM_ASI, 3);
	err = err ?: creative_dsp_chipio_write(chip, 0x18902c, 0);
	if (err)
		return err;
	msleep(50);
	err = creative_dsp_chipio_write(chip, 0x18902c, 3);
	if (err)
		return err;
	msleep(50);
	for (i = 0; i < ARRAY_SIZE(pll); i++) {
		err = zxr_pll(chip, pll[i].reg, pll[i].value);
		if (err)
			return err;
	}
	return 0;
}

static int zxr_read_power(struct creative_chip *chip, u8 nid, u32 *state)
{
	return zxr_read(chip, ZXR_MAIN_CAD, nid, AC_VERB_GET_POWER_STATE, 0,
			state);
}

static bool zxr_power_is_d0(u32 state)
{
	return !(state & (AC_PWRST_SETTING | AC_PWRST_ACTUAL | AC_PWRST_ERROR));
}

static int zxr_log_codec_power(struct creative_chip *chip, const char *stage,
			       bool require_d0)
{
	static const u8 nids[] = { 0x01, ZXR_MIC_PIN, ZXR_ADC };
	unsigned int i;
	u32 state;
	int err, ret = 0;

	for (i = 0; i < ARRAY_SIZE(nids); i++) {
		err = zxr_read_power(chip, nids[i], &state);
		if (err) {
			dev_warn_ratelimited(chip->dev,
					     "ZxR mic diag %s power nid=%#04x: read failed (%d)\n",
					     stage, nids[i], err);
			ret = ret ?: err;
			continue;
		}
		if (require_d0 && !zxr_power_is_d0(state)) {
			dev_warn_ratelimited(chip->dev,
					     "ZxR mic diag %s power nid=%#04x: D0 not confirmed (raw=0x%08x)\n",
					     stage, nids[i], state);
			ret = ret ?: -EIO;
		} else if (!require_d0 || !chip->zxr_capture_diag_done) {
			dev_info(chip->dev,
				 "ZxR mic diag %s power nid=%#04x raw=0x%08x requested=D%u actual=D%u\n",
				 stage, nids[i], state,
				 FIELD_GET(AC_PWRST_SETTING, state),
				 FIELD_GET(AC_PWRST_ACTUAL, state));
		}
	}
	return ret;
}

static int zxr_set_capture(struct creative_chip *chip, const u8 volume[2],
			   bool enabled);
static int zxr_set_mic_boost(struct creative_chip *chip, u8 boost);
static void zxr_monitor_sync(struct creative_chip *chip);

int creative_zxr_prepare_capture(struct creative_chip *chip, u8 binding)
{
	static const struct {
		const char *name;
		u8 nid;
		u16 verb;
		u16 param;
	} reads[] = {
		{ "pin_ctl", ZXR_MIC_PIN, AC_VERB_GET_PIN_WIDGET_CONTROL, 0 },
		{ "amp_left", ZXR_MIC_PIN, AC_VERB_GET_AMP_GAIN_MUTE,
		  AC_AMP_GET_INPUT | AC_AMP_GET_LEFT },
		{ "amp_right", ZXR_MIC_PIN, AC_VERB_GET_AMP_GAIN_MUTE,
		  AC_AMP_GET_INPUT | AC_AMP_GET_RIGHT },
		{ "amp_left", ZXR_ADC, AC_VERB_GET_AMP_GAIN_MUTE,
		  AC_AMP_GET_INPUT | AC_AMP_GET_LEFT },
		{ "amp_right", ZXR_ADC, AC_VERB_GET_AMP_GAIN_MUTE,
		  AC_AMP_GET_INPUT | AC_AMP_GET_RIGHT },
		{ "format", ZXR_ADC, AC_VERB_GET_STREAM_FORMAT, 0 },
		{ "binding", ZXR_ADC, AC_VERB_GET_CONV, 0 },
	};
	static const u32 input_regs[] = { 0x18b098, 0x18b09c };
	unsigned int i;
	u32 value;
	u16 format;
	u8 ctl;
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	err = zxr_log_codec_power(chip, "capture-prepare", true);
	if (!err && chip->zxr_boost_dirty) {
		err = zxr_set_mic_boost(chip, chip->zxr_mic_boost);
		chip->zxr_boost_dirty = !!err;
	}
	if (!err && chip->zxr_capture_primed && chip->zxr_capture_dirty) {
		err = zxr_set_capture(chip, chip->zxr_capture_volume,
				      chip->zxr_capture_enabled);
		chip->zxr_capture_dirty = !!err;
	}
	err = err ?: zxr_apply_infx(chip, &chip->zxr_infx_requested, binding);
	if (err)
		return err;
	/* InFX can rebuild the mic route: re-assert the monitor loopbacks. */
	zxr_monitor_sync(chip);

	/* Replay the ADC mute transition once, after the final route is bound. */
	if (!chip->zxr_capture_primed) {
		err = zxr_set_capture(chip, chip->zxr_capture_volume, false);
		if (!err && chip->zxr_capture_enabled)
			err = zxr_set_capture(chip, chip->zxr_capture_volume, true);
		chip->zxr_capture_dirty = !!err;
		if (err) {
			dev_warn_ratelimited(chip->dev,
					     "ZxR: initial capture mute sequence failed (%d)\n",
					     err);
			return err;
		}
		chip->zxr_capture_primed = true;
		dev_info(chip->dev, "ZxR: initial capture ADC %s\n",
			 chip->zxr_capture_enabled ? "muted then unmuted" :
			 "kept muted");
	}
	if (chip->zxr_capture_diag_done)
		return 0;
	chip->zxr_capture_diag_done = true;

	dev_info(chip->dev,
		 "ZxR mic diag capture-prepare controls boost=%u capture=%#04x/%#04x enabled=%u infx=%u\n",
		 chip->zxr_mic_boost, chip->zxr_capture_volume[0],
		 chip->zxr_capture_volume[1], chip->zxr_capture_enabled,
		 chip->zxr_infx_applied.value[ZXR_INFX_MASTER]);
	ctl = creative_hda_readb(chip,
				CREATIVE_CAP_STREAM_BASE + AZX_REG_SD_CTL + 2);
	format = creative_hda_readw(chip,
				    CREATIVE_CAP_STREAM_BASE + AZX_REG_SD_FORMAT);
	if (ctl == U8_MAX || format == U16_MAX)
		dev_warn(chip->dev, "ZxR mic diag capture-prepare SD0 unreadable\n");
	else
		dev_info(chip->dev,
			 "ZxR mic diag capture-prepare SD0 tag=%u format=%#06x\n",
			 ctl >> 4, format);

	for (i = 0; i < ARRAY_SIZE(reads); i++) {
		err = zxr_read(chip, ZXR_MAIN_CAD, reads[i].nid, reads[i].verb,
			       reads[i].param, &value);
		if (err) {
			dev_warn(chip->dev,
				 "ZxR mic diag capture-prepare %s nid=%#04x: read failed (%d)\n",
				 reads[i].name, reads[i].nid, err);
			return 0;
		}
		dev_info(chip->dev,
			 "ZxR mic diag capture-prepare %s nid=%#04x raw=0x%08x\n",
			 reads[i].name, reads[i].nid, value);
	}
	for (i = 0; i < ARRAY_SIZE(input_regs); i++) {
		err = creative_dsp_chipio_read(chip, input_regs[i], &value);
		if (err || value == U32_MAX) {
			dev_warn(chip->dev,
				 "ZxR mic diag capture-prepare ChipIO %#x: read failed (%d)\n",
				 input_regs[i], err ?: -EIO);
			return 0;
		}
		dev_info(chip->dev,
			 "ZxR mic diag capture-prepare ChipIO %#x raw=0x%08x\n",
			 input_regs[i], value);
	}
	return 0;
}

static int zxr_wake_codec_node(struct creative_chip *chip, u8 cad, u8 nid,
			       ktime_t deadline, bool *stayed_asleep)
{
	unsigned int interval = cad == ZXR_DBPRO_CAD ? 10000 : 1000;
	bool dbpro = cad == ZXR_DBPRO_CAD;
	s64 timeout = 50000;
	u32 state = 0;
	int err, io_err;

	err = zxr_read(chip, cad, nid, AC_VERB_GET_POWER_STATE, 0, &state);
	if (err && !dbpro)
		return dev_err_probe(chip->dev, err,
				     "ZxR: power read failed for cad=%u nid=%#04x\n",
				     cad, nid);
	if (!err && zxr_power_is_d0(state))
		return 0;
	if (deadline && ktime_compare(ktime_get(), deadline) >= 0)
		goto timeout;

	if (err || FIELD_GET(AC_PWRST_SETTING, state) != AC_PWRST_D0) {
		if (!err)
			dev_info(chip->dev,
				 "ZxR: request D0 cad=%u nid=%#04x raw=0x%08x\n",
				 cad, nid, state);
		else
			dev_dbg(chip->dev,
				"ZxR: DBpro power read failed at nid=%#04x (%d); trying D0 anyway\n",
				nid, err);
		io_err = zxr_read(chip, cad, nid, AC_VERB_SET_POWER_STATE,
				  AC_PWRST_D0, &state);
		/*
		 * A DBpro that went to sleep can miss both the state read and
		 * the acknowledgement of the wake write (the write may still
		 * have landed). Poll below instead of giving up here. Every
		 * other codec keeps the old fail-fast behaviour.
		 */
		if (io_err && !dbpro)
			return dev_err_probe(chip->dev, io_err,
					     "ZxR: D0 request failed for cad=%u nid=%#04x\n",
					     cad, nid);
	}

	if (deadline) {
		timeout = ktime_us_delta(deadline, ktime_get());
		if (timeout <= 0)
			goto timeout;
	}
	err = read_poll_timeout(zxr_read, io_err,
				io_err || zxr_power_is_d0(state),
				interval, timeout, false, chip, cad, nid,
				AC_VERB_GET_POWER_STATE, 0, &state);
	if (err || io_err) {
		/* Distinguish an answering widget from a transport timeout. */
		if (stayed_asleep && err && !io_err)
			*stayed_asleep = true;
		return dev_err_probe(chip->dev, err ?: io_err,
				     "ZxR: D0 not confirmed for cad=%u nid=%#04x (raw=0x%08x)\n",
				     cad, nid, state);
	}
	return 0;

timeout:
	if (stayed_asleep)
		*stayed_asleep = true;
	return dev_err_probe(chip->dev, -ETIMEDOUT,
			     "ZxR: DBpro D0 deadline reached at nid=%#04x\n", nid);
}

static int zxr_wake_node(struct creative_chip *chip, u8 nid, bool *stayed_asleep)
{
	return zxr_wake_codec_node(chip, ZXR_MAIN_CAD, nid, 0, stayed_asleep);
}

int creative_zxr_wake_dbpro_node(struct creative_chip *chip, u8 nid,
				ktime_t deadline, bool *stayed_asleep)
{
	return zxr_wake_codec_node(chip, ZXR_DBPRO_CAD, nid, deadline, stayed_asleep);
}

static int zxr_wake_mic(struct creative_chip *chip, bool *stayed_asleep)
{
	int err = zxr_wake_node(chip, ZXR_MIC_PIN, stayed_asleep);

	return err ?: zxr_wake_node(chip, ZXR_ADC, stayed_asleep);
}

static int zxr_require_group_d0(struct creative_chip *chip)
{
	u32 state;
	int err = zxr_read_power(chip, 1, &state);

	if (err || !zxr_power_is_d0(state))
		return dev_err_probe(chip->dev, err ?: -EIO,
				     "ZxR: audio function group not in D0\n");
	return 0;
}

static int zxr_wake_codec(struct creative_chip *chip)
{
	bool wait = zxr_d0_wait && !chip->card;
	int err;

	zxr_log_codec_power(chip, "before-d0", false);
	err = zxr_write(chip, 1, AC_VERB_SET_POWER_STATE, AC_PWRST_D0);
	if (err)
		return err;

	/* The Windows warm-start trace waits after waking codec 1. */
	if (wait)
		msleep(2000);
	return 0;
}

/*
 * PMR1 / PDSNS. Windows' boot path (ctHda!0x9e88) reads chip register
 * 0x18b030 and, because the ZxR INF sets PMR1_PDSNS=1 (and leaves
 * PMR1_SNSP unset), sets bit 4 and writes it back without touching bit 3
 * (13-dsp-command-map.md 3.6). Preserve every other bit and do not copy the
 * AE-9's 0x27, which is that board's warm-state value. This is a ZxR-only
 * helper: the AE-7/AE-9 path keeps its own cold-chipio sequence.
 */
static int zxr_pmr1(struct creative_chip *chip)
{
	u32 reg, new;
	int err;

	err = creative_dsp_chipio_read(chip, 0x18b030, &reg);
	if (err)
		return err;
	/* A failed data read is reported as all ones by the transport. */
	if (reg == U32_MAX)
		return -EIO;
	new = reg | BIT(4);
	err = creative_dsp_chipio_write(chip, 0x18b030, new);
	if (!err)
		dev_info(chip->dev, "ZxR: PMR1 0x18b030 %#x -> %#x (PDSNS)\n",
			 reg, new);
	return err;
}

/*
 * Windows' stream-engine hold bit. ctHda.sys reads chip register 0x18b008,
 * sets bit 3, writes it back and then writes it with bit 3 cleared (the
 * set-then-clear pulse at a playback/output transition; VA 0x1a085 / RVA
 * 0xa085), and clears bit 3 at stop (VA 0x1f637 / RVA 0xf637). The default
 * ctefx.bin path never writes this register; the Windows image can leave the
 * engine held after boot, which fits "handshake OK, card registers, no
 * audio". Only called through creative_zxr_winfw_abi().
 */
#define ZXR_WIN_HOLD_REG	0x18b008
#define ZXR_WIN_HOLD_BIT	3

static int zxr_win_hold_update(struct creative_chip *chip, bool set,
			       const char *stage)
{
	u32 reg, new;
	int err;

	err = creative_dsp_chipio_read(chip, ZXR_WIN_HOLD_REG, &reg);
	if (err || reg == U32_MAX)
		return err ?: -EIO;
	new = set ? (reg | BIT(ZXR_WIN_HOLD_BIT)) :
		    (reg & ~BIT(ZXR_WIN_HOLD_BIT));
	err = creative_dsp_chipio_write(chip, ZXR_WIN_HOLD_REG, new);
	if (err) {
		dev_warn(chip->dev,
			 "ZxR winfw-abi: %s 0x%06x %#x -> %#x failed (%d)\n",
			 stage, ZXR_WIN_HOLD_REG, reg, new, err);
		return err;
	}
	dev_info(chip->dev,
		 "ZxR winfw-abi: %s 0x%06x %#x -> %#x (bit %u %s)\n",
		 stage, ZXR_WIN_HOLD_REG, reg, new, ZXR_WIN_HOLD_BIT,
		 set ? "set" : "clear");
	return 0;
}

/* The exact Windows read / OR 0x08 / write / AND ~0x08 / write pulse. */
static int zxr_win_hold_pulse(struct creative_chip *chip, const char *stage)
{
	u32 reg, set_val, clear_val;
	int err;

	err = creative_dsp_chipio_read(chip, ZXR_WIN_HOLD_REG, &reg);
	if (err || reg == U32_MAX)
		return err ?: -EIO;
	set_val = reg | BIT(ZXR_WIN_HOLD_BIT);
	clear_val = set_val & ~BIT(ZXR_WIN_HOLD_BIT);
	err = creative_dsp_chipio_write(chip, ZXR_WIN_HOLD_REG, set_val);
	err = err ?: creative_dsp_chipio_write(chip, ZXR_WIN_HOLD_REG,
					      clear_val);
	if (err) {
		dev_warn(chip->dev,
			 "ZxR winfw-abi: %s 0x%06x pulse %#x -> %#x -> %#x failed (%d)\n",
			 stage, ZXR_WIN_HOLD_REG, reg, set_val, clear_val, err);
		return err;
	}
	dev_info(chip->dev,
		 "ZxR winfw-abi: %s 0x%06x pulse %#x -> %#x -> %#x (bit %u set then clear)\n",
		 stage, ZXR_WIN_HOLD_REG, reg, set_val, clear_val,
		 ZXR_WIN_HOLD_BIT);
	return 0;
}

static int zxr_prepare_codec(struct creative_chip *chip)
{
	/*
	 * Port D's 10 kOhm load stays off: ctHda.inf sets only the global
	 * PortA10KOhmLoad=1 and never PortD10KOhmLoad, so the Windows ZxR
	 * runs with port A enabled and port D disabled (ctHda!0x9e88).
	 * PMR1 0x18b030 is programmed after the codec reset by zxr_pmr1(),
	 * from the decoded Windows read-modify-write (bit 4 PDSNS=1, bit 3
	 * SNSP untouched).
	 */
	static const u8 flags[] = {
		0x80 | CONTROL_FLAG_DSP_96KHZ, 0x80 | CONTROL_FLAG_DAC_96KHZ,
		0x80 | CONTROL_FLAG_ADC_B_96KHZ, 0x80 | CONTROL_FLAG_ADC_C_96KHZ,
		0x80 | CONTROL_FLAG_SRC_RATE_96KHZ, CONTROL_FLAG_IDLE_ENABLE,
		CONTROL_FLAG_SPDIF2OUT, CONTROL_FLAG_PORT_D_10KOHM_LOAD,
		0x80 | CONTROL_FLAG_PORT_A_10KOHM_LOAD,
	};
	bool mic_asleep = false;
	unsigned int i;
	int err;

	err = zxr_wake_codec(chip);
	err = err ?: zxr_mute_pins(chip);
	err = err ?: zxr_chip_verb(chip, VENDOR_CHIPIO_FLAG_SET,
				   CONTROL_FLAG_IDLE_ENABLE);
	err = err ?: creative_dsp_chipio_write(chip, 0x18b0a4, 0xc2);
	if (err)
		return err;

	/* ca0132_init_chip() resets the main AFG twice. Require the analog
	 * pins disabled again after reset.
	 */
	zxr_log_codec_power(chip, "before-reset", false);
	err = zxr_write(chip, 1, AC_VERB_SET_CODEC_RESET, 0);
	err = err ?: zxr_write(chip, 1, AC_VERB_SET_CODEC_RESET, 0);
	err = err ?: zxr_write(chip, 1, AC_VERB_SET_POWER_STATE, AC_PWRST_D0);
	if (!err)
		zxr_log_codec_power(chip, "after-reset", false);
	err = err ?: zxr_mute_pins(chip);
	if (!err) {
		/* PDSNS is a Windows boot default, not a requirement for
		 * audio: a refused read-modify-write is logged, not fatal.
		 */
		int pmr1_err = zxr_pmr1(chip);

		if (pmr1_err)
			dev_warn_ratelimited(chip->dev,
					     "ZxR: PMR1 0x18b030 PDSNS not applied (%d); continuing\n",
					     pmr1_err);
	}
	err = err ?: zxr_set_pin_configs(chip);
	/*
	 * Mic nodes that were already in D3 can remain asleep after the
	 * group reset. Wake the pin before its converter.
	 */
	err = err ?: zxr_wake_mic(chip, &mic_asleep);
	if (mic_asleep) {
		err = zxr_require_group_d0(chip);
		if (!err) {
			chip->zxr_mic_needs_setup = true;
			dev_warn(chip->dev,
				 "ZxR: mic still asleep; will retry on capture prepare\n");
		}
	}
	if (err)
		return err;
	if (!mic_asleep)
		zxr_log_codec_power(chip, "after-mic-d0", false);

	zxr_bar2_init(chip);
	err = zxr_rate(chip, ZXR_WUH_CONN, ZXR_SR_48);
	err = err ?: zxr_rate(chip, 0x0b, ZXR_SR_48);
	err = err ?: zxr_param(chip, CONTROL_PARAM_SPDIF1_SOURCE, 0);
	err = err ?: zxr_param(chip, 0, 0);
	err = err ?: zxr_param(chip, CONTROL_PARAM_VIP_SOURCE, 0);
	err = err ?: zxr_param(chip, CONTROL_PARAM_PORTA_160OHM_GAIN, 6);
	err = err ?: zxr_param(chip, CONTROL_PARAM_PORTD_160OHM_GAIN, 6);
	if (err)
		return err;
	for (i = 0; i < ARRAY_SIZE(flags); i++) {
		err = zxr_chip_verb(chip, VENDOR_CHIPIO_FLAG_SET, flags[i]);
		if (err)
			return err;
	}

	err = zxr_chip_verb(chip, VENDOR_CHIPIO_CT_EXTENSIONS_ENABLE, 1);
	err = err ?: zxr_write(chip, ZXR_DAC, 0x797, 0);
	err = err ?: zxr_write(chip, ZXR_DAC, 0x798, 0);
	err = err ?: zxr_pll(chip, 0x49, 0x88);
	err = err ?: zxr_init_verbs(chip);
	return err ?: zxr_set_clocks(chip);
}

static int zxr_stream(struct creative_chip *chip, u8 id, bool on)
{
	int err = zxr_param(chip, CONTROL_PARAM_STREAM_ID, id);

	return err ?: zxr_param(chip, CONTROL_PARAM_STREAM_CONTROL, on);
}

static int zxr_scp(struct creative_chip *chip, u8 module, u8 request, u32 value)
{
	u32 hdr = module | (0x20 << 8) | (request << 17) | BIT(27);
	int err = creative_dsp_scp_send(chip, hdr, &value, 1);

	return err == AE9_SCP_UNSURE ? -EIO : err;
}

/*
 * Mic monitoring. Module 0x37 requests 8 and 0x10 are the DSP's two internal
 * input-to-output loopbacks. They are off at 1.0 (upstream's
 * sbz_setup_defaults() writes both to FLOAT_ONE, "Sets internal input
 * loopback to off, used to have a switch to enable input loopback, but turned
 * out to be way too buggy"), so writing 0 mixes the captured mic into the
 * DSP output with no host round trip. The selected output's pin alone decides
 * whether that reaches the ACM headphones or the front RCA speakers: the
 * other pin is muted by zxr_mute_pins() on every output change.
 *
 * Windows has a "Mic Monitoring Volume" slider next to the switch (BAML
 * sldrMicMonitoring / "Mic Monitoring Volume"). It is not a DSP parameter:
 * the panel drives the Windows endpoint monitor control
 * (CSCTSetMasterVolumeForTheOutputVolumeOfAudioInputEndpoint). Only the 0 /
 * 1.0 endpoints of the DSP loopback are proven, so the ALSA level scales the
 * proven full-mix value linearly: 100% keeps 0 (the current behaviour),
 * 0% sends 1.0 (off), and the switch still decides whether a value is sent.
 *
 * Keep both requests together: they are the two loopback paths of the same
 * switch, and a half-applied pair is muted again on any error.
 */
#define ZXR_MONITOR_OFF	0x3f800000	/* FLOAT_ONE: loopback off */

static u32 zxr_monitor_value(const struct creative_chip *chip)
{
	if (chip->zxr_monitor_level >= 100)
		return 0;
	return fx_f32(100 - chip->zxr_monitor_level, 100);
}

static int zxr_monitor_write(struct creative_chip *chip, bool active)
{
	u32 value = active ? zxr_monitor_value(chip) : ZXR_MONITOR_OFF;
	int err;

	err = zxr_scp(chip, 0x37, 0x08, value);
	return err ?: zxr_scp(chip, 0x37, 0x10, value);
}

/* Under zxr_mutex. Direct Stereo bypasses the DSP, so it never monitors. */
static int zxr_monitor_apply(struct creative_chip *chip, bool requested)
{
	bool active;
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	if (!READ_ONCE(chip->dsp_done))
		return -EBUSY;
	active = requested && chip->zxr_output != ZXR_DIRECT;
	err = zxr_monitor_write(chip, active);
	if (err) {
		/* Do not leave one of the pair on after a failed set. */
		zxr_monitor_write(chip, false);
		chip->zxr_monitor_active = false;
		return err;
	}
	chip->zxr_monitor_active = active;
	return 0;
}

/*
 * Push the requested switch state into the DSP, and keep the ALSA control
 * honest if a transport error makes that impossible. Called after capture
 * start/stop, output changes and resume: each may rebuild the mic or output
 * route around the loopback words.
 */
static void zxr_monitor_sync(struct creative_chip *chip)
{
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	if (!READ_ONCE(chip->dsp_done) ||
	    (!chip->zxr_monitor && !chip->zxr_monitor_active))
		return;
	err = zxr_monitor_apply(chip, chip->zxr_monitor);
	if (!err)
		return;
	dev_warn_ratelimited(chip->dev,
			     "ZxR: mic monitor update failed (%d); switch off\n",
			     err);
	chip->zxr_monitor = false;
	chip->zxr_monitor_active = false;
	if (chip->zxr_monitor_ctl)
		snd_ctl_notify(chip->card, SNDRV_CTL_EVENT_MASK_VALUE,
			       &chip->zxr_monitor_ctl->id);
}

/* For the ZxR PCM close path, which does not hold zxr_mutex. */
void creative_zxr_monitor_sync(struct creative_chip *chip)
{
	if (!ae9_is_zxr(chip))
		return;
	mutex_lock(&chip->zxr_mutex);
	zxr_monitor_sync(chip);
	mutex_unlock(&chip->zxr_mutex);
}

static int zxr_effect_scp(struct creative_chip *chip, u8 module, u8 request,
			  u32 value)
{
	int err = zxr_scp(chip, module, request, value);

	/* Space the effects writes as Windows does to avoid filling the queue. */
	usleep_range(2000, 3000);
	return err;
}

/*
 * The Windows DSP-load function (ctHda.sys VA 0x12a8f .. 0x12b49) sends two
 * defaults after the transfer: 0x96/0x3c = 0 (headroom) and
 * 0x31/0x00 = 0x40000000 (What U Hear source 2.0). Linux's ZxR path sends
 * neither at boot; 0x32/0x00 = 0x40000000 is already sent by
 * zxr_route_init() and stays there. Only called through
 * creative_zxr_winfw_abi().
 */
static int zxr_win_post_load_defaults(struct creative_chip *chip)
{
	int err;

	dev_info(chip->dev,
		 "ZxR winfw-abi: post-load defaults after handshake: 0x96/0x3c=0 (headroom), 0x31/0=0x40000000 (WUH source 2.0); 0x32/0 stays with route init\n");
	err = zxr_effect_scp(chip, 0x96, 0x3c, 0);
	if (err) {
		dev_warn(chip->dev,
			 "ZxR winfw-abi: 0x96/0x3c=0 (headroom) failed (%d)\n",
			 err);
		return err;
	}
	err = zxr_effect_scp(chip, 0x31, 0x00, 0x40000000);
	if (err)
		dev_warn(chip->dev,
			 "ZxR winfw-abi: 0x31/0=0x40000000 (WUH source) failed (%d)\n",
			 err);
	return err;
}

/*
 * The Windows ZxR user-mode never reads 0x96/0x3a back; the GET in
 * creative_dsp_out_mute_get() is documented from the AE-9 driver. Under the
 * Windows ABI the unmute is a write-only forced 0 (report stage 2) and is
 * logged once so an A/B run shows the exact command.
 */
static int zxr_win_unmute(struct creative_chip *chip, const char *stage)
{
	int err = zxr_effect_scp(chip, 0x96, 0x3a, 0);

	if (err) {
		dev_warn(chip->dev,
			 "ZxR winfw-abi: %s forced 0x96/0x3a=0 failed (%d)\n",
			 stage, err);
		return err;
	}
	if (!chip->zxr_winfw_unmute_logged) {
		chip->zxr_winfw_unmute_logged = true;
		dev_info(chip->dev,
			 "ZxR winfw-abi: %s forced 0x96/0x3a=0 (no GET readback, logged once)\n",
			 stage);
	} else {
		dev_dbg(chip->dev, "ZxR winfw-abi: %s 0x96/0x3a=0\n", stage);
	}
	return 0;
}

static int zxr_speaker_mute(struct creative_chip *chip, bool muted)
{
	u32 target = muted ? 0x3f800000 : 0;
	u32 mute = U32_MAX;
	int attempt, err;

	lockdep_assert_held(&chip->zxr_mutex);
	/*
	 * Windows ZxR only writes 0x96/0x3a and never reads it, so skip the
	 * AE-9-derived GET verification under the winfw ABI. The unmute is the
	 * one-time forced write-only check; the mute is a plain write.
	 */
	if (creative_zxr_winfw_abi(chip) && !muted)
		return zxr_win_unmute(chip, "output unmute");
	if (creative_zxr_winfw_abi(chip)) {
		err = zxr_effect_scp(chip, 0x96, 0x3a, target);
		if (err)
			dev_warn_ratelimited(chip->dev,
					     "ZxR winfw-abi: output mute 0x96/0x3a=%#x failed (%d)\n",
					     target, err);
		else
			dev_dbg(chip->dev,
				"ZxR winfw-abi: output mute 0x96/0x3a=%#x (no GET readback)\n",
				target);
		return err;
	}
	/* Verify the DSP applied the requested state before changing the layout. */
	for (attempt = 0; attempt < 3; attempt++) {
		if (attempt)
			usleep_range(10000, 11000);
		err = zxr_effect_scp(chip, 0x96, 0x3a, target);
		err = err ?: creative_dsp_out_mute_get(chip, &mute);
		if (err)
			goto failed;
		if (mute == target)
			return 0;
	}
	err = -EIO;
failed:
	dev_warn_ratelimited(chip->dev,
			     "ZxR: RCA DSP mute %#x not confirmed (%d, read %#x)\n",
			     target, err, mute);
	return err;
}

int creative_zxr_prepare_wuh(struct creative_chip *chip)
{
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	/* Windows wakes the internal input pin before its converter. */
	err = zxr_wake_node(chip, ZXR_WUH_PIN, NULL);
	err = err ?: zxr_wake_node(chip, ZXR_WUH_ADC, NULL);
	if (err)
		return err;

	chip->zxr_wuh_pin_touched = true;
	err = zxr_write(chip, ZXR_WUH_PIN, AC_VERB_SET_PIN_WIDGET_CONTROL,
			AC_PINCTL_IN_EN);
	/* The ZxR Windows trace and ca0132 select source 2.0 at 48 kHz. */
	err = err ?: zxr_rate(chip, ZXR_WUH_CONN, ZXR_SR_48);
	return err ?: zxr_scp(chip, 0x31, 0x00, 0x40000000);
}

static void zxr_release_wuh(struct creative_chip *chip)
{
	int detach, pin_off;

	lockdep_assert_held(&chip->zxr_mutex);
	if (!chip->zxr_wuh_pin_touched)
		return;

	detach = zxr_write(chip, ZXR_WUH_ADC, AC_VERB_SET_CHANNEL_STREAMID, 0);
	pin_off = zxr_write(chip, ZXR_WUH_PIN, AC_VERB_SET_PIN_WIDGET_CONTROL, 0);
	if (detach || pin_off)
		dev_warn(chip->dev, "ZxR: What U Hear shutdown incomplete (%d)\n",
			 detach ?: pin_off);
}

struct zxr_route_entry {
	u8 slot;
	u32 value;
};

static int zxr_remap(struct creative_chip *chip, u8 stream,
		     const struct zxr_route_entry *map, unsigned int count)
{
	DECLARE_BITMAP(slots, ZXR_ROUTE_WORDS);
	int head, slot, err;
	unsigned int i;

	/* The 8051 can allocate the routes after it starts the stream.
	 * The Linux table addresses words relative to the first slot.
	 * Check that those words belong to this stream before writing.
	 */
	err = read_poll_timeout(ae9_8051_xram_byte, head, head != 0xff,
				25000, 500000, false, chip, 0x1578 + stream);
	if (err || head < 0)
		return err ?: head;

	bitmap_zero(slots, ZXR_ROUTE_WORDS);
	slot = head;
	for (i = 0; i < 12 && slot != 0xff; i++) {
		if (slot < 0)
			return slot;
		if (test_and_set_bit(slot, slots))
			return -EIO;
		slot = ae9_8051_xram_byte(chip, 0x1478 + slot);
	}
	for (i = 0; i < count; i++) {
		unsigned int target = head + map[i].slot;

		if (target >= ZXR_ROUTE_WORDS || !test_bit(target, slots))
			return -EIO;
	}
	for (i = 0; i < count; i++) {
		err = creative_dsp_chipio_write(chip,
				0x190000 + 4 * (head + map[i].slot), map[i].value);
		if (err)
			return err;
	}
	return creative_dsp_chipio_write(chip, 0x19042c, 1);
}

static int zxr_disable_dsp_dma(struct creative_chip *chip)
{
	u32 active;
	unsigned int i;
	int err;

	err = creative_dsp_chipio_read(chip, DSPDMAC_CHNLSTART_INST_OFFSET, &active);
	if (err || active == U32_MAX)
		return err ?: -EIO;
	for (i = 0; i < DSPDMAC_DMA_CFG_CHANNEL_COUNT; i++) {
		if (!(active & BIT(i)))
			continue;
		err = zxr_scp(chip, 0x80, 10, i);
		if (err)
			return err;
	}
	return 0;
}

static bool zxr_diag_chipio_read(struct creative_chip *chip, const char *stage,
				 u32 addr, u32 *value)
{
	int err = creative_dsp_chipio_read(chip, addr, value);

	/* The transport can also report a failed data read as all ones. */
	if (!err && *value == U32_MAX) {
		creative_dsp_chipio_addr_invalidate();
		err = -EIO;
	}
	if (err)
		dev_warn(chip->dev, "ZxR diag %s ChipIO addr=0x%06x error=%d\n",
			 stage, addr, err);
	return !err;
}

static void zxr_log_stream_routes(struct creative_chip *chip, const char *stage,
				  u8 stream)
{
	DECLARE_BITMAP(seen, ZXR_ROUTE_WORDS);
	unsigned int i;
	u32 word;
	int slot, refs;

	slot = ae9_8051_xram_byte(chip, 0x1578 + stream);
	if (slot < 0) {
		dev_warn(chip->dev, "ZxR diag %s stream=0x%02x head error=%d\n",
			 stage, stream, slot);
		return;
	}
	refs = ae9_8051_xram_byte(chip, AE9_XRAM_STREAM_REFS(stream));
	dev_info(chip->dev, "ZxR diag %s stream=0x%02x head=0x%02x xram_refs=%d\n",
		 stage, stream, slot, refs);
	bitmap_zero(seen, ZXR_ROUTE_WORDS);
	for (i = 0; i < 12 && slot != 0xff; i++) {
		if (test_and_set_bit(slot, seen)) {
			dev_warn(chip->dev,
				 "ZxR diag %s stream=0x%02x repeated slot=0x%02x\n",
				 stage, stream, slot);
			return;
		}
		if (!zxr_diag_chipio_read(chip, stage, 0x190000 + 4 * slot, &word))
			return;
		dev_info(chip->dev,
			 "ZxR diag %s stream=0x%02x slot=0x%02x word=0x%08x "
			 "src=0x%02x dst=0x%02x state=%u\n",
			 stage, stream, slot, word, word & 0xff, (word >> 8) & 0xff,
			 (word >> 16) & 3);
		slot = ae9_8051_xram_byte(chip, 0x1478 + slot);
		if (slot < 0) {
			dev_warn(chip->dev,
				 "ZxR diag %s stream=0x%02x next slot error=%d\n",
				 stage, stream, slot);
			return;
		}
	}
	if (slot != 0xff)
		dev_warn(chip->dev, "ZxR diag %s stream=0x%02x list exceeded 12 slots\n",
			 stage, stream);
}

static void zxr_log_mic_state(struct creative_chip *chip, const char *stage)
{
	u32 word, aar, wfr, channels = 0;
	unsigned int i;

	if (chip->card)
		return;
	if (zxr_diag_chipio_read(chip, stage, DSPDMAC_CHNLSTART_INST_OFFSET, &word)) {
		channels = word & DSPDMAC_CHNLSTART_EN_MASK;
		dev_info(chip->dev, "ZxR diag %s dma start=0x%08x enabled=0x%03x\n",
			 stage, word, channels);
	}
	if (zxr_diag_chipio_read(chip, stage, DSPDMAC_ACTIVE_INST_OFFSET, &word)) {
		aar = FIELD_GET(DSPDMAC_ACTIVE_AAR_MASK, word);
		wfr = FIELD_GET(DSPDMAC_ACTIVE_WFR_MASK, word);
		channels |= aar | wfr;
		dev_info(chip->dev, "ZxR diag %s dma active=0x%08x aar=0x%03x wfr=0x%03x\n",
			 stage, word, aar, wfr);
	}
	for (i = 0; i < DSPDMAC_AUD_CHSEL_CHANNEL_COUNT; i++) {
		if ((channels & BIT(i)) &&
		    zxr_diag_chipio_read(chip, stage, DSPDMAC_AUDCHSEL_INST_OFFSET(i), &word))
			dev_info(chip->dev, "ZxR diag %s dma channel=%u audchsel=0x%08x\n",
				 stage, i, word);
	}

	zxr_log_stream_routes(chip, stage, 0x03);
	zxr_log_stream_routes(chip, stage, 0x04);
}

static int zxr_set_dsp_playback_ref(struct creative_chip *chip, bool on);

static int zxr_start_dsp_streams(struct creative_chip *chip)
{
	static const u8 streams[] = { 0x0c, 0x03, 0x04 };
	unsigned int i;
	int err;
	u32 on;

	for (i = 0; i < ARRAY_SIZE(streams); i++) {
		err = zxr_param(chip, CONTROL_PARAM_STREAM_ID, streams[i]);
		err = err ?: zxr_read(chip, ZXR_MAIN_CAD, WIDGET_CHIP_CTRL,
				      VENDOR_CHIPIO_PARAM_GET,
				      CONTROL_PARAM_STREAM_CONTROL, &on);
		if (err)
			return err;
		if (on) {
			err = zxr_param(chip, CONTROL_PARAM_STREAM_CONTROL, 0);
			if (err)
				return err;
		}
	}
	err = zxr_disable_dsp_dma(chip);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAM_ID, streams[0]);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAMS_CHANNELS, 6);
	if (err)
		return err;
	/* Keep the firmware DMA allocation order used by ca0132. */
	for (i = 0; i < ARRAY_SIZE(streams); i++) {
		err = i ? zxr_stream(chip, streams[i], true) :
			  zxr_set_dsp_playback_ref(chip, true);
		if (err)
			return err;
		msleep(75);
	}
	return 0;
}

static int zxr_set_mic_boost(struct creative_chip *chip, u8 boost)
{
	int err;

	/* Match the two input amp writes from the ZxR Windows driver. */
	err = zxr_write(chip, ZXR_MIC_PIN, AC_VERB_SET_AMP_GAIN_MUTE,
			AC_AMP_SET_INPUT | AC_AMP_SET_LEFT | boost);
	return err ?: zxr_write(chip, ZXR_MIC_PIN, AC_VERB_SET_AMP_GAIN_MUTE,
				AC_AMP_SET_INPUT | AC_AMP_SET_RIGHT | boost);
}

/* Master volume through the DSP, as Windows' Mixer/Playback slider does. */
static int zxr_dsp_spk_volume(struct creative_chip *chip, const u8 volume[2])
{
	u32 left = ae9_int_f32((int)volume[0] - ZXR_CAPTURE_ZERO_DB);
	u32 right = ae9_int_f32((int)volume[1] - ZXR_CAPTURE_ZERO_DB);
	int err;

	err = zxr_scp(chip, 0x32, 0x02, 0);
	err = err ?: zxr_scp(chip, 0x32, 0x03, left);
	return err ?: zxr_scp(chip, 0x32, 0x04, right);
}

static int zxr_set_capture(struct creative_chip *chip, const u8 volume[2],
			   bool enabled)
{
	const u16 adc = AC_AMP_SET_INPUT | (enabled ? 0 : AC_AMP_MUTE);
	u32 left = ae9_int_f32((int)volume[0] - ZXR_CAPTURE_ZERO_DB);
	u32 right = ae9_int_f32((int)volume[1] - ZXR_CAPTURE_ZERO_DB);
	int err;

	/* Windows clears fractional gain before programming each channel. */
	err = zxr_write(chip, ZXR_ADC, 0x797, 0);
	err = err ?: zxr_write(chip, ZXR_ADC, AC_VERB_SET_AMP_GAIN_MUTE,
			       adc | AC_AMP_SET_LEFT | volume[0]);
	err = err ?: zxr_write(chip, ZXR_ADC, 0x798, 0);
	err = err ?: zxr_write(chip, ZXR_ADC, AC_VERB_SET_AMP_GAIN_MUTE,
			       adc | AC_AMP_SET_RIGHT | volume[1]);
	err = err ?: zxr_scp(chip, 0x37, 0x01, 0); /* DSP unmute */
	err = err ?: zxr_scp(chip, 0x37, 0x02, left);
	return err ?: zxr_scp(chip, 0x37, 0x03, right);
}

/*
 * DBpro RCA line-in mute: pin 0x11's input enable.
 *
 * There is no usable capture gain on this path. ADC 0x08's input-amp
 * register (caps 0x00031700: offset 0, 23 steps of 0.75 dB) reads back
 * exactly what is written but is not in the RCA audio path: the captured
 * level is bit-identical at every step. Pin 0x11 has no amp (caps 0x0)
 * and the converter's only connection is [0x11], so there is no other
 * gain element to program. The real control is the pin input enable:
 * 0x24 = unmuted, 0x00 = muted. Exposing an inert volume slider would be
 * misleading, so only "Rear RCA In Mute Switch" is exposed.
 */
static int zxr_line_in_set_pin(struct creative_chip *chip, bool enabled)
{
	u32 resp;

	return creative_ae9_corb_send_verb_sync(chip,
			creative_ae9_verb(ZXR_DBPRO_CAD, ZXR_LINE_IN_PIN,
				AC_VERB_SET_PIN_WIDGET_CONTROL,
				enabled ? ZXR_LINE_IN_PIN_ON : 0), &resp);
}

static int zxr_line_in_write(struct creative_chip *chip, bool enabled)
{
	int err = zxr_line_in_set_pin(chip, enabled);

	if (err)
		dev_warn_ratelimited(chip->dev,
				     "ZxR: line-in mute %s failed (%d)\n",
				     enabled ? "unmute" : "mute", err);
	else
		dev_info_ratelimited(chip->dev,
			"ZxR line-in: pin 0x11 %s (%#x); no accessible gain\n",
			enabled ? "unmuted" : "muted",
			enabled ? ZXR_LINE_IN_PIN_ON : 0);
	return err;
}

static int zxr_line_in_apply_locked(struct creative_chip *chip)
{
	lockdep_assert_held(&chip->zxr_mutex);
	if (!(chip->codec_ok_mask & BIT(ZXR_DBPRO_CAD)))
		return 0;
	return zxr_line_in_write(chip, chip->zxr_line_in_enabled);
}

int creative_zxr_line_in_prepare_locked(struct creative_chip *chip)
{
	return zxr_line_in_apply_locked(chip);
}


static void zxr_line_in_restore_locked(struct creative_chip *chip)
{
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	if (!chip->zxr_line_in_prepared)
		return;
	chip->zxr_line_in_prepared = false;
	if (creative_ae9_dead(chip) || !chip->corb_buf ||
	    READ_ONCE(chip->zxr_dbpro_unresponsive) ||
	    !(READ_ONCE(chip->codec_ok_mask) & BIT(ZXR_DBPRO_CAD)))
		return;
	err = zxr_line_in_write(chip, false);
	if (err)
		dev_warn_ratelimited(chip->dev,
				     "ZxR: line-in mute restore failed (%d)\n", err);
}

static int zxr_set_mic1_direct(struct creative_chip *chip)
{
	int err;

	err = zxr_rate(chip, 0x03, ZXR_SR_96); /* MICIN1 */
	err = err ?: zxr_rate(chip, 0x0c, ZXR_SR_96); /* MICOUT1 */
	return err ?: zxr_scp(chip, 0x80, 0x00, 0x40400000);
}

static int zxr_setup_mic(struct creative_chip *chip)
{
	const u16 inputs = AC_AMP_SET_INPUT | AC_AMP_SET_LEFT | AC_AMP_SET_RIGHT;
	int err;

	/* Initialize the direct rear-mic path. */
	err = zxr_stream(chip, 0x03, false);
	err = err ?: zxr_stream(chip, 0x04, false);
	err = err ?: zxr_param(chip, CONTROL_PARAM_VIP_SOURCE, 0);
	err = err ?: zxr_scp(chip, 0x80, 0x05, 0);
	err = err ?: zxr_set_mic1_direct(chip);
	err = err ?: zxr_stream(chip, 0x03, true);
	err = err ?: zxr_stream(chip, 0x04, true);
	err = err ?: creative_dsp_chipio_write(chip, 0x18b098, 0x0c);
	err = err ?: creative_dsp_chipio_write(chip, 0x18b09c, 0xcc);
	err = err ?: zxr_write(chip, ZXR_MIC_PIN, AC_VERB_SET_PIN_WIDGET_CONTROL,
			       AC_PINCTL_IN_EN | AC_PINCTL_VREF_80);
	if (err)
		return err;
	err = zxr_write(chip, ZXR_MIC_PIN, AC_VERB_SET_AMP_GAIN_MUTE, inputs);
	err = err ?: zxr_set_mic_boost(chip, chip->zxr_mic_boost);
	chip->zxr_boost_dirty = !!err;
	if (err)
		return err;
	err = zxr_set_capture(chip, chip->zxr_capture_volume,
			      chip->zxr_capture_enabled);
	chip->zxr_capture_dirty = !!err;
	return err;
}

int creative_zxr_recover_capture(struct creative_chip *chip)
{
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	if (!chip->zxr_mic_needs_setup)
		return 0;

	err = zxr_require_group_d0(chip);
	err = err ?: zxr_wake_mic(chip, NULL);
	err = err ?: zxr_setup_mic(chip);
	if (err)
		return err;

	chip->zxr_mic_needs_setup = false;
	zxr_route_valid(chip, true);
	dev_info(chip->dev, "ZxR: mic woke and direct capture route restored\n");
	return 0;
}

/* Keep the Windows status read at each voice processor transition. */
static void zxr_read_infx_status(struct creative_chip *chip, u32 value)
{
	const u32 status_get = 0x80 | (0x20 << 8) | BIT(16) |
			       (0x3d << 17) | BIT(27);
	unsigned int announcements = atomic_read(&chip->scp_unsol);
	unsigned long start = jiffies;
	int err;

	err = creative_dsp_scp_send(chip, status_get, &value, 1);
	if (err) {
		dev_warn_ratelimited(chip->dev,
				     "ZxR: InFX status 0x80/0x3d read failed (%d)\n",
				     err);
		return;
	}
	dev_info_ratelimited(chip->dev,
			     "ZxR: InFX status 0x80/0x3d read in %u ms (%u DSP announcements)\n",
			     jiffies_to_msecs(jiffies - start),
			     atomic_read(&chip->scp_unsol) - announcements);
}

static int zxr_enable_infx(struct creative_chip *chip, bool focus, bool restart)
{
	const u32 enabled = 0x3f800000;
	int err;

	/* Focus selects the two-channel voice route observed on the ZxR. */
	err = zxr_stream(chip, 0x03, false);
	err = err ?: zxr_stream(chip, 0x04, false);
	if (restart) {
		/* Windows stops the voice processor when changing the mic mode. */
		err = err ?: zxr_param(chip, CONTROL_PARAM_VIP_SOURCE, 0);
		err = err ?: zxr_scp(chip, 0x80, 0x05, 0);
		if (!err)
			zxr_read_infx_status(chip, 0);
	}
	err = err ?: zxr_rate(chip, 0x03, ZXR_SR_16); /* MICIN1 */
	err = err ?: zxr_rate(chip, 0x0c, ZXR_SR_16); /* MICOUT1 */
	err = err ?: zxr_scp(chip, 0x80, 0x00, focus ? 0x40000000 : enabled);
	err = err ?: zxr_scp(chip, 0x80, 0x05, enabled);
	if (!err)
		zxr_read_infx_status(chip, enabled);
	err = err ?: zxr_param(chip, CONTROL_PARAM_VIP_SOURCE, 1);
	if (err)
		return err;

	msleep(60);
	err = zxr_stream(chip, 0x03, true);
	return err ?: zxr_stream(chip, 0x04, true);
}

static int zxr_setup_headphones(struct creative_chip *chip)
{
	bool was_valid = chip->zxr_hp_gain_valid;
	bool was_high = chip->zxr_hp_high_gain;
	/* Direct left the ACM relay, DAC2PORT and 600 Ohm exactly as they are. */
	bool same_relay = chip->zxr_output == ZXR_DIRECT && chip->zxr_direct_hp;
	int err = 0;

	if (!same_relay) {
		/*
		 * Windows HP relay: front off, surround on, HP amp on. The
		 * 600 ohm load is a user property (06-gpio-relay.md 4.3), so
		 * re-apply the request instead of forcing it low. Do it while
		 * the ACM amp is still muted; on any failure mute the amp and
		 * the pin rather than leaving an unknown load live.
		 */
		err = zxr_gpio_command(chip, 0x002);
		err = err ?: zxr_gpio_command(chip, 0x103);
		err = err ?: zxr_apply_headphone_load(chip);
		err = err ?: zxr_gpio_command(chip, 0x105);
		err = err ?: zxr_param(chip, 0x0d, 0x21); /* DAC2PORT: headphones */
		if (err)
			zxr_force_amps_off(chip);
		zxr_headphone_gain_notify(chip, was_valid, was_high);
	}
	err = err ?: zxr_scp(chip, 0x8f, 0x01, 0); /* EQ bypass attenuation */
	err = err ?: zxr_set_route_volume(chip, chip->zxr_volume,
						    ZXR_HEADPHONES);
	err = err ?: zxr_outfx_restore(chip, false);
	err = err ?: zxr_set_output_pin(chip, ZXR_ACM_HP_PIN, ZXR_HEADPHONE_PIN_ON);
	if (err)
		return err;
	if (creative_zxr_winfw_abi(chip))
		return zxr_win_unmute(chip, "headphone unmute");
	return zxr_scp(chip, 0x96, 0x3a, 0); /* release DSP mute last */
}

static int zxr_select_rca(struct creative_chip *chip)
{
	int err;

	/*
	 * Windows speaker order: mute the ACM HP amp first, set DAC2PORT,
	 * then unmute the front RCA amp last (06-gpio-relay.md 4.2).
	 *
	 * Surround stays 0x103: the report's 0x003 speaker value is ambiguous
	 * on a default ZxR because ctHda.inf sets HeadphoneAlwaysDual=1, which
	 * may skip the mode-3 GPIO branch entirely (06-gpio-relay.md 4.1 and
	 * 9.1). Do not change it without a Windows trace.
	 *
	 * Do not touch the 600 ohm relay: it is an independent user property
	 * (06-gpio-relay.md 4.3) and must survive a Speakers selection.
	 */
	err = zxr_gpio_command(chip, 0x005);        /* HP amp off first */
	err = err ?: zxr_param(chip, 0x0d, 0x24);   /* DAC2PORT: speakers */
	err = err ?: zxr_gpio_command(chip, 0x103); /* surround on */
	err = err ?: zxr_gpio_command(chip, 0x102); /* front on last */
	if (err)
		zxr_force_amps_off(chip);
	return err;
}

/*
 * direct says this pin carries the Direct Stereo stream. Only then does
 * Master Playback Switch own the pin itself: a processed output is muted by
 * the DAC amp, so its pin must stay open for the unmute to be audible and
 * the decision cannot depend on a not-yet-updated zxr_output field.
 */
static int zxr_enable_rca_pins(struct creative_chip *chip, bool direct)
{
	int err;

	if (direct && chip->zxr_muted)
		return zxr_set_output_pin(chip, ZXR_FRONT_PIN, 0);
	err = zxr_write(chip, ZXR_FRONT_PIN, AC_VERB_SET_EAPD_BTLENABLE,
			AC_EAPDBTL_EAPD);
	return err ?: zxr_set_output_pin(chip, ZXR_FRONT_PIN, AC_PINCTL_OUT_EN);
}

/*
 * Experimental Direct-on-ACM-headphones selection. This mirrors the relay
 * and DAC2PORT part of zxr_setup_headphones() but deliberately leaves the DSP
 * muted: Direct bypasses the DSP, so only the converter's stream and the
 * analog pin/relay may carry audio. The pin itself stays muted until the
 * Direct route has been verified, then zxr_enable_acm_hp_pins() opens it.
 */
static int zxr_select_acm_hp(struct creative_chip *chip)
{
	bool was_valid = chip->zxr_hp_gain_valid;
	bool was_high = chip->zxr_hp_high_gain;
	int err;

	/*
	 * Windows ZxR headphone relay: GPIO 2 low, 3 high, 5 high. Keep the
	 * user's 600 ohm request (06-gpio-relay.md 4.3) and apply it while the
	 * ACM amp is still muted; on failure mute the amp and the pin.
	 */
	err = zxr_gpio_command(chip, 0x002);
	err = err ?: zxr_gpio_command(chip, 0x103);
	err = err ?: zxr_apply_headphone_load(chip);
	err = err ?: zxr_gpio_command(chip, 0x105);
	err = err ?: zxr_param(chip, 0x0d, 0x21); /* DAC2PORT: headphones */
	if (err)
		zxr_force_amps_off(chip);
	zxr_headphone_gain_notify(chip, was_valid, was_high);
	return err;
}

static int zxr_enable_acm_hp_pins(struct creative_chip *chip, bool direct)
{
	/* Master Playback Switch owns a Direct stream's pin; keep it muted. */
	return zxr_set_output_pin(chip, ZXR_ACM_HP_PIN,
				  direct && chip->zxr_muted ? 0 :
				  ZXR_HEADPHONE_PIN_ON);
}

/* Center/LFE and rear surround are only opened for layouts that use them;
 * 2.0 keeps the previous front-RCA-only pin state. */
static int zxr_enable_speaker_pins(struct creative_chip *chip)
{
	u8 cfg = chip->zxr_speaker_cfg;
	int err;

	err = zxr_enable_rca_pins(chip, false);
	if (cfg == ZXR_SPK_2_0)
		err = err ?: zxr_set_output_pin(chip, ZXR_CENTER_LFE_PIN, 0);
	else
		err = err ?: zxr_set_output_pin(chip, ZXR_CENTER_LFE_PIN,
						AC_PINCTL_OUT_EN);
	if (cfg < ZXR_SPK_4_0)
		return err ?: zxr_set_output_pin(chip, ZXR_REAR_SURR_PIN, 0);
	return err ?: zxr_set_output_pin(chip, ZXR_REAR_SURR_PIN,
					 AC_PINCTL_OUT_EN);
}

static int zxr_setup_speakers(struct creative_chip *chip)
{
	/* Direct from the RCA side already has the speaker relay and DAC2PORT. */
	bool same_relay = chip->zxr_output == ZXR_DIRECT && !chip->zxr_direct_hp;
	int err = 0;

	if (!same_relay)
		err = zxr_select_rca(chip);
	err = err ?: zxr_scp(chip, 0x96, 0x1f, 0); /* bypass speaker EQ */
	err = err ?: zxr_set_route_volume(chip, chip->zxr_volume,
						    ZXR_SPEAKERS);
	/* The outfx restore sends the speaker block too (levels, delays, bass
	 * redirect, full range), still inside the output mute. */
	err = err ?: zxr_outfx_restore(chip, true);
	err = err ?: zxr_enable_speaker_pins(chip);
	return err ?: zxr_speaker_mute(chip, false);
}

static int zxr_setup_output(struct creative_chip *chip, bool speakers)
{
	return speakers ? zxr_setup_speakers(chip) : zxr_setup_headphones(chip);
}

#define ZXR_PLAYBACK_STREAM	0x14
#define ZXR_DIRECT_REF_STREAM	0x07
#define ZXR_DSP_PLAYBACK_STREAM	0x0c
#define ZXR_PLAYBACK_CP		0x48
#define ZXR_RCA_SRC_CP		0x91
#define ZXR_RCA_SRC_CTL		0x18a020
#define ZXR_SRC_CLOCK_96	0x43
#define ZXR_SRC_CLOCK_192	0x83
#define ZXR_DIRECT_MAX_PAIRS	16

/* The queue can become busy again after the first idle sample.
 * Confirm idle under the same lock as the reference read. Charge both
 * samples to one budget and let other replay users run between retries.
 */
static int zxr_wait_idle_locked(struct creative_chip *chip, const char *why)
{
	bool idle = false;
	int depth, remaining = 100;

	lockdep_assert_held(&chip->zxr_mutex);
	lockdep_assert_held(&chip->replay_mutex);
	while (remaining--) {
		depth = ae9_8051_queue_depth(chip);
		if (depth < 0) {
			chip->r51_q_unread++;
			if (!chip->r51_q_failing)
				dev_warn_ratelimited(chip->dev,
						     "ZxR: queue unreadable for %s (%d)\n",
						     why, depth);
			chip->r51_q_failing = true;
			return depth;
		}
		chip->r51_q_failing = false;
		if (!depth && idle)
			return 0;
		if (idle)
			dev_warn_ratelimited(chip->dev,
					     "ZxR: 8051 queue recheck for %s found depth %d\n",
					     why, depth);
		idle = !depth;
		if (!idle && remaining) {
			mutex_unlock(&chip->replay_mutex);
			usleep_range(1000, 1500);
			mutex_lock(&chip->replay_mutex);
		}
	}
	dev_warn_ratelimited(chip->dev,
			     "ZxR: queue idle unconfirmed for %s, last depth %d\n",
			     why, depth);
	return -ETIMEDOUT;
}

static int zxr_idle_stream_refs_locked(struct creative_chip *chip, u16 address)
{
	int err;

	/* A timed-out START may still be queued with the count at zero. */
	err = zxr_wait_idle_locked(chip, "playback references");
	return err ?: ae9_8051_xram_byte_locked(chip, address);
}

static int zxr_idle_stream_refs(struct creative_chip *chip, u16 address)
{
	int refs;

	mutex_lock(&chip->replay_mutex);
	refs = zxr_idle_stream_refs_locked(chip, address);
	mutex_unlock(&chip->replay_mutex);
	return refs;
}

static int zxr_stop_playback_route(struct creative_chip *chip)
{
	const u16 address = AE9_XRAM_STREAM_REFS(ZXR_PLAYBACK_STREAM);
	int refs, err;

	/* Serialize the reference check and STOP with other replay users.
	 * The subsequent XRAM poll takes replay_mutex itself.
	 */
	mutex_lock(&chip->replay_mutex);
	refs = zxr_idle_stream_refs_locked(chip, address);
	if (refs != 1) {
		mutex_unlock(&chip->replay_mutex);
		return refs > 1 ? -EBUSY : refs;
	}
	err = zxr_stream(chip, ZXR_PLAYBACK_STREAM, false);
	mutex_unlock(&chip->replay_mutex);
	if (err)
		return err;
	err = read_poll_timeout(ae9_8051_xram_byte, refs, refs <= 0,
				1000, 100000, false, chip, address);
	if (err)
		dev_warn_ratelimited(chip->dev,
				     "ZxR: stream %#x STOP timed out, last reference count %d\n",
				     ZXR_PLAYBACK_STREAM, refs);
	return err ?: refs;
}

static int zxr_set_dsp_playback_ref(struct creative_chip *chip, bool on)
{
	enum zxr_dsp_playback_ref target = on ? ZXR_DSP_REF_OWNED : ZXR_DSP_REF_ABSENT;
	int refs, host, wuh, expected, actual, err, command_err;
	u8 bindings;

	lockdep_assert_held(&chip->zxr_mutex);
	if (chip->zxr_dsp_playback_ref == target)
		return 0;
	/* Binds of DAC 0x02 and What U Hear can each contribute one ref.
	 * zxr_mutex excludes new binds once their firmware work is idle.
	 */
	refs = zxr_idle_stream_refs(chip, AE9_XRAM_STREAM0C_REFS);
	if (refs < 0 || refs >= U8_MAX)
		return refs < 0 ? refs : -EIO;
	host = ae9_8051_xram_byte(chip, AE9_XRAM_STREAM_REFS(0x05));
	wuh = ae9_8051_xram_byte(chip, AE9_XRAM_STREAM_REFS(0x0b));
	if (host < 0 || wuh < 0 || host == U8_MAX || wuh == U8_MAX ||
	    refs < !!host + !!wuh)
		return -EIO;
	bindings = (host ? BIT(0) : 0) | (wuh ? BIT(1) : 0);
	if (chip->zxr_dsp_playback_ref == ZXR_DSP_REF_UNKNOWN) {
		if (bindings != chip->zxr_dsp_ref_bindings)
			return -EAGAIN;
		if (refs == chip->zxr_dsp_ref_floor)
			chip->zxr_dsp_playback_ref = ZXR_DSP_REF_ABSENT;
		else if (refs == chip->zxr_dsp_ref_floor + 1)
			chip->zxr_dsp_playback_ref = ZXR_DSP_REF_OWNED;
		else
			return -EIO;
		if (chip->zxr_dsp_playback_ref == target)
			return 0;
	}
	if ((on && refs >= U8_MAX - 1) || (!on && refs <= !!host + !!wuh))
		return -EIO;
	if (on && !refs) {
		err = zxr_param(chip, CONTROL_PARAM_STREAM_ID, ZXR_DSP_PLAYBACK_STREAM);
		err = err ?: zxr_param(chip, CONTROL_PARAM_STREAMS_CHANNELS, 6);
		if (err)
			return err;
	}
	/* What U Hear can hold a separate firmware reference to this stream. */
	expected = refs + (on ? 1 : -1);
	chip->zxr_dsp_ref_floor = on ? refs : expected;
	chip->zxr_dsp_ref_bindings = bindings;
	command_err = zxr_stream(chip, ZXR_DSP_PLAYBACK_STREAM, on);
	err = read_poll_timeout(ae9_8051_xram_byte, actual,
				actual == expected || creative_ae9_dead(chip), 1000, 100000,
				false, chip, AE9_XRAM_STREAM0C_REFS);
	if (!err && command_err && actual == expected)
		actual = zxr_idle_stream_refs(chip, AE9_XRAM_STREAM0C_REFS);
	if (!err && actual == expected && !creative_ae9_dead(chip)) {
		chip->zxr_dsp_playback_ref = target;
		return 0;
	}
	chip->zxr_dsp_playback_ref = ZXR_DSP_REF_UNKNOWN;
	dev_warn_ratelimited(chip->dev,
			     "ZxR: cannot verify DSP playback references (%d -> %d, expected %d)\n",
			     refs, actual, expected);
	return command_err ?: err ?: -EIO;
}

static int zxr_playback_route(struct creative_chip *chip, u8 dest, u8 rate)
{
	int err;

	err = zxr_param(chip, CONTROL_PARAM_STREAM_ID, ZXR_PLAYBACK_STREAM);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAM_SOURCE_CONN, ZXR_PLAYBACK_CP);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAM_DEST_CONN, dest);
	err = err ?: zxr_rate(chip, ZXR_PLAYBACK_CP, rate);
	if (dest == ZXR_RCA_SRC_CP)
		err = err ?: zxr_rate(chip, dest, ZXR_SR_96);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAM_ID, ZXR_PLAYBACK_STREAM);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAMS_CHANNELS, 2);
	return err ?: zxr_stream(chip, ZXR_PLAYBACK_STREAM, true);
}

static int zxr_write_src_clock(struct creative_chip *chip, u8 target)
{
	unsigned int unsteady = 0;
	u32 active;
	int err;

	err = creative_dsp_chipio_write(chip, ZXR_RCA_SRC_CTL, target);
	err = err ?: ae9_chipio_read_pair(chip, ZXR_RCA_SRC_CTL, &active, &unsteady);
	return err ?: (active == target ? 0 : -EIO);
}

static int zxr_direct_clock(struct creative_chip *chip, bool high_rate)
{
	u8 target = high_rate ? ZXR_SRC_CLOCK_192 : ZXR_SRC_CLOCK_96;
	unsigned int unsteady = 0;
	u32 active;
	int err;

	/*
	 * Clock/rate switch plus the external DAC's range select. The reset
	 * pulse that an earlier revision sent here (pins 5/2/3 low, pin 0 low,
	 * then pin 0 high) is not backed by any capture and drives GPIO pin 0
	 * on a live card; the Windows INF's 192KSR_SelPin (GPIO 4) is part of
	 * the rate switch, so drive it after the clock write.
	 */
	err = ae9_chipio_read_pair(chip, ZXR_RCA_SRC_CTL, &active, &unsteady);
	if (err || active == U32_MAX)
		return err ?: -EIO;
	chip->zxr_src_clock = 0;
	err = zxr_rate(chip, ZXR_RCA_SRC_CP, high_rate ? ZXR_SR_192 : ZXR_SR_96);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAM_ID, ZXR_DIRECT_REF_STREAM);
	err = err ?: zxr_param(chip, CONTROL_PARAM_STREAM_DEST_CONN, ZXR_RCA_SRC_CP);
	err = err ?: zxr_write_src_clock(chip, target);
	err = err ?: zxr_gpio_command(chip, high_rate ? 0x104 : 0x004);
	if (!err)
		chip->zxr_src_clock = target;
	return err;
}

static int zxr_direct_copy_routes(struct creative_chip *chip, unsigned int pairs,
				  bool high_rate)
{
	struct zxr_route_entry entries[ZXR_DIRECT_MAX_PAIRS];
	DECLARE_BITMAP(seen, ZXR_ROUTE_WORDS);
	unsigned int n = 0, i, unsteady = 0;
	int src, dest, err;

	bitmap_zero(seen, ZXR_ROUTE_WORDS);
	mutex_lock(&chip->replay_mutex);
	err = zxr_wait_idle_locked(chip, "Direct route copy");
	if (err)
		goto out;
	err = -EIO;
	src = ae9_8051_xram_byte_locked(chip, 0x1578 + ZXR_DIRECT_REF_STREAM);
	dest = ae9_8051_xram_byte_locked(chip, 0x1578 + ZXR_PLAYBACK_STREAM);
	while (src != 0xff && dest != 0xff) {
		u32 from, to;

		if (src < 0 || dest < 0 || n >= ARRAY_SIZE(entries) ||
		    test_and_set_bit(src, seen) || test_and_set_bit(dest, seen))
			goto out;
		if (ae9_chipio_read_pair(chip, 0x190000 + 4 * src, &from, &unsteady) ||
		    ae9_chipio_read_pair(chip, 0x190000 + 4 * dest, &to, &unsteady) ||
		    (from >> 18) || (to >> 18) || !(from & BIT(16)) || !(to & BIT(16)))
			goto out;
		entries[n++] = (struct zxr_route_entry){ dest, (to & ~0xffU) | (from & 0xff) };
		src = ae9_8051_xram_byte_locked(chip, AE9_XRAM_SLOT_NEXT + src);
		dest = ae9_8051_xram_byte_locked(chip, AE9_XRAM_SLOT_NEXT + dest);
	}
	/* At 192 kHz the reference list ends before the destination does. */
	if (n != pairs || src != 0xff || dest < 0 ||
	    (dest != 0xff && (!high_rate || test_bit(dest, seen))))
		goto out;
	for (i = 0; i < n; i++) {
		u32 addr = 0x190000 + 4 * entries[i].slot;
		u32 actual;

		if (creative_dsp_chipio_write(chip, addr, entries[i].value) ||
		    ae9_chipio_read_pair(chip, addr, &actual, &unsteady) ||
		    actual != entries[i].value)
			goto out;
	}
	err = creative_dsp_chipio_write(chip, AE9_RT_APPLY, 1);
out:
	creative_dsp_chipio_addr_invalidate();
	mutex_unlock(&chip->replay_mutex);
	return err;
}

static int zxr_direct_route(struct creative_chip *chip, unsigned int rate)
{
	u8 cp_rate;
	unsigned int pairs;
	int err;

	switch (rate) {
	case 44100:
		cp_rate = ZXR_SR_44_1;
		pairs = 6;
		break;
	case 48000:
		cp_rate = ZXR_SR_48;
		pairs = 6;
		break;
	case 88200:
		cp_rate = ZXR_SR_88_2;
		pairs = 8;
		break;
	case 96000:
		cp_rate = ZXR_SR_96;
		pairs = 4;
		break;
	case 192000:
		cp_rate = ZXR_SR_192;
		pairs = 8;
		break;
	default:
		return -EINVAL;
	}
	err = zxr_playback_route(chip, 0, cp_rate);
	if (err)
		return err;
	err = zxr_direct_copy_routes(chip, pairs, rate == 192000);
	if (err)
		dev_warn_ratelimited(chip->dev,
				     "ZxR: Direct route copy failed (%d)\n", err);
	return err;
}

static int zxr_processed_route(struct creative_chip *chip)
{
	static const struct zxr_route_entry dac[] = {
		{ 0, 0x1f8c0 }, { 1, 0x1f9c1 }, { 2, 0x1fac6 }, { 3, 0x1fbc7 },
	};
	static const struct zxr_route_entry dsp[] = {
		{ 2, 0x140c2 }, { 3, 0x141c3 }, { 4, 0x150c4 }, { 5, 0x151c5 },
		{ 8, 0x142c8 }, { 9, 0x143c9 }, { 10, 0x152ca }, { 11, 0x153cb },
	};
	int err;

	err = zxr_playback_route(chip, ZXR_RCA_SRC_CP, ZXR_SR_96);
	err = err ?: zxr_remap(chip, ZXR_PLAYBACK_STREAM, dac, ARRAY_SIZE(dac));
	err = err ?: zxr_remap(chip, ZXR_DSP_PLAYBACK_STREAM, dsp, ARRAY_SIZE(dsp));
	chip->zxr_processed_route_ready = !err;
	return err;
}

static int zxr_restore_processed_route(struct creative_chip *chip)
{
	int err;

	err = zxr_stop_playback_route(chip);
	err = err ?: zxr_direct_clock(chip, false);
	err = err ?: zxr_set_dsp_playback_ref(chip, true);
	return err ?: zxr_processed_route(chip);
}

static int zxr_route_init(struct creative_chip *chip, int *clock_err)
{
	int err;

	/* Keep the analog outputs off while programming the DSP and relays. */
	err = zxr_mute_pins(chip);
	err = err ?: zxr_scp(chip, 0x96, 0x3a, 0x3f800000);
	/* Match ca0132's mic setup before the first DSP stream allocation. */
	err = err ?: zxr_set_mic1_direct(chip);
	err = err ?: zxr_rate(chip, 0x05, ZXR_SR_96); /* MICIN2 */
	err = err ?: zxr_rate(chip, 0x0e, ZXR_SR_96); /* MICOUT2 */
	err = err ?: zxr_scp(chip, 0x80, 0x01, 0);
	if (!err)
		zxr_log_mic_state(chip, "before-start");
	err = err ?: zxr_start_dsp_streams(chip);
	if (err)
		return err;
	zxr_log_mic_state(chip, "after-start");
	*clock_err = zxr_write_src_clock(chip, ZXR_SRC_CLOCK_96);
	*clock_err = *clock_err ?: zxr_gpio_command(chip, 0x004);
	if (*clock_err == -ENODEV || creative_ae9_dead(chip))
		return -ENODEV;
	if (!*clock_err) {
		chip->zxr_src_clock = ZXR_SRC_CLOCK_96;
		err = zxr_processed_route(chip);
	}
	err = err ?: zxr_scp(chip, 0x32, 0, 0x40000000);
	err = err ?: zxr_scp(chip, 0x80, 4, 0);
	/* Disable the two internal mic-to-output loopback paths. */
	err = err ?: zxr_monitor_write(chip, false);
	chip->zxr_monitor_active = false;
	if (!err && !chip->zxr_mic_needs_setup) {
		err = zxr_setup_mic(chip);
		if (!err)
			zxr_log_mic_state(chip, "after-mic");
	}
	return err;
}
