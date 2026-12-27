// SPDX-License-Identifier: GPL-2.0-or-later
// ZxR analog and optical playback, ACM mic and What U Hear.

#include <linux/bitfield.h>
#include <linux/interrupt.h>
#include <linux/sizes.h>
#include <sound/pcm_params.h>

#define ZXR_CAPTURE_NID		0x07
#define ZXR_DIRECT_PCM		1
#define ZXR_OPTICAL_PCM		4
#define ZXR_PASSTHROUGH_PCM	5
#define ZXR_OPTICAL_PIN		0x0c

/* A CTHDA BDL entry must not cross a 4 KiB boundary (snd_hda_intel's
 * AZX_DCAPS_4K_BDLE_BOUNDARY), so every entry is at most one page. A period
 * is split into one entry per page segment; only the entry that ends a
 * period carries the completion interrupt, so ALSA still sees one period
 * per period. This makes any frame-aligned period work, not only 4 KiB
 * multiples: the 6-channel 12/24-byte frames no longer force 12 KiB.
 *
 * The historical range is one page (4 KiB) per period, up to 32 periods
 * (128 KiB). The common 128-entry BDL covers every such layout. The
 * 256-byte floor is 64 frames of S16 stereo (512 bytes for S32, 768/1536
 * bytes for 6 channels), which covers the 64/128/256-frame ASIO-sized
 * buffers. Periods step by 128 bytes because a BDL entry address must be
 * 128-byte aligned; with the frame size this also keeps every split entry
 * aligned for the DSP slots.
 */
#define ZXR_BDL_ENTRY_BYTES	SZ_4K
#define ZXR_PERIOD_BYTES_MIN	256
#define ZXR_PERIOD_BYTES_STEP	128
/* Preserve the ZxR period and buffer limits. */
#define ZXR_PERIOD_BYTES_MAX	SZ_4K
#define ZXR_PERIODS_MAX		32
#define ZXR_BUFFER_BYTES_MAX	(ZXR_PERIODS_MAX * SZ_4K)
/* Keep the previously advertised ZxR capture period and buffer range. */
#define ZXR_CAP_PERIOD_BYTES_MAX SZ_4K
#define ZXR_CAP_PERIODS_MAX 32
#define ZXR_CAP_BUFFER_BYTES_MAX (ZXR_CAP_PERIODS_MAX * SZ_4K)
#define ZXR_RATE_MAX_6CH	96000

/* Windows' 5.1 order: FL FR FC LFE RL RR. Pin 0x10 carries C/LFE and
 * pin 0x11 rear, the reverse of ALSA's default pin order.
 */
static const struct snd_pcm_chmap_elem zxr_chmaps[] = {
	{ .channels = 2, .map = { SNDRV_CHMAP_FL, SNDRV_CHMAP_FR } },
	{ .channels = 6, .map = { SNDRV_CHMAP_FL, SNDRV_CHMAP_FR,
				  SNDRV_CHMAP_FC, SNDRV_CHMAP_LFE,
				  SNDRV_CHMAP_RL, SNDRV_CHMAP_RR } },
	{ }
};

static const unsigned int zxr_ch_list[] = { 2, 6 };
static const struct snd_pcm_hw_constraint_list zxr_ch_constraint = {
	.count = ARRAY_SIZE(zxr_ch_list),
	.list = zxr_ch_list,
};

static const struct snd_pcm_hardware zxr_pcm_hardware = {
	.info = SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID |
		SNDRV_PCM_INFO_INTERLEAVED,
	.formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S32_LE,
	.subformats = SNDRV_PCM_SUBFMTBIT_MSBITS_24,
	/* Rates common to the ACM DAC and ADC; open adds their own rates. */
	.rates = SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 | SNDRV_PCM_RATE_96000,
	.rate_min = 44100,
	.rate_max = 96000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = ZXR_BUFFER_BYTES_MAX,
	.period_bytes_min = ZXR_PERIOD_BYTES_MIN,
	.period_bytes_max = ZXR_PERIOD_BYTES_MAX,
	.periods_min = 2,
	.periods_max = ZXR_PERIODS_MAX,
};

static bool zxr_optical_available(struct creative_chip *chip);
static int zxr_optical_setup(struct creative_chip *chip);
static int zxr_optical_clear_locked(struct creative_chip *chip);

static enum zxr_pcm_path zxr_pcm_path(struct snd_pcm_substream *substream)
{
	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK)
		return substream->pcm->device == ZXR_OPTICAL_PCM ||
		       substream->pcm->device == ZXR_PASSTHROUGH_PCM ?
		       ZXR_PCM_OPTICAL : ZXR_PCM_PLAYBACK;
	return substream->pcm->device == AE9_XCAP_WUH + 1 ?
	       ZXR_PCM_WUH : ZXR_PCM_MIC;
}

static unsigned int zxr_pcm_base(struct creative_chip *chip,
				 enum zxr_pcm_path path)
{
	if (path == ZXR_PCM_OPTICAL)
		return CREATIVE_OPT_STREAM_BASE;
	if (path == ZXR_PCM_WUH)
		return ae9_xcaps[AE9_XCAP_WUH].base;
	return path == ZXR_PCM_MIC ? CREATIVE_CAP_STREAM_BASE :
	       chip->playback_stream_base;
}

static u16 *zxr_pcm_configured(struct creative_chip *chip,
			       enum zxr_pcm_path path)
{
	if (path == ZXR_PCM_OPTICAL)
		return &chip->opt_format;
	if (path == ZXR_PCM_WUH)
		return &chip->zxr_wuh_format;
	return path == ZXR_PCM_MIC ? &chip->cap_format : &chip->pb_format;
}

static int zxr_card_ready(struct creative_chip *chip)
{
	if (creative_ae9_dead(chip) || READ_ONCE(chip->unloading) ||
	    pci_dev_is_disconnected(chip->pci))
		return -ENODEV;
	if (READ_ONCE(chip->suspended) || !READ_ONCE(chip->dsp_done) ||
	    READ_ONCE(chip->zxr_router_read))
		return -EBUSY;
	return 0;
}

static int zxr_pcm_ready(struct creative_chip *chip, enum zxr_pcm_path path)
{
	if (path == ZXR_PCM_OPTICAL &&
	    (!READ_ONCE(chip->zxr_optical_ready) ||
	     READ_ONCE(chip->zxr_dbpro_unresponsive)))
		return -ENODEV;
	return zxr_card_ready(chip);
}

static void zxr_pcm_format(struct creative_chip *chip, enum zxr_pcm_path path,
			   u16 format)
{
	unsigned long flags;

	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	WRITE_ONCE(*zxr_pcm_configured(chip, path), format);
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
}

/* 5.1 is limited to 96 kHz; stereo keeps the 192 kHz rate. */
static int zxr_rule_rate_by_ch(struct snd_pcm_hw_params *params,
			       struct snd_pcm_hw_rule *rule)
{
	struct snd_interval *ch = hw_param_interval(params,
						    SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_interval *rate = hw_param_interval(params,
						      SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval merge = { .min = 44100, .max = ZXR_RATE_MAX_6CH,
				      .integer = 1 };

	if (ch->min <= 2)
		return 0;
	return snd_interval_refine(rate, &merge);
}

static int zxr_rule_ch_by_rate(struct snd_pcm_hw_params *params,
			       struct snd_pcm_hw_rule *rule)
{
	struct snd_interval *ch = hw_param_interval(params,
						    SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_interval *rate = hw_param_interval(params,
						      SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval stereo = { .min = 2, .max = 2, .integer = 1 };

	if (rate->min <= ZXR_RATE_MAX_6CH)
		return 0;
	return snd_interval_refine(ch, &stereo);
}

static int zxr_pcm_open(struct snd_pcm_substream *substream)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct snd_pcm_hardware *hw = &runtime->hw;
	enum zxr_pcm_path path = zxr_pcm_path(substream);
	int err;

	err = zxr_card_ready(chip);
	if (err)
		return err;
	*hw = zxr_pcm_hardware;
	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE) {
		hw->periods_max = ZXR_CAP_PERIODS_MAX;
		hw->buffer_bytes_max = ZXR_CAP_BUFFER_BYTES_MAX;
		hw->period_bytes_max = ZXR_CAP_PERIOD_BYTES_MAX;
	}
	switch (path) {
	case ZXR_PCM_OPTICAL:
		if (substream->pcm->device == ZXR_PASSTHROUGH_PCM)
			hw->formats = SNDRV_PCM_FMTBIT_S16_LE;
		break;
	case ZXR_PCM_PLAYBACK: /* DACs 0x02 and 0x06 both report 0x000a05e0 */
		hw->rates |= SNDRV_PCM_RATE_192000;
		hw->rate_max = 192000;
		if (substream->pcm->device == 0) {
			/* Processed PCM 0: stereo or 5.1 through the DSP. */
			hw->channels_max = 6;
			err = snd_pcm_hw_constraint_list(runtime, 0,
					SNDRV_PCM_HW_PARAM_CHANNELS,
					&zxr_ch_constraint);
			if (err < 0)
				return err;
			err = snd_pcm_hw_rule_add(runtime, 0,
					SNDRV_PCM_HW_PARAM_RATE,
					zxr_rule_rate_by_ch, NULL,
					SNDRV_PCM_HW_PARAM_CHANNELS, -1);
			if (err < 0)
				return err;
			err = snd_pcm_hw_rule_add(runtime, 0,
					SNDRV_PCM_HW_PARAM_CHANNELS,
					zxr_rule_ch_by_rate, NULL,
					SNDRV_PCM_HW_PARAM_RATE, -1);
			if (err < 0)
				return err;
		}
		break;
	case ZXR_PCM_MIC: /* ADC 0x07: PCM capability 0x000a01e4 */
		hw->rates |= SNDRV_PCM_RATE_16000;
		hw->rate_min = 16000;
		break;
	case ZXR_PCM_WUH:
		hw->formats = SNDRV_PCM_FMTBIT_S32_LE;
		hw->rates = SNDRV_PCM_RATE_48000;
		hw->rate_min = 48000;
		hw->rate_max = 48000;
		/* Windows reconfigures this capture endpoint to 48 kHz / 6 ch
		 * while its software encoder runs. The DSP's What U Hear tap
		 * feeds ADC 0x0a with the speaker mix, so expose 2 or 6
		 * channels (Windows order FL FR FC LFE RL RR). Two channels
		 * keep the existing stereo apps unchanged.
		 */
		hw->channels_max = 6;
		err = snd_pcm_hw_constraint_list(runtime, 0,
				SNDRV_PCM_HW_PARAM_CHANNELS,
				&zxr_ch_constraint);
		if (err < 0)
			return err;
		/* Period range/step come from the generic BDL constraints
		 * below; a 6-channel S32 frame is 24 bytes and the 128-byte
		 * step keeps every period frame-aligned. */
		break;
	default:
		return -EINVAL;
	}
	/* snd_pcm_hw_constraint_integer() returns >0 when it changed the
	 * interval, 0 when it was already satisfied, and <0 on error; the
	 * msbits helper returns 0 or <0. Only a negative value is an error.
	 * Returning the positive value aborted open() before
	 * playback_substream was set, so the IRQ handler never called
	 * snd_pcm_period_elapsed() and every write/drain timed out (~one
	 * buffer) with -EIO.
	 */
	err = snd_pcm_hw_constraint_msbits(runtime, 0, 32, 24);
	if (err < 0)
		return err;
	err = snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);
	if (err < 0)
		return err;
	/* BDL entry addresses are 128-byte aligned; a period and the ring
	 * built from it must keep that alignment at every entry start. */
	err = snd_pcm_hw_constraint_step(runtime, 0,
					SNDRV_PCM_HW_PARAM_PERIOD_BYTES,
					ZXR_PERIOD_BYTES_STEP);
	if (err < 0)
		return err;
	err = snd_pcm_hw_constraint_step(runtime, 0,
					SNDRV_PCM_HW_PARAM_BUFFER_BYTES,
					ZXR_PERIOD_BYTES_STEP);
	if (err < 0)
		return err;
	err = 0;
	if (path == ZXR_PCM_OPTICAL) {
		mutex_lock(&chip->zxr_mutex);
		/* PCM 4 and PCM 5 share one DMA descriptor and converter. */
		err = zxr_card_ready(chip);
		if (!err && !zxr_optical_available(chip))
			err = -ENODEV;
		if (!err && chip->opt_substream)
			err = -EBUSY;
		if (!err)
			WRITE_ONCE(chip->opt_substream, substream);
		mutex_unlock(&chip->zxr_mutex);
	} else if (path == ZXR_PCM_WUH) {
		WRITE_ONCE(chip->xcap[AE9_XCAP_WUH].substream, substream);
	} else if (path == ZXR_PCM_MIC) {
		mutex_lock(&chip->zxr_mutex);
		WRITE_ONCE(chip->capture_substream, substream);
		mutex_unlock(&chip->zxr_mutex);
	} else {
		mutex_lock(&chip->zxr_mutex);
		/* The two playback PCMs share one hardware stream and BDL. */
		if (chip->playback_substream)
			err = -EBUSY;
		else
			WRITE_ONCE(chip->playback_substream, substream);
		mutex_unlock(&chip->zxr_mutex);
	}
	return err;
}

static int zxr_pcm_close(struct snd_pcm_substream *substream)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	enum zxr_pcm_path path = zxr_pcm_path(substream);

	if (path == ZXR_PCM_OPTICAL) {
		mutex_lock(&chip->zxr_mutex);
		if (chip->opt_substream == substream) {
			WRITE_ONCE(chip->opt_substream, NULL);
			if (chip->zxr_irq_registered)
				synchronize_irq(chip->pci->irq);
		}
		mutex_unlock(&chip->zxr_mutex);
	} else if (path == ZXR_PCM_WUH) {
		WRITE_ONCE(chip->xcap[AE9_XCAP_WUH].substream, NULL);
		/* Wait for an IRQ that still holds the previous substream. */
		if (chip->zxr_irq_registered)
			synchronize_irq(chip->pci->irq);
	} else if (path == ZXR_PCM_MIC) {
		mutex_lock(&chip->zxr_mutex);
		WRITE_ONCE(chip->capture_substream, NULL);
		mutex_unlock(&chip->zxr_mutex);
		/* The hardware monitor outlives a recording: keep its loopbacks
		 * applied if it is on. */
		creative_zxr_monitor_sync(chip);
	} else {
		mutex_lock(&chip->zxr_mutex);
		if (!zxr_pcm_ready(chip, path))
			creative_zxr_unbind_playback(chip);
		if (chip->zxr_reneg_runtime == substream->runtime)
			chip->zxr_reneg_runtime = NULL;
		WRITE_ONCE(chip->playback_substream, NULL);
		mutex_unlock(&chip->zxr_mutex);
		/* The worker can take zxr_mutex and still holds the old runtime. */
		cancel_delayed_work_sync(&chip->spk_follow_work);
	}
	return 0;
}

static bool zxr_stop_sd(struct creative_chip *chip, unsigned int base)
{
	u32 ctl;

	/* An unreadable descriptor must not be written back as a command. */
	ctl = readl(chip->hda_regs + base + AZX_REG_SD_CTL);
	if (ctl == U32_MAX)
		ctl = readl(chip->hda_regs + base + AZX_REG_SD_CTL);
	if (ctl == U32_MAX) {
		if (pci_dev_is_disconnected(chip->pci))
			return true;
		creative_ae9_dma_fault(chip);
		return false;
	}
	if (!(ctl & SD_CTL_DMA_START))
		return true;
	ae9_sd_clear_run(chip, base, ctl);
	if (!ae9_sd_wait_stopped(chip, base, "after ZxR PCM stop")) {
		creative_ae9_dma_fault(chip);
		return false;
	}
	ctl = readl(chip->hda_regs + base + AZX_REG_SD_CTL);
	if (ctl != U32_MAX && !(ctl & SD_CTL_DMA_START))
		return true;
	creative_ae9_dma_fault(chip);
	return false;
}

int creative_zxr_stop_playback(struct creative_chip *chip, bool reprepare)
{
	struct snd_pcm_substream *substream = READ_ONCE(chip->playback_substream);
	struct snd_pcm_runtime *runtime;

	lockdep_assert_held(&chip->zxr_mutex);
	/* The caller has blocked START. ALSA may already be in XRUN. */
	if (reprepare && substream) {
		snd_pcm_stream_lock_irq(substream);
		/* PREPARED streams also need a new binding after a DAC change. */
		runtime = substream->runtime;
		if (runtime && (snd_pcm_running(substream) ||
				runtime->state == SNDRV_PCM_STATE_PREPARED))
			snd_pcm_stop(substream, SNDRV_PCM_STATE_XRUN);
		snd_pcm_stream_unlock_irq(substream);
	} else if (substream) {
		snd_pcm_stop_xrun(substream);
	}
	if (reprepare)
		zxr_pcm_format(chip, ZXR_PCM_PLAYBACK, 0);
	if (creative_ae9_dead(chip))
		return -ENODEV;
	if (!zxr_stop_sd(chip, chip->playback_stream_base)) {
		dev_warn_ratelimited(chip->dev, "ZxR: PCM stop failed at base %#x\n",
				     chip->playback_stream_base);
		return creative_ae9_gone(chip, "ZxR playback stop") ? -ENODEV : -EIO;
	}
	return creative_ae9_dead(chip) ? -ENODEV : 0;
}

static int zxr_adc_verb(struct creative_chip *chip, enum zxr_pcm_path path,
			u16 verb, u16 value)
{
	u8 nid = path == ZXR_PCM_MIC ? ZXR_CAPTURE_NID : ZXR_WUH_ADC;
	u32 reply;
	int err;

	err = creative_ae9_corb_send_verb_sync(chip,
			creative_ae9_verb(1, nid, verb, value), &reply);
	return err ?: (reply == U32_MAX ? -EIO : 0);
}

static int zxr_pcm_fence(struct creative_chip *chip, unsigned int base)
{
	if (chip->zxr_in_reset || pci_dev_is_disconnected(chip->pci))
		return 0;
	if (chip->pci->current_state != PCI_D0) {
		creative_ae9_dma_fault(chip);
		return -ETIMEDOUT;
	}
	if (zxr_stop_sd(chip, base))
		return 0;
	creative_ae9_dma_fault(chip);
	creative_ae9_dma_contain(chip);
	dev_err(chip->dev, "ZxR: SD %#x did not stop; attempting controller reset\n",
		base);
	/* A confirmed controller reset fences all stream descriptors. */
	return creative_zxr_hold_reset(chip) ? -ETIMEDOUT : -EIO;
}

/* The DBpro slots and What U Hear store their rings in xcap. */
static void zxr_retain_xcap_bdl(struct ae9_xcap_state *st,
				struct ae9_retained_dma *held)
{
	held->bdl = st->bdl_raw;
	held->addr = st->bdl_dma;
	held->size = st->bdl_size;
	st->bdl_raw = NULL;
	st->bdl = NULL;
}

/* Keep both allocations across close and snd_card_free until reset or
 * PCI disconnect confirms DMA cannot resume on this descriptor.
 */
static void zxr_retain_dma(struct creative_chip *chip, struct snd_pcm_substream *s,
			   enum zxr_pcm_path path)
{
	unsigned int base = zxr_pcm_base(chip, path);
	struct ae9_retained_dma *held = &chip->dma_owner->retained[(base - 0x80) / 0x20];

	if (path == ZXR_PCM_OPTICAL) {
		held->bdl = chip->opt_bdl_raw;
		held->addr = chip->opt_bdl_dma;
		held->size = chip->opt_bdl_size;
		chip->opt_bdl_raw = NULL;
		chip->opt_bdl = NULL;
	} else if (path == ZXR_PCM_PLAYBACK) {
		held->bdl = chip->playback_bdl_raw;
		held->addr = chip->playback_bdl_dma;
		held->size = chip->playback_bdl_size;
		chip->playback_bdl_raw = NULL;
		chip->playback_bdl = NULL;
	} else if (path == ZXR_PCM_MIC) {
		held->bdl = chip->cap_bdl_raw;
		held->addr = chip->cap_bdl_dma;
		held->size = chip->cap_bdl_size;
		chip->cap_bdl_raw = NULL;
		chip->cap_bdl = NULL;
	} else {
		zxr_retain_xcap_bdl(&chip->xcap[AE9_XCAP_WUH], held);
	}
	ae9_retain_audio(s, held);
	atomic_inc(&chip->bdl_leaks);
	creative_ae9_health_notify(chip);
	dev_err(chip->dev, "ZxR: retaining PCM %u DMA buffers until controller reset\n",
		s->pcm->device);
}

static void zxr_pcm_free_bdl(struct creative_chip *chip, enum zxr_pcm_path path)
{
	if (path == ZXR_PCM_OPTICAL) {
		if (chip->opt_bdl_raw)
			dma_free_coherent(chip->dev, chip->opt_bdl_size,
					  chip->opt_bdl_raw, chip->opt_bdl_dma);
		chip->opt_bdl_raw = NULL;
		chip->opt_bdl = NULL;
	} else if (path == ZXR_PCM_WUH) {
		struct ae9_xcap_state *st = &chip->xcap[AE9_XCAP_WUH];

		if (st->bdl_raw)
			dma_free_coherent(chip->dev, st->bdl_size, st->bdl_raw, st->bdl_dma);
		st->bdl_raw = NULL;
		st->bdl = NULL;
	} else if (path == ZXR_PCM_MIC) {
		if (chip->cap_bdl_raw)
			dma_free_coherent(chip->dev, chip->cap_bdl_size,
					  chip->cap_bdl_raw, chip->cap_bdl_dma);
		chip->cap_bdl_raw = NULL;
		chip->cap_bdl = NULL;
	} else if (chip->playback_bdl_raw) {
		dma_free_coherent(chip->dev, chip->playback_bdl_size,
				  chip->playback_bdl_raw, chip->playback_bdl_dma);
		chip->playback_bdl_raw = NULL;
		chip->playback_bdl = NULL;
	}
}

static __le32 *zxr_pcm_bdl(struct creative_chip *chip, enum zxr_pcm_path path,
			    dma_addr_t *dma)
{
	if (path == ZXR_PCM_OPTICAL) {
		*dma = ALIGN(chip->opt_bdl_dma, 128);
		return chip->opt_bdl;
	}
	if (path == ZXR_PCM_WUH) {
		*dma = ALIGN(chip->xcap[AE9_XCAP_WUH].bdl_dma, 128);
		return chip->xcap[AE9_XCAP_WUH].bdl;
	}
	if (path == ZXR_PCM_MIC) {
		*dma = ALIGN(chip->cap_bdl_dma, 128);
		return chip->cap_bdl;
	}
	*dma = chip->playback_bdl_dma;
	return chip->playback_bdl;
}

static int zxr_pcm_hw_params(struct snd_pcm_substream *substream,
			     struct snd_pcm_hw_params *params)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	enum zxr_pcm_path path = zxr_pcm_path(substream);
	unsigned int base = zxr_pcm_base(chip, path);
	unsigned int period = params_period_bytes(params);
	unsigned int periods = params_periods(params);
	unsigned int bytes = params_buffer_bytes(params);
	int err;

	if (path == ZXR_PCM_PLAYBACK)
		cancel_delayed_work_sync(&chip->spk_follow_work);
	mutex_lock(&chip->zxr_mutex);
	zxr_pcm_format(chip, path, 0);
	err = zxr_card_ready(chip);
	if (!err && (!period || !periods || period < ZXR_PERIOD_BYTES_MIN))
		err = -EINVAL;
	if (!err && bytes != period * periods)
		err = -EINVAL;
	if (!err && path == ZXR_PCM_OPTICAL && !zxr_optical_available(chip))
		err = -ENODEV;
	if (!err && chip->dma_owner->retained[(base - 0x80) / 0x20].bdl)
		err = -EBUSY;
	/* PCM 0 must remain probeable at 5.1 while Direct is selected.
	 * The Direct endpoint itself supports only stereo.
	 */
	if (!err && path == ZXR_PCM_PLAYBACK &&
	    substream->pcm->device == ZXR_DIRECT_PCM && params_channels(params) != 2)
		err = -EINVAL;

	err = err ?: zxr_pcm_fence(chip, base);
	if (err)
		goto out;
	/* Allocate a padded ring for Direct and optical. Their common
	 * hw_params helpers then set the negotiated logical byte size.
	 */
	if (path == ZXR_PCM_OPTICAL ||
	    (path == ZXR_PCM_PLAYBACK && substream->pcm->device == ZXR_DIRECT_PCM)) {
		err = snd_pcm_lib_malloc_pages(substream,
					       ae9_dma_size(chip, params_buffer_bytes(params)));
		if (err < 0)
			goto out;
	}
	if (path == ZXR_PCM_OPTICAL) {
		zxr_pcm_free_bdl(chip, path);
		err = creative_ae9_opt_hw_params(substream, params);
	} else if (path == ZXR_PCM_WUH) {
		err = creative_ae9_xcap_hw_params(substream, params);
	} else if (path == ZXR_PCM_MIC) {
		err = creative_ae9_cap_hw_params(substream, params);
	} else {
		err = creative_ae9_pcm_hw_params(substream, params);
	}
	if (!err && (!IS_ALIGNED(runtime->dma_addr, ZXR_BDL_ENTRY_BYTES) ||
		     runtime->dma_buffer_p->bytes <
		     ae9_dma_size(chip, params_buffer_bytes(params)))) {
		zxr_pcm_free_bdl(chip, path);
		snd_pcm_lib_free_pages(substream);
		err = -ENOMEM;
	}
	/* A completed hw_params replaced the stale Direct configuration. */
	if (!err && chip->zxr_reneg_runtime == runtime)
		chip->zxr_reneg_runtime = NULL;
out:
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

/* Analog PCM changes must update the optional idle optical converter,
 * without rebinding an independent optical stream. A missing DBpro is
 * never a requirement for analog playback. Caller holds zxr_mutex.
 */
static void zxr_mirror_refresh(struct creative_chip *chip)
{
	int err = 0;

	if (!chip->zxr_optical_pcm || chip->opt_format || zxr_card_ready(chip))
		return;
	if (!chip->spdif_mirror && !chip->spdif_out_sent)
		return;
	if (!READ_ONCE(chip->zxr_optical_ready) ||
	    READ_ONCE(chip->zxr_dbpro_unresponsive)) {
		if (!chip->spdif_out || !chip->spdif_mirror ||
		    !zxr_mirror_format_valid(chip->pb_format))
			return;
		err = zxr_optical_setup(chip);
	}
	if (!err) {
		mutex_lock(&chip->spdif_mutex);
		err = ae9_spdif_out_apply_locked(chip);
		if (err)
			zxr_optical_error_locked(chip, err);
		mutex_unlock(&chip->spdif_mutex);
	}
	if (err)
		dev_warn_ratelimited(chip->dev, "ZxR: optical mirror unavailable (%d)\n", err);
}

/* The trigger runs under the ALSA stream lock. Once DMA is fenced, use
 * the sleepable cleanup path to blank the output before changing mode.
 */
static int zxr_optical_idle(struct creative_chip *chip)
{
	int err;

	lockdep_assert_held(&chip->zxr_mutex);
	mutex_lock(&chip->spdif_mutex);
	err = zxr_optical_clear_locked(chip);
	if (err)
		chip->zxr_optical_retry_blocked = true;
	mutex_unlock(&chip->spdif_mutex);
	return err;
}

static int zxr_pcm_hw_free(struct snd_pcm_substream *substream)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	enum zxr_pcm_path path = zxr_pcm_path(substream);
	unsigned int base = zxr_pcm_base(chip, path);
	dma_addr_t bdl_dma;
	int err = 0;

	if (path == ZXR_PCM_PLAYBACK)
		cancel_delayed_work_sync(&chip->spk_follow_work);
	mutex_lock(&chip->zxr_mutex);
	zxr_pcm_format(chip, path, 0);
	if (zxr_pcm_bdl(chip, path, &bdl_dma)) {
		err = zxr_pcm_fence(chip, base);
		if (err == -ETIMEDOUT)
			zxr_retain_dma(chip, substream, path);
		else
			zxr_pcm_free_bdl(chip, path);
		if (!err && substream->stream == SNDRV_PCM_STREAM_CAPTURE &&
		    !zxr_pcm_ready(chip, path) &&
		    (path != ZXR_PCM_MIC || !chip->zxr_mic_needs_setup))
			err = zxr_adc_verb(chip, path, AC_VERB_SET_CHANNEL_STREAMID, 0);
	}
	if (path == ZXR_PCM_OPTICAL && !err && chip->zxr_optical_nonaudio &&
	    !zxr_pcm_ready(chip, path)) {
		err = zxr_optical_idle(chip);
		if (!err && chip->spdif_mirror)
			zxr_mirror_refresh(chip);
	} else if (path == ZXR_PCM_OPTICAL) {
		mutex_lock(&chip->spdif_mutex);
		chip->zxr_optical_nonaudio = false;
		if (!err && !zxr_pcm_ready(chip, path)) {
			err = ae9_spdif_out_apply_locked(chip);
			if (err)
				zxr_optical_error_locked(chip, err);
		}
		mutex_unlock(&chip->spdif_mutex);
	}
	if (!err && path == ZXR_PCM_PLAYBACK && !zxr_pcm_ready(chip, path)) {
		err = creative_zxr_unbind_playback(chip);
		zxr_mirror_refresh(chip);
	}
	/* hw_free tears down the configuration the Direct exit stopped. */
	if (chip->zxr_reneg_runtime == substream->runtime)
		chip->zxr_reneg_runtime = NULL;
	snd_pcm_lib_free_pages(substream);
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static bool zxr_playback_mode_matches(struct creative_chip *chip,
				       unsigned int device)
{
	return (device == ZXR_DIRECT_PCM) == (chip->zxr_output == ZXR_DIRECT);
}

static int zxr_pcm_prepare(struct snd_pcm_substream *substream)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	enum zxr_pcm_path path = zxr_pcm_path(substream);
	unsigned int base = zxr_pcm_base(chip, path);
	unsigned int tag = path == ZXR_PCM_MIC ? ZXR_CAPTURE_TAG :
			   chip->playback_stream_tag;
	unsigned int max_periods = ZXR_PERIODS_MAX;
	unsigned int bytes = snd_pcm_lib_buffer_bytes(substream);
	unsigned int period = snd_pcm_lib_period_bytes(substream);
	unsigned int frame = snd_pcm_format_physical_width(runtime->format) / 8 *
			     runtime->channels;
	u16 format = creative_ae9_stream_format(runtime->channels,
			runtime->format == SNDRV_PCM_FORMAT_S16_LE ? 16 : 24,
			runtime->rate);
	dma_addr_t bdl_dma;
	__le32 *bdl;
	ktime_t start;
	int entries, err;

	if (path == ZXR_PCM_PLAYBACK) {
		start = ktime_get();
		cancel_delayed_work_sync(&chip->spk_follow_work);
	}
	mutex_lock(&chip->zxr_mutex);
	zxr_pcm_format(chip, path, 0);
	err = zxr_card_ready(chip);
	if (err)
		goto out;
	if (path == ZXR_PCM_PLAYBACK) {
		/* A client that held a Direct stream across the DAC change
		 * must replace the old configuration, even on repeated prepare.
		 */
		if (chip->zxr_reneg_runtime == runtime) {
			err = -EINVAL;
			goto out;
		}
		/* ALSA's hw_params also calls prepare during profile probing.
		 * Leave the inactive endpoint unbound (pb_format remains 0).
		 * START requires a new prepare in the matching output mode.
		 */
		if (!zxr_playback_mode_matches(chip, substream->pcm->device))
			goto out;
		if (!chip->zxr_output_valid) {
			err = -EIO;
			goto out;
		}
		if (chip->zxr_output == ZXR_DIRECT && runtime->channels != 2) {
			err = -EINVAL;
			goto out;
		}
	}
	err = zxr_pcm_fence(chip, base);
	if (err)
		goto out;
	if (path == ZXR_PCM_OPTICAL) {
		if (chip->zxr_optical_nonaudio && !zxr_pcm_ready(chip, path)) {
			err = zxr_optical_idle(chip);
			if (err)
				goto out;
		}
		/* An explicit prepare permits one bounded recovery attempt. */
		chip->zxr_optical_retry_blocked = false;
		err = zxr_optical_setup(chip);
		if (err)
			goto out;
	}

	bdl = zxr_pcm_bdl(chip, path, &bdl_dma);
	if (!bdl || !frame || runtime->periods < 2 ||
	    runtime->periods > max_periods ||
	    period < ZXR_PERIOD_BYTES_MIN || period > ZXR_PERIOD_BYTES_MAX ||
	    period % frame || period % ZXR_PERIOD_BYTES_STEP ||
	    bytes != period * runtime->periods) {
		err = -EINVAL;
		goto out;
	}

	if (path == ZXR_PCM_OPTICAL)
		tag = CREATIVE_OPT_STREAM_TAG;
	else if (path == ZXR_PCM_WUH)
		tag = ae9_xcaps[AE9_XCAP_WUH].tag;
	if (path == ZXR_PCM_MIC) {
		err = creative_zxr_recover_capture(chip);
		if (err)
			goto out;
	}
	err = creative_ae9_stream_reset(chip, base);
	if (err < 0)
		goto out;
	entries = ae9_bdl_build(bdl, runtime->dma_addr, period, runtime->periods,
			      !runtime->no_period_wakeup);
	if (entries < 0) {
		err = entries;
		goto out;
	}
	if (path == ZXR_PCM_PLAYBACK || path == ZXR_PCM_OPTICAL)
		ae9_fifo_prepare(path == ZXR_PCM_PLAYBACK ? &chip->pb_fifo :
				 &chip->opt_fifo, format, frame, runtime->rate);
	/* Publish the BDL before handing its address to the controller. */
	wmb();
	creative_hda_writel(chip, base + AZX_REG_SD_CTL, tag << 20);
	creative_hda_writeb(chip, base + AZX_REG_SD_STS, SD_INT_MASK);
	creative_hda_writel(chip, base + AZX_REG_SD_CBL, bytes);
	creative_hda_writew(chip, base + AZX_REG_SD_LVI, entries - 1);
	creative_hda_writew(chip, base + AZX_REG_SD_FORMAT, format);
	creative_hda_writel(chip, base + AZX_REG_SD_BDLPL, lower_32_bits(bdl_dma));
	creative_hda_writel(chip, base + AZX_REG_SD_BDLPU, upper_32_bits(bdl_dma));
	if (path == ZXR_PCM_OPTICAL) {
		mutex_lock(&chip->spdif_mutex);
		chip->zxr_optical_nonaudio = substream->pcm->device == ZXR_PASSTHROUGH_PCM;
		zxr_pcm_format(chip, path, format);
		err = ae9_spdif_out_apply_locked(chip);
		if (err)
			zxr_optical_error_locked(chip, err);
		mutex_unlock(&chip->spdif_mutex);
	} else if (path == ZXR_PCM_PLAYBACK) {
		err = creative_zxr_bind_playback(chip, format, tag, runtime->rate);
	} else {
		if (path == ZXR_PCM_WUH)
			err = creative_zxr_prepare_wuh(chip);
		err = err ?: zxr_adc_verb(chip, path, AC_VERB_SET_STREAM_FORMAT, format);
		err = err ?: zxr_adc_verb(chip, path, AC_VERB_SET_CHANNEL_STREAMID,
					 tag << 4);
	}
	if (!err && path == ZXR_PCM_MIC) {
		err = creative_zxr_prepare_capture(chip, tag << 4);
		if (err && zxr_adc_verb(chip, path, AC_VERB_SET_CHANNEL_STREAMID, 0))
			dev_warn_ratelimited(chip->dev,
					     "ZxR: capture ADC detach failed\n");
	}
	if (err && path == ZXR_PCM_WUH &&
	    zxr_adc_verb(chip, path, AC_VERB_SET_CHANNEL_STREAMID, 0))
		dev_warn_ratelimited(chip->dev, "ZxR: What U Hear ADC detach failed\n");
	if (!err && path != ZXR_PCM_OPTICAL)
		zxr_pcm_format(chip, path, format);
	if (!err && path == ZXR_PCM_PLAYBACK) {
		zxr_mirror_refresh(chip);
		err = zxr_card_ready(chip);
	}
	/* Speaker Config follows a stream that is still playing 1.5 s later,
	 * as on the AE-9: PipeWire probes profiles at login, so a short-lived
	 * 6-channel open must not flip the DSP.
	 */
	if (!err && path == ZXR_PCM_PLAYBACK && chip->zxr_output != ZXR_DIRECT) {
		chip->spk_follow_ch = runtime->channels;
		mod_delayed_work(chip->wq, &chip->spk_follow_work,
				 msecs_to_jiffies(1500));
	}
	/* A successful prepare is no longer the stale Direct stream. */
	if (!err && chip->zxr_reneg_runtime == runtime)
		chip->zxr_reneg_runtime = NULL;
out:
	if (path == ZXR_PCM_PLAYBACK)
		dev_dbg(chip->dev,
			"ZxR: PCM %u PREPARE result %d, output %u, rate %u, channels %u, ALSA format %d, HDA format %#x, tag %u, configured %#x, %lld us\n",
			substream->pcm->device, err, chip->zxr_output,
			runtime->rate, runtime->channels, runtime->format, format,
			tag, chip->pb_format, ktime_us_delta(ktime_get(), start));
	mutex_unlock(&chip->zxr_mutex);
	return err;
}

static int zxr_pcm_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	enum zxr_pcm_path path = zxr_pcm_path(substream);
	unsigned int base = zxr_pcm_base(chip, path);
	u16 *configured = zxr_pcm_configured(chip, path);
	unsigned long flags;
	u16 format;
	int err;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		spin_lock_irqsave(&chip->zxr_start_lock, flags);
		err = zxr_pcm_ready(chip, path);
		format = READ_ONCE(*configured);
		if (!err) {
			if (format &&
			    (path != ZXR_PCM_PLAYBACK ||
			     (chip->zxr_output_valid &&
			      zxr_playback_mode_matches(chip, substream->pcm->device))) &&
			    (path != ZXR_PCM_MIC || chip->zxr_infx_valid)) {
				if (path == ZXR_PCM_MIC) {
					ae9_cap_pos_reset(&chip->cap_pos);
					chip->cap_pos.blank = AE9_CAP_BLANK_ON;
				} else if (path == ZXR_PCM_WUH) {
					struct ae9_cap_pos *cp = &chip->xcap[AE9_XCAP_WUH].pos;

					ae9_cap_pos_reset(cp);
					cp->blank = AE9_CAP_BLANK_ON;
				}
				err = creative_ae9_stream_start(chip, base);
				if (!err && (path == ZXR_PCM_PLAYBACK || path == ZXR_PCM_OPTICAL))
					ae9_fifo_start(chip, path == ZXR_PCM_PLAYBACK ?
						       &chip->pb_fifo : &chip->opt_fifo, base);
			} else {
				err = -EPIPE;
			}
		}
		spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
		if (path == ZXR_PCM_PLAYBACK)
			dev_dbg(chip->dev,
				"ZxR: PCM %u START result %d, configured %#x\n",
				substream->pcm->device, err, format);
		return err;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		if (!READ_ONCE(chip->suspended) && !pci_dev_is_disconnected(chip->pci) &&
		    !zxr_stop_sd(chip, base)) {
			dev_warn_ratelimited(chip->dev, "ZxR: SD %#x STOP unconfirmed\n", base);
			return -EIO;
		}
		if (path == ZXR_PCM_OPTICAL)
			dev_dbg(chip->dev, "ZxR: optical PCM %u STOP cmd %d\n",
				substream->pcm->device, cmd);
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t zxr_pcm_pointer(struct snd_pcm_substream *substream)
{
	struct creative_chip *chip = snd_pcm_substream_chip(substream);
	unsigned int base = zxr_pcm_base(chip, zxr_pcm_path(substream));
	unsigned int pos;

	if (creative_ae9_dead(chip))
		return SNDRV_PCM_POS_XRUN;
	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE) {
		struct ae9_cap_pos *cp = &chip->xcap[AE9_XCAP_WUH].pos;

		if (zxr_pcm_path(substream) == ZXR_PCM_MIC)
			return creative_ae9_cap_pointer(substream);
		pos = ae9_cap_pos(cp, substream->runtime,
				  readl(chip->hda_regs + base + AZX_REG_SD_LPIB));
		ae9_cap_blank(cp, substream->runtime, pos);
		return pos;
	}
	pos = creative_hda_readl(chip, base + AZX_REG_SD_LPIB);
	if (pos >= snd_pcm_lib_buffer_bytes(substream))
		return 0;
	return bytes_to_frames(substream->runtime, pos);
}

static const struct snd_pcm_ops zxr_pcm_ops = {
	.open = zxr_pcm_open,
	.close = zxr_pcm_close,
	.hw_params = zxr_pcm_hw_params,
	.hw_free = zxr_pcm_hw_free,
	.prepare = zxr_pcm_prepare,
	.trigger = zxr_pcm_trigger,
	.pointer = zxr_pcm_pointer,
};

static void zxr_wuh_pcm_free(struct snd_pcm *pcm)
{
	struct creative_chip *chip = pcm->private_data;

	WRITE_ONCE(chip->zxr_wuh_pcm, NULL);
	creative_ae9_xcap_pcm_free(pcm);
}

static void zxr_wuh_pcm_init(struct creative_chip *chip)
{
	size_t buffer = ae9_dma_size(chip, ZXR_CAP_BUFFER_BYTES_MAX);
	struct snd_pcm *pcm;
	int err;

	/* The first output descriptor follows all HDA input descriptors. */
	if (chip->playback_stream_base <= ae9_xcaps[AE9_XCAP_WUH].base) {
		dev_warn(chip->dev, "ZxR: no input descriptor for What U Hear\n");
		return;
	}
	err = snd_pcm_new(chip->card, "ZxR What U Hear", AE9_XCAP_WUH + 1, 0, 1, &pcm);
	if (err) {
		dev_warn(chip->dev, "ZxR: What U Hear PCM unavailable (%d)\n", err);
		return;
	}
	strscpy(pcm->name, "ZxR What U Hear", sizeof(pcm->name));
	pcm->private_data = chip;
	pcm->private_free = zxr_wuh_pcm_free;
	ae9_pcm_track(chip, pcm);
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_CAPTURE, &zxr_pcm_ops);
	err = snd_pcm_add_chmap_ctls(pcm, SNDRV_PCM_STREAM_CAPTURE,
				     zxr_chmaps, 6, 0, NULL);
	if (err < 0)
		dev_warn(chip->dev,
			 "ZxR: What U Hear channel map unavailable (%d)\n",
			 err);
	snd_pcm_lib_preallocate_pages_for_all(pcm, SNDRV_DMA_TYPE_DEV, chip->dev,
					     buffer, buffer);
	WRITE_ONCE(chip->zxr_wuh_pcm, pcm);
	dev_info(chip->dev, "ZxR: PCM 2 is What U Hear (48 kHz stereo or 5.1)\n");
}

static bool zxr_optical_available(struct creative_chip *chip)
{
	u16 gcap;
	unsigned int inputs, outputs;

	if (!(chip->codec_ok_mask & BIT(AE9_SPDIF_CAD)))
		return false;
	gcap = creative_hda_readw(chip, AZX_REG_GCAP);
	inputs = FIELD_GET(AZX_GCAP_ISS, gcap);
	outputs = FIELD_GET(AZX_GCAP_OSS, gcap);
	/* Reserve the first two outputs for analog and controller transfers. */
	return gcap != U16_MAX && inputs + 2 <= CREATIVE_OPT_STREAM_IDX &&
	       inputs + outputs > CREATIVE_OPT_STREAM_IDX;
}

/*
 * The DBpro input converters (codec 2 ADC 0x09 / pin 0x0e for TOSLINK, ADC
 * 0x08 / pin 0x11 for the RCA jacks) each need one HDA input descriptor.
 * The first is free at 0xa0; the second is 0xe0 and is only usable when the
 * controller reports four input descriptors (otherwise it is the first
 * playback descriptor).
 *
 * When the DBpro was detected at probe, capture prepare can wake it
 * again after sleep or after a recovered transport failure.
 */
static bool zxr_dbpro_input_available(struct creative_chip *chip,
				      unsigned int slot)
{
	unsigned int idx = slot == ZXR_XCAP_OPTICAL_IN ? 1 : 3;
	unsigned int base = CREATIVE_CAP_STREAM_BASE + 0x20 * idx;

	return base < chip->playback_stream_base;
}

static void zxr_dbpro_capture_init(struct creative_chip *chip)
{
	/*
	 * Register the DBpro capture PCMs only when the board was present at
	 * probe (STATESTS bit 2; a merely asleep DBpro still sets it). Without
	 * it, WirePlumber probing the profiles would open PCM 3/6, hit the
	 * -ENODEV prepare, and then send the hw_free verbs to the absent codec
	 * (two ~100 ms timeouts per close, enough to mark the card hung).
	 */
	if (!(chip->codec_mask & BIT(ZXR_DBPRO_CAD))) {
		dev_info(chip->dev,
			 "ZxR: DBpro not present at probe; PCM 3/6 not registered\n");
		return;
	}
	if (zxr_dbpro_input_available(chip, ZXR_XCAP_OPTICAL_IN) &&
	    !creative_ae9_xcap_new_device(chip, ZXR_XCAP_OPTICAL_IN,
					  ZXR_OPTICAL_IN_PCM))
		dev_info(chip->dev,
			 "ZxR: PCM 3 is DBpro optical in (48 kHz stereo)\n");
	if (zxr_dbpro_input_available(chip, ZXR_XCAP_LINE_IN) &&
	    !creative_ae9_xcap_new_device(chip, ZXR_XCAP_LINE_IN,
					  ZXR_LINE_IN_PCM))
		dev_info(chip->dev,
			 "ZxR: PCM 6 is DBpro RCA line in (48 kHz stereo)\n");
	else if (!zxr_dbpro_input_available(chip, ZXR_XCAP_LINE_IN))
		dev_info(chip->dev,
			 "ZxR: no free input descriptor for DBpro line in\n");
}

static void zxr_optical_pcm_init(struct creative_chip *chip, size_t buffer)
{
	struct snd_pcm *pcm;
	int err;

	if (!zxr_optical_available(chip))
		return;
	err = snd_pcm_new(chip->card, "Sound Blaster ZxR DBpro Optical Out", ZXR_OPTICAL_PCM,
			  1, 0, &pcm);
	if (!err) {
		err = creative_ae9_opt_iec958_new(chip, pcm->device);
		if (err)
			snd_device_free(chip->card, pcm);
	}
	if (err) {
		dev_warn(chip->dev, "ZxR: optical PCM unavailable (%d)\n", err);
		return;
	}
	strscpy(pcm->name, "Sound Blaster ZxR DBpro Optical Out", sizeof(pcm->name));
	pcm->private_data = chip;
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &zxr_pcm_ops);
	snd_pcm_lib_preallocate_pages_for_all(pcm, SNDRV_DMA_TYPE_DEV,
					      chip->dev, buffer, buffer);
	ae9_pcm_track(chip, pcm);
	chip->zxr_optical_pcm = true;

	err = creative_zxr_spdif_add_controls(chip);
	if (err)
		dev_warn(chip->dev, "ZxR: optical controls not added (%d)\n", err);

	err = snd_pcm_new(chip->card, "Sound Blaster ZxR DBpro Optical Passthrough", ZXR_PASSTHROUGH_PCM,
			  1, 0, &pcm);
	if (err) {
		dev_warn(chip->dev, "ZxR: optical passthrough PCM unavailable (%d)\n", err);
		return;
	}
	strscpy(pcm->name, "Sound Blaster ZxR DBpro Optical Passthrough", sizeof(pcm->name));
	pcm->private_data = chip;
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &zxr_pcm_ops);
	snd_pcm_lib_preallocate_pages_for_all(pcm, SNDRV_DMA_TYPE_DEV,
					      chip->dev, 0, buffer);
	ae9_pcm_track(chip, pcm);
}

int creative_zxr_pcm_init(struct creative_chip *chip)
{
	size_t buffer = ae9_dma_size(chip, CREATIVE_PCM_BUF_MAX);
	struct snd_pcm *pcm;
	int err;

	err = snd_pcm_new(chip->card, "ZxR ACM", 0, 1, 1, &pcm);
	if (err)
		return err;
	strscpy(pcm->name, "ZxR ACM", sizeof(pcm->name));
	pcm->private_data = chip;
	pcm->private_free = creative_ae9_pcm_free;
	ae9_pcm_track(chip, pcm);
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &zxr_pcm_ops);
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_CAPTURE, &zxr_pcm_ops);
	snd_pcm_lib_preallocate_pages_for_all(pcm, SNDRV_DMA_TYPE_DEV, chip->dev,
					     buffer, buffer);
	err = snd_pcm_add_chmap_ctls(pcm, SNDRV_PCM_STREAM_PLAYBACK,
				     zxr_chmaps, 6, 0, NULL);
	if (err < 0)
		dev_warn(chip->dev, "ZxR: playback channel map unavailable (%d)\n",
			 err);
	chip->pcm = pcm;
	err = snd_pcm_new(chip->card, "ZxR Direct Stereo", ZXR_DIRECT_PCM, 1, 0,
			  &pcm);
	if (err)
		return err;
	strscpy(pcm->name, "ZxR Direct Stereo", sizeof(pcm->name));
	pcm->private_data = chip;
	ae9_pcm_track(chip, pcm);
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &zxr_pcm_ops);
	snd_pcm_lib_preallocate_pages_for_all(pcm, SNDRV_DMA_TYPE_DEV, chip->dev,
					     0, buffer);
	zxr_wuh_pcm_init(chip);
	zxr_optical_pcm_init(chip, buffer);
	zxr_dbpro_capture_init(chip);
	return 0;
}

static int zxr_optical_clear_locked(struct creative_chip *chip)
{
	int pin_err, detach_err, mode_err;
	u8 mode = AE9_SPDIF_DIG1_PCM;

	lockdep_assert_held(&chip->zxr_mutex);
	lockdep_assert_held(&chip->spdif_mutex);
	/* Never advertise the tail of an encoded stream as PCM. Leave
	 * DigEn clear until the next setup establishes a fresh binding.
	 */
	if (chip->zxr_optical_nonaudio)
		mode = (AE9_SPDIF_DIG1_PCM | AE9_SPDIF_DIG1_NONAUDIO) & ~1;
	WRITE_ONCE(chip->zxr_optical_ready, false);
	zxr_pcm_format(chip, ZXR_PCM_OPTICAL, 0);
	chip->zxr_optical_nonaudio = false;
	chip->spdif_out_sent = 0;
	WRITE_ONCE(chip->zxr_spdif_sent_valid, false);
	if (!chip->zxr_optical_touched)
		return 0;
	if (!chip->corb_buf || READ_ONCE(chip->zxr_dbpro_unresponsive) ||
	    !(chip->codec_ok_mask & BIT(AE9_SPDIF_CAD)) ||
	    pci_dev_is_disconnected(chip->pci) || creative_ae9_dead(chip))
		return -ENODEV;

	/* A command can take effect even if its response was lost. */
	pin_err = ae9_spdif_verb(chip, ZXR_OPTICAL_PIN, AC_VERB_SET_PIN_WIDGET_CONTROL, 0);
	detach_err = ae9_spdif_verb(chip, AE9_SPDIF_OUT_NID, AC_VERB_SET_CHANNEL_STREAMID, 0);
	mode_err = ae9_spdif_out_verb(chip, AC_VERB_SET_DIGI_CONVERT_1, mode);
	dev_dbg(chip->dev, "ZxR: optical clear pin %d detach %d mode %#x result %d\n",
		pin_err, detach_err, mode, mode_err);
	if (!pin_err && !detach_err && !mode_err)
		chip->zxr_optical_touched = false;
	return pin_err ?: detach_err ?: mode_err;
}

static void zxr_optical_error_locked(struct creative_chip *chip, int err)
{
	int cleanup = zxr_optical_clear_locked(chip);

	/* Do not turn repeated DBpro transport errors into a card-wide hang. */
	chip->zxr_optical_retry_blocked = true;
	dev_warn_ratelimited(chip->dev, "ZxR: DBpro transport error (%d), cleanup %d\n",
			     err, cleanup);
}

static int zxr_optical_setup(struct creative_chip *chip)
{
	bool stayed_asleep = false;
	ktime_t deadline;
	int err;
	unsigned long flags;
	u32 generation;

	lockdep_assert_held(&chip->zxr_mutex);
	if (READ_ONCE(chip->zxr_optical_ready) &&
	    !READ_ONCE(chip->zxr_dbpro_unresponsive))
		return 0;
	WRITE_ONCE(chip->zxr_optical_ready, false);
	if (chip->zxr_optical_retry_blocked)
		return -EIO;
	if (!zxr_optical_available(chip))
		return -ENODEV;
	err = creative_zxr_dbpro_ready(chip);
	if (err)
		return err;
	generation = READ_ONCE(chip->zxr_dbpro_generation);
	mutex_lock(&chip->spdif_mutex);
	/* Share one D0 polling budget across the function group and widgets. */
	deadline = ktime_add_ms(ktime_get(), 2000);
	/* Widgets cannot enter D0 while their audio function group sleeps. */
	err = creative_zxr_wake_dbpro_node(chip, 0x01, deadline, &stayed_asleep);
	if (!err)
		chip->zxr_optical_touched = true;
	err = err ?: ae9_spdif_out_verb(chip, AC_VERB_SET_DIGI_CONVERT_3, 0x80);
	err = err ?: creative_zxr_wake_dbpro_node(chip, AE9_SPDIF_OUT_NID,
						deadline, &stayed_asleep);
	err = err ?: creative_zxr_wake_dbpro_node(chip, ZXR_OPTICAL_PIN,
						 deadline, &stayed_asleep);
	err = err ?: ae9_spdif_verb(chip, AE9_SPDIF_OUT_NID,
				   AC_VERB_SET_CHANNEL_STREAMID, 0);
	err = err ?: ae9_spdif_out_verb(chip, AC_VERB_SET_DIGI_CONVERT_1, 0x10);
	err = err ?: ae9_spdif_out_verb(chip, AC_VERB_SET_STREAM_FORMAT >> 8,
				       0x0010);
	err = err ?: ae9_spdif_out_verb(chip, AC_VERB_SET_DIGI_CONVERT_1, 0x11);
	err = err ?: ae9_spdif_out_verb(chip, AC_VERB_SET_DIGI_CONVERT_1,
				       AE9_SPDIF_DIG1_PCM);
	err = err ?: ae9_spdif_verb(chip, AE9_SPDIF_OUT_NID,
				   AC_VERB_SET_DIGI_CONVERT_2, 0x12);
	err = err ?: ae9_spdif_verb(chip, AE9_SPDIF_OUT_NID,
				   AC_VERB_SET_CVT_CHAN_COUNT, 1);
	err = err ?: ae9_spdif_out_verb(chip, AC_VERB_SET_DIGI_CONVERT_3, 0x80);
	err = err ?: ae9_spdif_verb(chip, ZXR_OPTICAL_PIN,
				   AC_VERB_SET_PIN_WIDGET_CONTROL, AC_PINCTL_OUT_EN);
	spin_lock_irqsave(&chip->zxr_start_lock, flags);
	if (!err && (chip->zxr_dbpro_unresponsive ||
		     generation != chip->zxr_dbpro_generation))
		err = -ENODEV;
	if (!err) {
		WRITE_ONCE(chip->zxr_spdif_sent_valid, false);
		WRITE_ONCE(chip->zxr_optical_ready, true);
	}
	spin_unlock_irqrestore(&chip->zxr_start_lock, flags);
	if (!err) {
		dev_info(chip->dev, "ZxR: DBpro optical path confirmed in D0\n");
	} else if (!stayed_asleep) {
		zxr_optical_error_locked(chip, err);
	} else {
		int cleanup = zxr_optical_clear_locked(chip);

		if (cleanup) {
			chip->zxr_optical_retry_blocked = true;
			dev_warn(chip->dev, "ZxR: DBpro cleanup incomplete (%d)\n", cleanup);
		}
	}
	mutex_unlock(&chip->spdif_mutex);
	return err;
}

void creative_zxr_optical_shutdown(struct creative_chip *chip)
{
	int err;

	mutex_lock(&chip->spdif_mutex);
	err = zxr_optical_clear_locked(chip);
	chip->zxr_optical_retry_blocked = false;
	mutex_unlock(&chip->spdif_mutex);
	if (err)
		dev_warn(chip->dev, "ZxR: DBpro shutdown incomplete (%d)\n", err);
}
