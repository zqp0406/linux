// SPDX-License-Identifier: GPL-2.0
/*
 * Driver for Huadi HD35074C30-H 3.5" 640x480 IPS panel,
 * based on the Sitronix ST7703 controller.
 *
 * Panel: HD35074C30-H (640x480, MIPI-DSI 4-lane, ST7703)
 *
 * Init sequence follows vendor file ST7703_BOE035I_4lane_V01.txt verbatim.
 * Timing from vendor RGB-output diagram (3.5寸/640X480.png):
 *   HSync=20, HBP=30, HFP=30, VSync=5, VBP=13, VFP=17, PCLK=22MHz -> 59.33Hz
 *
 * The driver flow mirrors the xbd599 panel in panel-sitronix-st7703.c:
 *   prepare()  -> power (VCI then IOVCC) -> reset -> read display id
 *                 -> init sequence -> 0x11 (SLPOUT) -> delay
 *   enable()   -> 0x29 (DISPON)
 *   disable()  -> 0x28 (DISPOFF) -> 0x10 (SLPIN)
 *   unprepare()-> reset + power off
 */

#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/media-bus-format.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <video/display_timing.h>
#include <video/mipi_display.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#define DRV_NAME "panel-hd-35-st7703"

/* Manufacturer specific commands sent via DSI */
#define ST7703_CMD_ALL_PIXEL_OFF 0x22
#define ST7703_CMD_ALL_PIXEL_ON	 0x23
#define ST7703_CMD_SETAPID	 0xB1
#define ST7703_CMD_SETDISP	 0xB2
#define ST7703_CMD_SETRGBIF	 0xB3
#define ST7703_CMD_SETCYC	 0xB4
#define ST7703_CMD_SETBGP	 0xB5
#define ST7703_CMD_SETVCOM	 0xB6
#define ST7703_CMD_SETPOWER_EXT	 0xB8
#define ST7703_CMD_SETEXTC	 0xB9
#define ST7703_CMD_SETMIPI	 0xBA
#define ST7703_CMD_SETVDC	 0xBC
#define ST7703_CMD_UNKNOWN_BF	 0xBF
#define ST7703_CMD_SETSCR	 0xC0
#define ST7703_CMD_SETPOWER	 0xC1
#define ST7703_CMD_SETECO	 0xC6
#define ST7703_CMD_SETIO	 0xC7
#define ST7703_CMD_SETCABC	 0xC8
#define ST7703_CMD_SETPANEL	 0xCC
#define ST7703_CMD_SETEQ	 0xE3
#define ST7703_CMD_SETGIP1	 0xE9
#define ST7703_CMD_SETGIP2	 0xEA
#define ST7703_CMD_UNKNOWN_EF	 0xEF

struct st7703 {
	struct device *dev;
	struct drm_panel panel;
	struct gpio_desc *reset_gpio;
	struct regulator *vcc;
	struct regulator *iovcc;
	bool prepared;

	struct dentry *debugfs;
	const struct st7703_panel_desc *desc;
	enum drm_panel_orientation orientation;
};

struct st7703_panel_desc {
	const struct drm_display_mode *mode;
	unsigned int lanes;
	unsigned long mode_flags;
	enum mipi_dsi_pixel_format format;
	void (*init_sequence)(struct mipi_dsi_multi_context *dsi_ctx);
};

static inline struct st7703 *panel_to_st7703(struct drm_panel *panel)
{
	return container_of(panel, struct st7703, panel);
}

static void hd35074c30h_init_sequence(struct mipi_dsi_multi_context *dsi_ctx)
{
	/*
	 * Init sequence supplied by the panel vendor
	 * (ST7703_BOE035I_4lane_V01.txt), kept byte-for-byte.
	 *
	 * Command2 writes are sent while the panel is still in sleep;
	 * 0x11 (SLPOUT) and 0x29 (DISPON) are issued afterwards by enable().
	 *
	 * The vendor's active sequence does NOT send 0xC1 (SETPOWER); the
	 * 0xC1 values in the .txt are commented-out experiments. We rely on
	 * the panel's MTP for the VGH/VGL power settings (16.24V / -9.47V).
	 * 0xB4 (SETCYC) = 0x82 sets column inversion (vendor note: fixes
	 * gray-level horizontal stripes).
	 */

	/* Unlock Command2 */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETEXTC, 0xF1, 0x12, 0x83);

	/* SETAPID */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETAPID, 0x00, 0x00, 0x00,
				     0xDA, 0x80);

	/* SETDISP: resolution 640x480 */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETDISP, 0x00, 0x13, 0x70);

	/* SETRGBIF */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETRGBIF, 0x10, 0x10,
				     0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00,
				     0x00);

	/* SETCYC: column inversion */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETCYC, 0x82);

	/* SETBGP: VREF/NVREF */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETBGP, 0x07, 0x07);

	/* SETVCOM */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETVCOM, 0x9C, 0x9C);

	/* SETPOWER_EXT (vendor value verbatim). */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETPOWER_EXT, 0x2A, 0x62,
				     0xF0, 0x60);

	/* SETMIPI: 4-lane, RTERM=90ohm, TX_CLK=/16 */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETMIPI,
				     0x33, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20,
				     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
				     0x44, 0x25, 0x00, 0x90, 0x0A, 0x00, 0x00,
				     0x01, 0x4F, 0x01, 0x00, 0x00, 0x37);

	/* SETVDC */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETVDC, 0x47);

	/* Undocumented command */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_UNKNOWN_BF, 0x02, 0x11,
				     0x00);

	/* SETSCR */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETSCR, 0x73, 0x73, 0x50,
				     0x50, 0x00, 0x00, 0x12, 0x70, 0x00);

	/* SETPOWER: vendor commented value #2 (VGH=16.24V, VGL=-9.47V).
	 * The panel's OTP is blank (manufacturer ID = 38/21/1F, not 83/12/F1),
	 * so the MTP default for VGH/VGL is invalid and must be set explicitly
	 * here or the gate drive collapses -> white fades to black. */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETPOWER, 0x25, 0xC0,
				     0x32, 0x32, 0x77, 0xE4, 0xFF, 0xFF,
				     0xCC, 0xCC, 0x77, 0x77);

	/* SETECO */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETECO, 0x82, 0x00, 0xBF,
				     0xFF, 0x00, 0xFF);

	/* SETIO */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETIO, 0xB8, 0x00, 0x0A,
				     0x00, 0x00, 0x00);

	/* SETCABC */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETCABC, 0x10, 0x40, 0x1E,
				     0x02);

	/* SETPANEL: normal scan, normally white */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETPANEL, 0x0B);

	/* SETEQ */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETEQ, 0x07, 0x07, 0x0B,
				     0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00,
				     0xFF, 0x00, 0xC0, 0x10);

	/* SETGIP1 (forward GIP timing) */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETGIP1,
				     0xC8, 0x10, 0x0A, 0x00, 0x00, 0xF0, 0x08,
				     0x12, 0x31, 0x23, 0x4F, 0x86, 0xF0, 0x08,
				     0x47, 0x08, 0x00, 0x00, 0x10, 0x00, 0x00,
				     0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
				     0x88, 0x88, 0x08, 0xF8, 0xF4, 0x46, 0x60,
				     0x02, 0x28, 0x88, 0x88, 0x88, 0x88, 0x18,
				     0xF8, 0xF5, 0x57, 0x71, 0x13, 0x38, 0x88,
				     0x88, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
				     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);

	/* SETGIP2 (backward GIP timing) */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_SETGIP2,
				     0x00, 0x1A, 0x00, 0x00, 0x00, 0x00, 0x00,
				     0x00, 0x00, 0x00, 0x00, 0x00,
				     0x88, 0xF8, 0x18, 0xF8, 0x83, 0x31, 0x17,
				     0x75, 0x58, 0x88, 0x88, 0x88, 0xF8, 0x08,
				     0xF8, 0x82, 0x20, 0x06, 0x64, 0x48, 0x88,
				     0x88, 0x23, 0x00, 0x00, 0x03, 0xF0, 0x00,
				     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
				     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
				     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);

	/* Undocumented command */
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, ST7703_CMD_UNKNOWN_EF, 0xFF, 0xFF,
				     0x01);
}

static const struct drm_display_mode hd35074c30h_mode = {
	.hdisplay    = 640,
	.hsync_start = 640 + 30,        /* HFP = 30 */
	.hsync_end   = 640 + 30 + 20,   /* HSync = 20 */
	.htotal	     = 640 + 30 + 20 + 30, /* HBP = 30 -> 720 */
	.vdisplay    = 480,
	.vsync_start = 480 + 17,        /* VFP = 17 */
	.vsync_end   = 480 + 17 + 5,    /* VSync = 5 */
	.vtotal	     = 480 + 17 + 5 + 13, /* VBP = 13 -> 515 */
	.clock	     = 22000,
	.flags	     = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC,
	.width_mm    = 70,              /* active area 70.08mm */
	.height_mm   = 53,              /* active area 52.56mm */
};

static const struct st7703_panel_desc hd35074c30h_desc = {
	.mode = &hd35074c30h_mode,
	.lanes = 4,
	.mode_flags = MIPI_DSI_MODE_VIDEO |
		MIPI_DSI_MODE_VIDEO_SYNC_PULSE,
	.format = MIPI_DSI_FMT_RGB888,
	.init_sequence = hd35074c30h_init_sequence,
};

static int st7703_enable(struct drm_panel *panel)
{
	struct st7703 *ctx = panel_to_st7703(panel);
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(ctx->dev);
	struct mipi_dsi_multi_context dsi_ctx = {.dsi = dsi};

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);

	/* Vendor: Delay(100) after 0x29 (DISPON). */
	mipi_dsi_msleep(&dsi_ctx, 100);

	if (!dsi_ctx.accum_err)
		dev_dbg(ctx->dev, "Display on\n");

	return dsi_ctx.accum_err;
}

static int st7703_disable(struct drm_panel *panel)
{
	struct st7703 *ctx = panel_to_st7703(panel);
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(ctx->dev);
	struct mipi_dsi_multi_context dsi_ctx = {.dsi = dsi};

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);

	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);

	/* It takes the controller 120 msec to enter sleep mode. */
	mipi_dsi_msleep(&dsi_ctx, 120);

	return dsi_ctx.accum_err;
}

static int st7703_unprepare(struct drm_panel *panel)
{
	struct st7703 *ctx = panel_to_st7703(panel);

	if (!ctx->prepared)
		return 0;

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_disable(ctx->iovcc);
	regulator_disable(ctx->vcc);
	ctx->prepared = false;

	return 0;
}

static int st7703_prepare(struct drm_panel *panel)
{
	struct st7703 *ctx = panel_to_st7703(panel);
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(ctx->dev);
	struct mipi_dsi_multi_context dsi_ctx = {.dsi = dsi};
	u8 id = 0;
	int ret;

	if (ctx->prepared)
		return 0;

	dev_dbg(ctx->dev, "Resetting the panel\n");

	/* Power-on sequence: VCI (vcc) first, then IOVCC (iovcc). */
	ret = regulator_enable(ctx->vcc);
	if (ret < 0) {
		dev_err(ctx->dev, "Failed to enable vcc supply: %d\n", ret);
		return ret;
	}

	ret = regulator_enable(ctx->iovcc);
	if (ret < 0) {
		dev_err(ctx->dev, "Failed to enable iovcc supply: %d\n", ret);
		goto disable_vcc;
	}

	/* Assert reset for 20ms, then release and wait 200ms. */
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	msleep(20);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	msleep(200);

	/* Read display ID to verify DSI communication. */
	ret = mipi_dsi_dcs_read(dsi, MIPI_DCS_GET_DISPLAY_ID, &id, 1);
	if (ret >= 0)
		dev_info(ctx->dev, "Display ID: 0x%02x\n", id);
	else
		dev_warn(ctx->dev, "Failed to read display ID: %d\n", ret);

	/*
	 * The init sequence must be sent from prepare(), before the vc4 DSI
	 * host starts streaming video. enable() runs *after* the video stream
	 * is already active, and vc4 cannot inject DCS commands then (-110).
	 */
	ctx->desc->init_sequence(&dsi_ctx);
	if (dsi_ctx.accum_err) {
		dev_err(ctx->dev, "init sequence failed, errors=%d\n",
			dsi_ctx.accum_err);
		ret = dsi_ctx.accum_err;
		goto disable_iovcc;
	}

	msleep(20);

	/* Read manufacturer ID (RDID1/2/3 = 0xDA/0xDB/0xDC), only valid after
	 * the SETEXTC Command2 unlock above. ST7703 = 0x83 0x12 0xF1 when the
	 * OTP is programmed; 0x38 0x21 0x1F are the unprogrammed defaults. */
	{
		u8 id1 = 0, id2 = 0, id3 = 0;
		int r1, r2, r3;

		r1 = mipi_dsi_dcs_read(dsi, 0xDA, &id1, 1);
		r2 = mipi_dsi_dcs_read(dsi, 0xDB, &id2, 1);
		r3 = mipi_dsi_dcs_read(dsi, 0xDC, &id3, 1);
		dev_info(ctx->dev,
			 "Manufacturer ID: 0x%02x 0x%02x 0x%02x (ret %d/%d/%d)\n",
			 id1, id2, id3, r1, r2, r3);
	}

	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	if (dsi_ctx.accum_err) {
		dev_err(ctx->dev, "exit sleep failed, errors=%d\n",
			dsi_ctx.accum_err);
		ret = dsi_ctx.accum_err;
		goto disable_iovcc;
	}

	/* Vendor: Delay(600) after 0x11 (SLPOUT). */
	mipi_dsi_msleep(&dsi_ctx, 600);

	ctx->prepared = true;

	return 0;

disable_iovcc:
	regulator_disable(ctx->iovcc);
disable_vcc:
	regulator_disable(ctx->vcc);
	return ret;
}

static const u32 mantix_bus_formats[] = {
	MEDIA_BUS_FMT_RGB888_1X24,
};

static int st7703_get_modes(struct drm_panel *panel,
			    struct drm_connector *connector)
{
	struct st7703 *ctx = panel_to_st7703(panel);
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, ctx->desc->mode);
	if (!mode) {
		dev_err(ctx->dev, "Failed to add mode %ux%u@%u\n",
			ctx->desc->mode->hdisplay, ctx->desc->mode->vdisplay,
			drm_mode_vrefresh(ctx->desc->mode));
		return -ENOMEM;
	}

	drm_mode_set_name(mode);

	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	connector->display_info.width_mm = mode->width_mm;
	connector->display_info.height_mm = mode->height_mm;
	drm_mode_probed_add(connector, mode);

	drm_display_info_set_bus_formats(&connector->display_info,
					 mantix_bus_formats,
					 ARRAY_SIZE(mantix_bus_formats));

	return 1;
}

static enum drm_panel_orientation st7703_get_orientation(struct drm_panel *panel)
{
	struct st7703 *st7703 = panel_to_st7703(panel);

	return st7703->orientation;
}

static const struct drm_panel_funcs st7703_drm_funcs = {
	.disable   = st7703_disable,
	.unprepare = st7703_unprepare,
	.prepare   = st7703_prepare,
	.enable	   = st7703_enable,
	.get_modes = st7703_get_modes,
	.get_orientation = st7703_get_orientation,
};

/* Debug helper: read one DCS register and log the bytes. */
static void st7703_log_read(struct st7703 *ctx, u8 cmd, const char *name, int len)
{
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(ctx->dev);
	u8 buf[16] = { 0 };
	ssize_t ret;

	ret = mipi_dsi_dcs_read(dsi, cmd, buf, len);
	if (ret < 0) {
		dev_info(ctx->dev, "READ %-8s (0x%02x): err %zd\n",
			 name, cmd, ret);
		return;
	}

	dev_info(ctx->dev, "READ %-8s (0x%02x): %*ph\n", name, cmd, len, buf);
}

/*
 * Dump every readable standard DCS status register (ST7703 datasheet
 * section 6.2). Trigger by writing anything to this debugfs file; the
 * results go to dmesg.
 */
static int st7703_debug_read_status(void *data, u64 val)
{
	struct st7703 *ctx = data;

	dev_info(ctx->dev, "---- ST7703 standard DCS status dump ----\n");
	st7703_log_read(ctx, MIPI_DCS_GET_DISPLAY_ID, "RDDID", 3);
	st7703_log_read(ctx, MIPI_DCS_GET_POWER_MODE, "RDDPM", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_ADDRESS_MODE, "RDDMADCTR", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_PIXEL_FORMAT, "RDDCOLMOD", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_DISPLAY_MODE, "RDDIM", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_SIGNAL_MODE, "RDDSM", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_DIAGNOSTIC_RESULT, "RDDSDR", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_DISPLAY_BRIGHTNESS, "RDDISBV", 1);
	st7703_log_read(ctx, MIPI_DCS_GET_CONTROL_DISPLAY, "RDCTRLD", 1);
	st7703_log_read(ctx, 0xDA, "RDID1", 1);
	st7703_log_read(ctx, 0xDB, "RDID2", 1);
	st7703_log_read(ctx, 0xDC, "RDID3", 1);

	return 0;
}
DEFINE_SIMPLE_ATTRIBUTE(read_status_fops, NULL,
			st7703_debug_read_status, "%llu\n");

/*
 * Self-test that shows a solid image WITHOUT the video stream, to
 * separate "panel/power" problems from "video timing" problems:
 *   1 -> ALLPON  (0x23) white screen
 *   0 -> ALLPOFF (0x22) black screen
 *   2 -> Normal Display Mode On (0x13), back to video
 * The image is held until the next write (no auto-reset), so the user can
 * watch whether the white screen fades to black on its own.
 */
static int st7703_debug_test_pattern(void *data, u64 val)
{
	struct st7703 *ctx = data;
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(ctx->dev);
	ssize_t ret;

	switch (val) {
	case 1:
		ret = mipi_dsi_dcs_write(dsi, ST7703_CMD_ALL_PIXEL_ON, NULL, 0);
		dev_info(ctx->dev, "ALLPON (0x23) -> white, ret %zd\n", ret);
		break;
	case 0:
		ret = mipi_dsi_dcs_write(dsi, ST7703_CMD_ALL_PIXEL_OFF, NULL, 0);
		dev_info(ctx->dev, "ALLPOFF (0x22) -> black, ret %zd\n", ret);
		break;
	default:
		ret = mipi_dsi_dcs_write(dsi, MIPI_DCS_ENTER_NORMAL_MODE, NULL, 0);
		dev_info(ctx->dev, "Normal On (0x13) -> video, ret %zd\n", ret);
		break;
	}

	return ret < 0 ? ret : 0;
}
DEFINE_SIMPLE_ATTRIBUTE(test_pattern_fops, NULL,
			st7703_debug_test_pattern, "%llu\n");

static void st7703_debugfs_init(struct st7703 *ctx)
{
	ctx->debugfs = debugfs_create_dir(DRV_NAME, NULL);

	debugfs_create_file("read_status", 0666, ctx->debugfs, ctx,
			    &read_status_fops);
	debugfs_create_file("test_pattern", 0666, ctx->debugfs, ctx,
			    &test_pattern_fops);
}

static void st7703_debugfs_remove(struct st7703 *ctx)
{
	debugfs_remove_recursive(ctx->debugfs);
	ctx->debugfs = NULL;
}

static int st7703_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct st7703 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct st7703, panel,
				   &st7703_drm_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio), "Failed to get reset gpio\n");

	mipi_dsi_set_drvdata(dsi, ctx);

	ctx->dev = dev;
	ctx->desc = of_device_get_match_data(dev);

	dsi->mode_flags = ctx->desc->mode_flags;
	dsi->format = ctx->desc->format;
	dsi->lanes = ctx->desc->lanes;

	ctx->vcc = devm_regulator_get(dev, "vcc");
	if (IS_ERR(ctx->vcc))
		return dev_err_probe(dev, PTR_ERR(ctx->vcc), "Failed to request vcc regulator\n");

	ctx->iovcc = devm_regulator_get(dev, "iovcc");
	if (IS_ERR(ctx->iovcc))
		return dev_err_probe(dev, PTR_ERR(ctx->iovcc),
				     "Failed to request iovcc regulator\n");

	ret = of_drm_get_panel_orientation(dsi->dev.of_node, &ctx->orientation);
	if (ret < 0)
		return dev_err_probe(&dsi->dev, ret, "Failed to get orientation\n");

	/*
	 * The vc4 DSI host starts the video stream before calling the panel's
	 * enable() callback, so the init sequence must run from prepare().
	 * Additionally, vc4 calls the panel prepare() *before* its own bridge
	 * pre_enable() by default; prepare_prev_first requests the host to be
	 * pre_enabled first, so the DSI clocks/PHY are up when we send the init
	 * commands (otherwise every transfer times out with -110).
	 */
	ctx->panel.prepare_prev_first = true;

	ret = drm_panel_of_backlight(&ctx->panel);
	if (ret)
		return ret;

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		dev_err(dev, "mipi_dsi_attach failed (%d). Is host ready?\n", ret);
		drm_panel_remove(&ctx->panel);
		return ret;
	}

	dev_info(dev, "%ux%u@%u %ubpp dsi %udl - ready\n",
		 ctx->desc->mode->hdisplay, ctx->desc->mode->vdisplay,
		 drm_mode_vrefresh(ctx->desc->mode),
		 mipi_dsi_pixel_format_to_bpp(dsi->format), dsi->lanes);

	st7703_debugfs_init(ctx);
	return 0;
}

static void st7703_remove(struct mipi_dsi_device *dsi)
{
	struct st7703 *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "Failed to detach from DSI host: %d\n", ret);

	drm_panel_remove(&ctx->panel);

	st7703_debugfs_remove(ctx);
}

static const struct of_device_id st7703_of_match[] = {
	{ .compatible = "hd,hd35074c30-h", .data = &hd35074c30h_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, st7703_of_match);

static struct mipi_dsi_driver st7703_driver = {
	.probe	= st7703_probe,
	.remove = st7703_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = st7703_of_match,
	},
};
module_mipi_dsi_driver(st7703_driver);

MODULE_AUTHOR("Hardware Engineer");
MODULE_DESCRIPTION("DRM driver for Huadi HD35074C30-H ST7703 MIPI DSI panel");
MODULE_LICENSE("GPL v2");
