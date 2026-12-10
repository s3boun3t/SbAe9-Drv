// SPDX-License-Identifier: GPL-2.0-or-later
// ZxR firmware policy. Included by creative_ae9_dsp.c for its FLS engine.

#define ZXR_FIRMWARE		"ctefx.bin"
#define ZXR_DSP_READY_ADDR	0x40004

/*
 * Opt-in experiment (default 0): load the firmware pair the Windows ZxR
 * driver embeds in ctHda.sys instead of the linux-firmware ctefx.bin.
 *
 *  - main image   ctefx-win.bin          655436 B, sha256 90ba1de2...7287e86
 *  - row-1 overlay ctefx-win-overlay.bin  432 B, sha256 ecc0740b...712dfe1c
 *
 * The Windows ZxR driver uploads the main image (FLS row 0), then runs the
 * MASTERCONTROL 0x0c = 3/4/5 handshake with the 432-byte row-1 overlay in
 * between and 0x0b = row. It allocates/frees the overlay's DSP DMA channel
 * with MASTERCONTROL 0x0a. It does not send the AE-9 arm requests 0x3a/0x3b
 * and does not poll 0x3f3b4; that word is logged for information only.
 * See docs/zxr-v2/findings/11-firmware-selector.md sections 4 and 8.
 *
 * The current ctefx.bin path is used unchanged when this is 0, and also as
 * the fallback when the opt-in files or the handshake fail.
 */
static bool zxr_winfw;
module_param(zxr_winfw, bool, 0444);
MODULE_PARM_DESC(zxr_winfw,
		 "ZxR: load the Windows ctHda.sys main image + 432-byte overlay (experiment, default 0)");

/*
 * Windows boot/stream ABI on top of the image and handshake (only effective
 * with zxr_winfw=1): the 0x18b008 bit-3 hold pulse/clear, the post-load
 * defaults 0x96/0x3c = 0 and 0x31/0 = 0x40000000, and the forced
 * 0x96/0x3a = 0 output unmute without the AE-9 GET readback. Default 1 so
 * zxr_winfw=1 is the Windows behaviour; 0 reproduces the earlier
 * image+handshake-only experiment if an ABI step regresses.
 */
static bool zxr_winfw_abi = true;
module_param(zxr_winfw_abi, bool, 0444);
MODULE_PARM_DESC(zxr_winfw_abi,
		 "ZxR: with zxr_winfw=1, run the Windows 0x18b008 hold, post-load defaults and forced unmute (1 = Windows ABI, default; 0 = image and handshake only)");

bool creative_zxr_winfw_abi(const struct creative_chip *chip)
{
	return zxr_winfw && zxr_winfw_abi && chip->zxr_winfw_active;
}

#define ZXR_WIN_MAIN		"creative-zxr/ctefx-win.bin"
#define ZXR_WIN_OVERLAY		"creative-zxr/ctefx-win-overlay.bin"
#define ZXR_WIN_MAIN_SIZE	655436
#define ZXR_WIN_OVERLAY_SIZE	432
#define ZXR_WIN_ROW		1	/* the 432-byte overlay is FLS row 1 */
#define ZXR_WIN_OVERLAY_CHECK	0x3f3b4	/* informational only on the ZxR */

MODULE_FIRMWARE(ZXR_FIRMWARE);

/*
 * Start the main image: reset, clear the ready marker, transfer the FLS
 * image with the same engine the default path uses, then run the DSP.
 */
static int zxr_dsp_start_main(struct creative_chip *chip,
			      const struct firmware *fw)
{
	int err;

	err = dspio_send(chip, VENDOR_DSPIO_DSP_INIT, 0);
	if (err) {
		if (err > 0)
			err = -EIO;
		return err;
	}
	/* Partial commands and announcements belonged to the previous firmware. */
	chip->scp_rest_n = 0;
	chip->scp_unsol_done = atomic_read(&chip->scp_unsol);
	creative_dsp_chipio_addr_invalidate();
	err = creative_dsp_chipio_write(chip, ZXR_DSP_READY_ADDR, 0);
	if (err)
		return err;
	err = creative_dsp_prepare(chip);
	if (err)
		return err;
	err = dspxfr_image(chip, (const struct ae9_dsp_image_seg *)fw->data,
			   48000, DMA_TRANSFER_FRAME_SIZE_NWORDS);
	if (err)
		return err;
	if (READ_ONCE(chip->card_hung))
		return -EIO;
	return dsp_set_run_state(chip);
}

/* Poll 0x40004 == 1, the marker the current ZxR path also waits for. */
static int zxr_dsp_wait_ready(struct creative_chip *chip, u32 *marker)
{
	int read_err;

	*marker = 0;
	return read_poll_timeout(creative_dsp_chipio_read, read_err,
				 !read_err && *marker == 1, 20000, 2000000,
				 false, chip, ZXR_DSP_READY_ADDR, marker);
}

/* The unchanged default: ctefx.bin plus the 0x40004 ready marker. */
static int zxr_dsp_load_default(struct creative_chip *chip)
{
	const struct firmware *fw;
	u32 marker = 0;
	int err;

	/* The Windows ABI steps must never run against the default image. */
	chip->zxr_winfw_active = false;
	err = request_firmware_direct(&fw, ZXR_FIRMWARE, chip->dev);
	if (err)
		return dev_err_probe(chip->dev, err, "ZxR: %s unavailable\n",
				     ZXR_FIRMWARE);
	err = fls_image_check(chip, fw, ZXR_FIRMWARE);
	if (err)
		goto release;

	/* Linux ca0132: reset, transfer 8 words at 48 kHz, run the DSP.
	 * Require a fresh ready marker instead of the AE-series handshake.
	 */
	err = zxr_dsp_start_main(chip, fw);
	if (err)
		goto release;
	err = zxr_dsp_wait_ready(chip, &marker);
	if (!err)
		dev_info(chip->dev, "ZxR: DSP ready (%s, 0x40004 = 1)\n",
			 ZXR_FIRMWARE);
release:
	release_firmware(fw);
	if (err)
		dev_err(chip->dev, "ZxR: DSP initialisation failed (%d, marker %#x)\n",
			err, marker);
	return err;
}

/*
 * SET MASTERCONTROL 0x0c = state and wait for the DSP to report it.
 * Windows gives each state 2 s; dspio_scp() already waits up to 1 s for one
 * unanswered GET, so poll with a deadline instead of a fixed count.
 */
static int zxr_win_state(struct creative_chip *chip, u32 state)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(2000);
	u32 got = ~0U;
	int err;

	err = scp_set_u32(chip, MASTERCONTROL, 0x0c, state);
	if (err)
		return err;
	for (;;) {
		if (scp_get_u32(chip, MASTERCONTROL, 0x0c, &got) == 0 &&
		    got == state)
			break;
		if (time_after(jiffies, deadline))
			break;
		msleep(20);
	}
	dev_info(chip->dev,
		 "ZxR: Windows firmware: 0x0c=%u set ret=%d, DSP reports %#x%s\n",
		 state, err, got, got == state ? "" : " (NO MATCH)");
	return got == state ? 0 : -ETIMEDOUT;
}

/*
 * Transfer the 432-byte row-1 overlay with the FLS engine, using the DSP DMA
 * channel allocated with MASTERCONTROL 0x0a and freed afterwards, as the
 * Windows ZxR transfer engine does. No 0x3a/0x3b arm requests: Windows does
 * not send them for this board. 0x3f3b4 is logged, never used as a gate.
 */
static int zxr_win_overlay(struct creative_chip *chip,
			   const struct firmware *ovl)
{
	u32 chan = ~0U, chk = 0;
	int err, free_err;

	err = scp_get_u32(chip, MASTERCONTROL, 0x0a, &chan);
	if (err) {
		dev_warn(chip->dev,
			 "ZxR: Windows firmware: 0x0a DMA channel alloc failed (%d)\n",
			 err);
		return err;
	}
	if (chan >= DSPDMAC_DMA_CFG_CHANNEL_COUNT) {
		dev_warn(chip->dev,
			 "ZxR: Windows firmware: 0x0a DMA channel %#x out of range (%u channels); releasing it\n",
			 chan, DSPDMAC_DMA_CFG_CHANNEL_COUNT);
		/* Best effort: the DSP allocated this channel, so give it back
		 * even though the answer is unusable. If the release fails the
		 * DSP is already confused; the probe error is the real one.
		 */
		free_err = scp_set_u32(chip, MASTERCONTROL, 0x0a, chan);
		if (free_err)
			dev_warn(chip->dev,
				 "ZxR: Windows firmware: 0x0a channel %#x release failed (%d)\n",
				 chan, free_err);
		return -EIO;
	}
	dev_info(chip->dev, "ZxR: Windows firmware: overlay DMA channel %#x\n",
		 chan);
	err = dspxfr_image_chan(chip,
				(const struct ae9_dsp_image_seg *)ovl->data,
				48000, DMA_TRANSFER_FRAME_SIZE_NWORDS, chan);
	if (creative_dsp_chipio_read(chip, ZXR_WIN_OVERLAY_CHECK, &chk) == 0)
		dev_info(chip->dev,
			 "ZxR: Windows firmware: 0x%06x = %#010x (informational, not a gate)\n",
			 ZXR_WIN_OVERLAY_CHECK, chk);
	free_err = scp_set_u32(chip, MASTERCONTROL, 0x0a, chan);
	if (free_err)
		dev_warn(chip->dev,
			 "ZxR: Windows firmware: 0x0a channel %#x free failed (%d)\n",
			 chan, free_err);
	return err ? err : free_err;
}

/* 0x0c = 3 -> overlay -> 0x0b = row -> 0x0c = 4 -> 0x0c = 5. */
static int zxr_win_handshake(struct creative_chip *chip,
			     const struct firmware *ovl)
{
	int err;

	err = zxr_win_state(chip, 3);
	if (err)
		return err;
	err = zxr_win_overlay(chip, ovl);
	if (err)
		return err;
	err = scp_set_u32(chip, MASTERCONTROL, 0x0b, ZXR_WIN_ROW);
	dev_info(chip->dev, "ZxR: Windows firmware: 0x0b=%u ret=%d\n",
		 ZXR_WIN_ROW, err);
	if (err)
		return err;
	err = zxr_win_state(chip, 4);
	if (err)
		return err;
	return zxr_win_state(chip, 5);
}

/* Opt-in: the two files the Windows ZxR driver embeds, plus its handshake. */
static int zxr_dsp_load_win(struct creative_chip *chip)
{
	const struct firmware *fw = NULL, *ovl = NULL;
	u32 marker = 0;
	int err;

	err = request_firmware_direct(&fw, ZXR_WIN_MAIN, chip->dev);
	if (err) {
		dev_warn(chip->dev, "ZxR: Windows firmware: %s unavailable (%d)\n",
			 ZXR_WIN_MAIN, err);
		return err;
	}
	if (fw->size != ZXR_WIN_MAIN_SIZE) {
		dev_warn(chip->dev,
			 "ZxR: Windows firmware: %s is %zu bytes, expected %u\n",
			 ZXR_WIN_MAIN, fw->size, ZXR_WIN_MAIN_SIZE);
		err = -EINVAL;
		goto out;
	}
	err = fls_image_check(chip, fw, ZXR_WIN_MAIN);
	if (err)
		goto out;

	err = request_firmware_direct(&ovl, ZXR_WIN_OVERLAY, chip->dev);
	if (err) {
		dev_warn(chip->dev, "ZxR: Windows firmware: %s unavailable (%d)\n",
			 ZXR_WIN_OVERLAY, err);
		goto out;
	}
	if (ovl->size != ZXR_WIN_OVERLAY_SIZE) {
		dev_warn(chip->dev,
			 "ZxR: Windows firmware: %s is %zu bytes, expected %u\n",
			 ZXR_WIN_OVERLAY, ovl->size, ZXR_WIN_OVERLAY_SIZE);
		err = -EINVAL;
		goto out;
	}
	err = fls_image_check(chip, ovl, ZXR_WIN_OVERLAY);
	if (err)
		goto out;

	dev_info(chip->dev, "ZxR: Windows firmware experiment: loading %s (%zu B) + %s (%zu B)\n",
		 ZXR_WIN_MAIN, fw->size, ZXR_WIN_OVERLAY, ovl->size);

	err = zxr_dsp_start_main(chip, fw);
	if (err)
		goto out;
	/* Windows waits 250 ms after starting the DSP before 0x0c = 3. */
	msleep(250);
	err = zxr_win_handshake(chip, ovl);
	if (err) {
		dev_warn(chip->dev, "ZxR: Windows firmware: handshake failed (%d)\n",
			 err);
		goto out;
	}
	err = zxr_dsp_wait_ready(chip, &marker);
	if (!err) {
		chip->zxr_winfw_active = true;
		dev_info(chip->dev,
			 "ZxR: DSP ready (Windows %s + %s, 0x40004 = 1)\n",
			 ZXR_WIN_MAIN, ZXR_WIN_OVERLAY);
	}
out:
	release_firmware(ovl);
	release_firmware(fw);
	return err;
}

int creative_zxr_load_firmware(struct creative_chip *chip)
{
	int err;

	chip->zxr_winfw_active = false;
	if (!zxr_winfw)
		return zxr_dsp_load_default(chip);

	err = zxr_dsp_load_win(chip);
	if (!err)
		return 0;
	/*
	 * Fail closed: keep the working image unless the card is already in a
	 * state where another DMA transfer must not be attempted.
	 */
	if (READ_ONCE(chip->card_hung) || READ_ONCE(chip->card_gone)) {
		dev_err(chip->dev,
			"ZxR: Windows firmware experiment failed (%d) on an unavailable card; not falling back\n",
			err);
		return err;
	}
	dev_warn(chip->dev,
		 "ZxR: Windows firmware experiment failed (%d); falling back to %s\n",
		 err, ZXR_FIRMWARE);
	return zxr_dsp_load_default(chip);
}
