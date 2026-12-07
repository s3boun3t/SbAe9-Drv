// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Creative CA0132 board identification — generic for every supported card.
 *
 * One table for every Creative card the original driver knows about, taken
 * from the 2014/2020 ctHda.inf files, the in-tree ca0132 quirk table and
 * sbz_detect_quirk():
 *
 *   PCI 1102:0010  AE-7 (0x0081), AE-9 (0x0071), AE-9PE (0x0073)
 *   PCI 1102:0012  Z family and Recon3D (0x0010, 0x0013..0x0018,
 *                  0x0023..0x0025, 0x0027, 0x0028, 0x0033, 0xF012),
 *                  AE-5 (0x0051), AE-5 Plus (0x0191)
 *
 * The Z family is all one PCI ID; the board is decided by the codec
 * (HDAUDIO) subsystem ID, exactly like sbz_detect_quirk() in the in-tree
 * driver.  This file only classifies; the probe policy (AE-7 opt-out,
 * zxr= slot restriction, BAR checks) stays in creative_ae9_core.c.
 */

enum creative_board_kind {
	CREATIVE_BOARD_NONE,	/* not a Creative CA0132 device */
	CREATIVE_BOARD_AE9,	/* supported */
	CREATIVE_BOARD_AE7,	/* supported, experimental (ae7=1 default) */
	CREATIVE_BOARD_ZXR,	/* supported; codec confirms ZxR vs Z family */
	CREATIVE_BOARD_OTHER,	/* known Creative card, not implemented here */
	CREATIVE_BOARD_UNKNOWN,	/* Creative CA0132 but not in any table */
};

struct creative_board_ident {
	enum creative_board_kind kind;
	const char *name;
};

static const struct {
	u16 dev, subsys;
	const char *name;
	enum creative_board_kind kind;
} creative_pci_ids[] = {
	/* AE series: DEV_0010 on every card seen (DEV_0012 also listed by the
	 * INF for the AE-9/AE-7 but never observed). */
	{ 0x0010, 0x0071, "Sound Blaster AE-9", CREATIVE_BOARD_AE9 },
	{ 0x0012, 0x0071, "Sound Blaster AE-9", CREATIVE_BOARD_AE9 },
	{ 0x0010, 0x0073, "Sound Blaster AE-9PE", CREATIVE_BOARD_OTHER },
	{ 0x0010, 0x0081, "Sound Blaster AE-7", CREATIVE_BOARD_AE7 },
	{ 0x0012, 0x0081, "Sound Blaster AE-7", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0051, "Sound BlasterX AE-5", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0191, "Sound BlasterX AE-5 Plus", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0061, "Sound BlasterX AE-3", CREATIVE_BOARD_OTHER },

	/* 2014 Recon3D family. */
	{ 0x0012, 0x0013, "SB Recon3D PCIe", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0014, "SB Recon3D PCIe", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0015, "SB Recon3D PCIe", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0016, "SB Recon3D PCIe", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0017, "SB Recon3D PCIe", CREATIVE_BOARD_OTHER },
	{ 0x0012, 0x0018, "SB Recon3D PCIe", CREATIVE_BOARD_OTHER },

	/* Z family: the codec SSID picks Z / Zx / Z SE / ZxR. */
	{ 0x0012, 0x0010, "Sound Blaster Z", CREATIVE_BOARD_ZXR },
	{ 0x0012, 0x0023, "Sound Blaster Z", CREATIVE_BOARD_ZXR },
	{ 0x0012, 0x0024, "Sound Blaster Z", CREATIVE_BOARD_ZXR },
	{ 0x0012, 0x0025, "Sound Blaster Zx", CREATIVE_BOARD_ZXR },
	{ 0x0012, 0x0027, "Sound Blaster Z", CREATIVE_BOARD_ZXR },
	{ 0x0012, 0x0028, "Sound Blaster Z SE", CREATIVE_BOARD_ZXR },
	{ 0x0012, 0x0033, "Sound Blaster ZxR", CREATIVE_BOARD_ZXR },

	/* OEM board seen in the 2014 INF. */
	{ 0x0012, 0xF012, "Sound Blaster Z (OEM)", CREATIVE_BOARD_OTHER },
};

/* Codec (HDAUDIO FUNC_01) subsystem -> model. */
static const struct {
	u32 ssid;
	const char *name;
} creative_codec_names[] = {
	{ 0x11020010, "SB Recon3D PCIe" },
	{ 0x11020013, "SB Recon3D PCIe" },
	{ 0x11020014, "SB Recon3D PCIe" },
	{ 0x11020015, "SB Recon3D PCIe" },
	{ 0x11020016, "SB Recon3D PCIe" },
	{ 0x11020017, "SB Recon3D PCIe" },
	{ 0x11020018, "SB Recon3D PCIe" },
	{ 0x11020023, "Sound Blaster Z" },
	{ 0x11020024, "Sound Blaster Z" },
	{ 0x11020025, "Sound Blaster Zx" },
	{ 0x11020027, "Sound Blaster Z" },
	{ 0x11020028, "Sound Blaster Z SE" },
	{ 0x11020033, "Sound Blaster ZxR" },
	{ 0x1102003F, "Sound Blaster ZxR DBpro" },
};

static const char *creative_codec_name(u32 ssid)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(creative_codec_names); i++)
		if (creative_codec_names[i].ssid == ssid)
			return creative_codec_names[i].name;
	return NULL;
}

static struct creative_board_ident creative_board_identify(const struct pci_dev *pdev)
{
	static const struct creative_board_ident unknown = {
		CREATIVE_BOARD_UNKNOWN, "Unknown Creative CA0132 board"
	};
	unsigned int i;

	if (pdev->vendor != PCI_VENDOR_ID_CREATIVE)
		return (struct creative_board_ident){ CREATIVE_BOARD_NONE, "not a Creative device" };

	for (i = 0; i < ARRAY_SIZE(creative_pci_ids); i++) {
		if (creative_pci_ids[i].dev != pdev->device ||
		    creative_pci_ids[i].subsys != pdev->subsystem_device)
			continue;
		return (struct creative_board_ident){
			creative_pci_ids[i].kind, creative_pci_ids[i].name
		};
	}

	if (pdev->device == DEVICE_AE7_AE9 || pdev->device == DEVICE_Z_AE5)
		return unknown;
	return (struct creative_board_ident){ CREATIVE_BOARD_NONE, "not a Creative CA0132 sound card" };
}
