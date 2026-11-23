// SPDX-License-Identifier: GPL-2.0
/*
 * RPi DSI Display Driver - Sitronix ST7703
 * Panel: Huadi HD35074C30-H (3.5" 640x480 IPS, ST7703, 4-lane MIPI-DSI)
 *
 * Init sequence follows vendor file ST7703_BOE035I_4lane_V01.txt.
 * Timing from vendor RGB-output diagram (3.5寸/640X480.png):
 *   HSync=20, HBP=30, HFP=30, VSync=5, VBP=13, VFP=17, PCLK=22MHz -> 59.33Hz
 *
 * Version history:
 *   v1.0 (2026-11-20): initial bring-up for CM0 (BCM2837) DSI1
 */

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <linux/debugfs.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/backlight.h>
#include <video/mipi_display.h>

#define DRV_NAME "panel-hd-35-st7703"
#define DRV_VERSION "1.0"

/* DCS "test pattern" commands used by the debugfs diagnostic */
#define ST7703_CMD_ALL_PIXEL_OFF 0x22
#define ST7703_CMD_ALL_PIXEL_ON  0x23

/*
 * Power-on timing parameters.
 *
 * post_reset  - reserved, currently unused
 * reset_low   - RESET assert duration (ms)
 * after_reset - wait after RESET release (ms)
 * slpout      - wait after 0x11 (SLPOUT) (ms)
 */
struct power_on_timing {
	unsigned long post_reset;
	unsigned long reset_low;
	unsigned long after_reset;
	unsigned long slpout;
};

/*
 * Panel descriptor.
 */
struct rpi_dsi_display_desc {
	const struct drm_display_mode *mode;
	unsigned int lanes;
	unsigned long flags;
	enum mipi_dsi_pixel_format format;
	int (*init_sequence)(struct mipi_dsi_device *dsi);
	const struct power_on_timing *pwr_timing;
};

struct rpi_dsi_display {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	const struct rpi_dsi_display_desc *desc;
	struct gpio_desc *reset;
	enum drm_panel_orientation orientation;
	struct dentry *debugfs;
};

static inline struct rpi_dsi_display *to_rpi_dsi_display(struct drm_panel *panel)
{
	return container_of(panel, struct rpi_dsi_display, panel);
}

/* ==================================================================
 * Vendor init sequence.
 *
 * Copied from ST7703_BOE035I_4lane_V01.txt (active commands only).
 *
 * Notes:
 *   - 0x11/0x29 are not included here; they are sent by the panel
 *     framework in prepare/enable callbacks.
 *   - 0xC1 (SETPOWER) is sent explicitly (the vendor file only has it
 *     in a comment); it configures the VGH/VGL gate voltages that the
 *     gate driver needs to turn pixels on.
 *   - 0xBA sets MIPI lane count: 0x33 = 4-lane (VC=0, Lane_Number=3).
 *   - 0xB4=0x82 sets column inversion (vendor note: fixes gray-level
 *     horizontal stripes).
 * ==================================================================
 */
static int hd35074c30h_init_sequence(struct mipi_dsi_device *dsi)
{
	struct mipi_dsi_multi_context ctx = { .dsi = dsi };

	dev_dbg(&dsi->dev, "starting init sequence\n");

	/* Unlock Command2 */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB9, 0xF1, 0x12, 0x83);

	/* SETAPID */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB1, 0x00, 0x00, 0x00, 0xDA, 0x80);

	/* SETDISP: resolution 640x480 */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB2, 0x00, 0x13, 0x70);

	/* SETRGBIF */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB3, 0x10, 0x10, 0x28, 0x28, 0x03,
				      0xFF, 0x00, 0x00, 0x00, 0x00);

	/* SETCYC: column inversion */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB4, 0x82);

	/* SETBGP: VREF/NVREF */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB5, 0x07, 0x07);

	/* SETVCOM */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB6, 0x9C, 0x9C);

	/* SETPOWER_EXT */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB8, 0x2A, 0x62, 0xF0, 0x60);

	/* SETMIPI: 4-lane, RTERM=90ohm, TX_CLK=/16 */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xBA,
				      0x33, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20,
				      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
				      0x44, 0x25, 0x00, 0x90, 0x0A, 0x00, 0x00,
				      0x01, 0x4F, 0x01, 0x00, 0x00, 0x37);

	/* SETVDC */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xBC, 0x47);

	/* Undocumented command */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xBF, 0x02, 0x11, 0x00);

	/* SETSCR */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC0, 0x73, 0x73, 0x50, 0x50, 0x00,
				      0x00, 0x12, 0x70, 0x00);

	/*
	 * SETPOWER (0xC1) — VGH/VGL gate-boost voltages (VBTHS/VBTLS)
	 * and boost charge-pump divider ratios.
	 *
	 * The vendor file has this line commented out, but the value in
	 * the comment is byte-for-byte identical to the mainline rg353v2
	 * panel (also 640x480 4-lane, with an otherwise near-identical
	 * init sequence). Without VGH the gate driver cannot turn any TFT
	 * on, so the panel shows a pure black frame even though the
	 * backlight is lit — exactly the symptom we hit. Send it explicitly
	 * instead of relying on OTP power defaults.
	 */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC1, 0x53, 0xC0, 0x32, 0x32,
				      0x77, 0xE1, 0xDD, 0xDD, 0x77, 0x77, 0x33,
				      0x33);

	/* SETECO */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC6, 0x82, 0x00, 0xBF, 0xFF, 0x00,
				      0xFF);

	/* SETIO */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC7, 0xB8, 0x00, 0x0A, 0x00, 0x00,
				      0x00);

	/* SETCABC */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC8, 0x10, 0x40, 0x1E, 0x02);

	/* SETPANEL: normal scan, normally white */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xCC, 0x0B);

	/* SETEQ */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE3, 0x07, 0x07, 0x0B, 0x0B, 0x0B,
				      0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00,
				      0xC0, 0x10);

	/* SETGIP1 (forward GIP timing) */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE9,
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
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xEA,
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
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xEF, 0xFF, 0xFF, 0x01);

	/* Check accumulated error once; bail out early on failure */
	if (ctx.accum_err) {
		dev_err(&dsi->dev, "init sequence failed, errors=%d\n",
			ctx.accum_err);
		return ctx.accum_err;
	}

	dev_info(&dsi->dev, "init sequence complete, errors=0\n");
	return 0;
}

/* ==================================================================
 * Display timing: 640x480 @ 59.33Hz
 *
 * PCLK = 22MHz, htotal=720 (640+30+20+30), vtotal=515 (480+17+5+13)
 * ==================================================================
 */
static const struct drm_display_mode hd35074c30h_mode = {
	.clock = 22000,
	.hdisplay = 640,
	.hsync_start = 640 + 30,        /* HFP = 30 */
	.hsync_end = 640 + 30 + 20,     /* HSync = 20 */
	.htotal = 640 + 30 + 20 + 30,   /* HBP = 30 -> 720 */
	.vdisplay = 480,
	.vsync_start = 480 + 17,        /* VFP = 17 */
	.vsync_end = 480 + 17 + 5,      /* VSync = 5 */
	.vtotal = 480 + 17 + 5 + 13,    /* VBP = 13 -> 515 */
	.width_mm = 70,                 /* active area 70.08mm */
	.height_mm = 53,                /* active area 52.56mm */
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
	.flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC,
};

static const struct power_on_timing hd35074c30h_pwr_timing = {
	.post_reset = 50,    /* reserved, unused */
	.reset_low = 20,     /* RESET assert duration */
	.after_reset = 150,  /* wait after RESET release */
	.slpout = 600,       /* vendor: Delay(600) after 0x11 */
};

static const struct rpi_dsi_display_desc hd35074c30h_desc = {
	.mode = &hd35074c30h_mode,
	.lanes = 4,

	/*
	 * mode_flags - follow the mainline ST7703 driver
	 * (panel-sitronix-st7703.c), which uses burst video mode for every
	 * ST7703 panel. Unlike ST7701S (VIDEO_HSE), ST7703 needs burst
	 * mode + no EOT packet to actually accept the video stream.
	 *
	 *   MIPI_DSI_MODE_VIDEO
	 *       Video mode (not command mode).
	 *   MIPI_DSI_MODE_VIDEO_BURST
	 *       Burst video mode (ST7703 reference init uses this).
	 *   MIPI_DSI_MODE_NO_EOT_PACKET
	 *       Disable end-of-transmission packet.
	 *   MIPI_DSI_MODE_LPM
	 *       Allow commands to be sent in low-power mode.
	 */
	.flags = MIPI_DSI_MODE_VIDEO |
		 MIPI_DSI_MODE_VIDEO_BURST |
		 MIPI_DSI_MODE_NO_EOT_PACKET |
		 MIPI_DSI_MODE_LPM,
	.format = MIPI_DSI_FMT_RGB888,
	.init_sequence = hd35074c30h_init_sequence,
	.pwr_timing = &hd35074c30h_pwr_timing,
};

/* ==================================================================
 * DRM panel callbacks
 * ==================================================================
 */

/*
 * prepare - power on, reset, and send init sequence.
 */
static int rpi_dsi_display_prepare(struct drm_panel *panel)
{
	struct rpi_dsi_display *rpi_dsi_display = to_rpi_dsi_display(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = rpi_dsi_display->dsi };
	int ret;

	dev_info(panel->dev, "prepare: enter\n");

	/*
	 * Reset timing (GPIO_ACTIVE_HIGH):
	 *   logical 1 = physical high = assert reset
	 *   logical 0 = physical low  = release reset
	 */
	if (rpi_dsi_display->reset) {
		dev_dbg(panel->dev, "prepare: assert reset (%lums high)\n",
			rpi_dsi_display->desc->pwr_timing->reset_low);
		gpiod_set_value_cansleep(rpi_dsi_display->reset, 1);
		msleep(rpi_dsi_display->desc->pwr_timing->reset_low);
		gpiod_set_value_cansleep(rpi_dsi_display->reset, 0);
		msleep(rpi_dsi_display->desc->pwr_timing->after_reset);
	} else {
		dev_warn(panel->dev,
			 "prepare: no reset GPIO, skipping reset sequence\n");
	}

	/* Send init sequence; failure must propagate up */
	if (rpi_dsi_display->desc->init_sequence) {
		ret = rpi_dsi_display->desc->init_sequence(rpi_dsi_display->dsi);
		if (ret) {
			dev_err(panel->dev, "prepare: init sequence failed: %d\n",
				ret);
			return ret;
		}
	}

	/* Exit sleep (0x11) */
	mipi_dsi_dcs_exit_sleep_mode_multi(&ctx);
	if (ctx.accum_err) {
		dev_err(panel->dev, "prepare: 0x11 (SLPOUT) failed: %d\n",
			ctx.accum_err);
		return ctx.accum_err;
	}
	msleep(rpi_dsi_display->desc->pwr_timing->slpout);

	dev_info(panel->dev, "prepare: done\n");
	return 0;
}

/*
 * enable - turn display on (0x29).
 */
static int rpi_dsi_display_enable(struct drm_panel *panel)
{
	struct mipi_dsi_multi_context ctx = {
		.dsi = to_mipi_dsi_device(panel->dev)
	};

	dev_info(panel->dev, "enable: sending 0x29 (DISPON)\n");
	mipi_dsi_dcs_set_display_on_multi(&ctx);
	if (ctx.accum_err)
		dev_err(panel->dev, "enable: 0x29 failed: %d\n", ctx.accum_err);

	return ctx.accum_err;
}

/*
 * disable - turn display off (0x28).
 */
static int rpi_dsi_display_disable(struct drm_panel *panel)
{
	struct mipi_dsi_multi_context ctx = {
		.dsi = to_mipi_dsi_device(panel->dev)
	};

	dev_info(panel->dev, "disable: sending 0x28 (DISPOFF)\n");
	mipi_dsi_dcs_set_display_off_multi(&ctx);
	if (ctx.accum_err)
		dev_warn(panel->dev, "disable: 0x28 failed: %d\n",
			 ctx.accum_err);

	return ctx.accum_err;
}

/*
 * unprepare - enter sleep (0x10), assert reset.
 */
static int rpi_dsi_display_unprepare(struct drm_panel *panel)
{
	struct rpi_dsi_display *rpi_dsi_display = to_rpi_dsi_display(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = rpi_dsi_display->dsi };

	dev_info(panel->dev, "unprepare: sending 0x10 (SLPIN)\n");
	mipi_dsi_dcs_enter_sleep_mode_multi(&ctx);
	if (ctx.accum_err)
		dev_warn(panel->dev, "unprepare: 0x10 failed: %d\n",
			 ctx.accum_err);

	if (rpi_dsi_display->reset) {
		dev_dbg(panel->dev, "unprepare: assert reset\n");
		gpiod_set_value_cansleep(rpi_dsi_display->reset, 1);
	}

	return ctx.accum_err;
}

static int rpi_dsi_display_get_modes(struct drm_panel *panel,
				     struct drm_connector *connector)
{
	struct rpi_dsi_display *rpi_dsi_display = to_rpi_dsi_display(panel);
	const struct drm_display_mode *desc_mode = rpi_dsi_display->desc->mode;
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, desc_mode);
	if (!mode) {
		dev_err(&rpi_dsi_display->dsi->dev,
			"failed to add mode %ux%u\n",
			desc_mode->hdisplay, desc_mode->vdisplay);
		return -ENOMEM;
	}
	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);
	connector->display_info.width_mm = desc_mode->width_mm;
	connector->display_info.height_mm = desc_mode->height_mm;
	drm_connector_set_orientation_from_panel(connector, panel);

	dev_info(panel->dev, "reported mode %ux%u\n",
		 desc_mode->hdisplay, desc_mode->vdisplay);
	return 1;
}

static enum drm_panel_orientation
rpi_dsi_display_get_orientation(struct drm_panel *panel)
{
	return to_rpi_dsi_display(panel)->orientation;
}

static const struct drm_panel_funcs rpi_dsi_display_funcs = {
	.disable = rpi_dsi_display_disable,
	.unprepare = rpi_dsi_display_unprepare,
	.prepare = rpi_dsi_display_prepare,
	.enable = rpi_dsi_display_enable,
	.get_modes = rpi_dsi_display_get_modes,
	.get_orientation = rpi_dsi_display_get_orientation,
};

/* ==================================================================
 * debugfs diagnostics
 * ==================================================================
 */

/*
 * Force the controller to drive every pixel on (0x23) or off (0x22).
 * This bypasses the incoming video stream, so it is the fastest way to
 * tell a "panel/gate-driver problem" (stays black) from a "video
 * stream/timing problem" (turns white).
 *
 *   echo 1 > /sys/kernel/debug/panel-hd-35-st7703/allpixelson
 *   echo 0 > /sys/kernel/debug/panel-hd-35-st7703/allpixelson
 */
static int rpi_dsi_display_allpixelson_set(void *data, u64 val)
{
	struct rpi_dsi_display *rpi_dsi_display = data;
	struct mipi_dsi_multi_context ctx = { .dsi = rpi_dsi_display->dsi };

	if (val)
		mipi_dsi_generic_write_seq_multi(&ctx, ST7703_CMD_ALL_PIXEL_ON);
	else
		mipi_dsi_generic_write_seq_multi(&ctx, ST7703_CMD_ALL_PIXEL_OFF);

	return ctx.accum_err;
}

DEFINE_SIMPLE_ATTRIBUTE(rpi_dsi_display_allpixelson_fops, NULL,
			rpi_dsi_display_allpixelson_set, "%llu\n");

static void rpi_dsi_display_debugfs_init(struct rpi_dsi_display *ctx)
{
	ctx->debugfs = debugfs_create_dir(DRV_NAME, NULL);

	debugfs_create_file("allpixelson", 0600, ctx->debugfs, ctx,
			    &rpi_dsi_display_allpixelson_fops);
}

static void rpi_dsi_display_debugfs_remove(struct rpi_dsi_display *ctx)
{
	debugfs_remove_recursive(ctx->debugfs);
	ctx->debugfs = NULL;
}

/* ==================================================================
 * DCS backlight fallback (used when DT has no backlight node)
 * ==================================================================
 */

static int rpi_dsi_display_set_brightness(struct backlight_device *bl)
{
	struct rpi_dsi_display *rpi_dsi_display = bl_get_data(bl);
	struct mipi_dsi_device *dsi = rpi_dsi_display->dsi;
	uint8_t brightness = bl->props.brightness;
	int ret;

	ret = mipi_dsi_dcs_write(dsi, MIPI_DCS_SET_DISPLAY_BRIGHTNESS,
				 &brightness, sizeof(brightness));
	if (ret < 0)
		dev_err(&dsi->dev, "set brightness failed: %d\n", ret);

	return ret;
}

static const struct backlight_ops rpi_dsi_display_bl_ops = {
	.update_status = rpi_dsi_display_set_brightness,
};

/* ==================================================================
 * Probe / Remove
 * ==================================================================
 */

static int rpi_dsi_display_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct rpi_dsi_display *rpi_dsi_display;
	const struct rpi_dsi_display_desc *desc;
	int ret;

	dev_info(dev, "probing %s v%s\n", DRV_NAME, DRV_VERSION);

	desc = of_device_get_match_data(dev);
	if (!desc) {
		dev_err(dev, "no matching device data\n");
		return -ENODEV;
	}

	rpi_dsi_display = devm_kzalloc(dev, sizeof(*rpi_dsi_display),
				       GFP_KERNEL);
	if (!rpi_dsi_display)
		return -ENOMEM;

	/* Configure DSI host parameters */
	dsi->mode_flags = desc->flags;
	dsi->format = desc->format;
	dsi->lanes = desc->lanes;

	dev_info(dev, "DSI config: lanes=%d, format=RGB888, flags=0x%lx\n",
		 dsi->lanes, dsi->mode_flags);

	/*
	 * prepare_prev_first lets the panel prepare before the DSI host is
	 * fully up. Required on this setup; removing it causes -110 timeout.
	 */
	rpi_dsi_display->panel.prepare_prev_first = true;

	/* Optional reset GPIO */
	rpi_dsi_display->reset = devm_gpiod_get_optional(dev, "reset",
							 GPIOD_OUT_HIGH);
	if (IS_ERR(rpi_dsi_display->reset)) {
		ret = PTR_ERR(rpi_dsi_display->reset);
		dev_err(dev, "failed to get reset GPIO: %d\n", ret);
		return ret;
	}
	if (rpi_dsi_display->reset)
		dev_info(dev, "reset GPIO acquired\n");
	else
		dev_warn(dev, "no reset GPIO in DT, power-on timing may be affected\n");

	/* Panel orientation */
	ret = of_drm_get_panel_orientation(dev->of_node,
					   &rpi_dsi_display->orientation);
	if (ret < 0) {
		dev_warn(dev, "no orientation specified, defaulting to normal\n");
		rpi_dsi_display->orientation =
			DRM_MODE_PANEL_ORIENTATION_NORMAL;
	}

	drm_panel_init(&rpi_dsi_display->panel, dev, &rpi_dsi_display_funcs,
		       DRM_MODE_CONNECTOR_DSI);

	/*
	 * Backlight acquisition:
	 *   ret == 0             - backlight defined in DT, use it
	 *   ret == -ENODEV       - no backlight property, register DCS fallback
	 *   ret == -EPROBE_DEFER - backlight driver not ready, defer probe
	 *   other error          - DTS error, propagate to avoid masking
	 */
	ret = drm_panel_of_backlight(&rpi_dsi_display->panel);
	if (ret == -ENODEV) {
		struct backlight_device *bl;

		dev_info(dev, "no DT backlight, registering DCS fallback\n");
		bl = devm_backlight_device_register(dev, "rpi-dsi-display-bl",
						    dev, rpi_dsi_display,
						    &rpi_dsi_display_bl_ops,
						    NULL);
		if (IS_ERR(bl)) {
			ret = PTR_ERR(bl);
			dev_err(dev, "failed to register DCS backlight: %d\n",
				ret);
			return ret;
		}
		bl->props.max_brightness = 0xFF;
		bl->props.brightness = 0x80;
		rpi_dsi_display->panel.backlight = bl;
	} else if (ret) {
		dev_err(dev, "failed to get backlight: %d\n", ret);
		return ret;
	} else {
		dev_info(dev, "using PWM backlight from DT\n");
	}

	drm_panel_add(&rpi_dsi_display->panel);

	mipi_dsi_set_drvdata(dsi, rpi_dsi_display);
	rpi_dsi_display->dsi = dsi;
	rpi_dsi_display->desc = desc;

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&rpi_dsi_display->panel);
		/*
		 * -EPROBE_DEFER is normal control flow (waiting for a
		 * dependency), not an error worth logging.
		 */
		if (ret != -EPROBE_DEFER)
			dev_err(dev, "DSI attach failed: %d\n", ret);
		return ret;
	}

	dev_info(dev, "probe successful\n");

	rpi_dsi_display_debugfs_init(rpi_dsi_display);

	return 0;
}

static void rpi_dsi_display_remove(struct mipi_dsi_device *dsi)
{
	struct rpi_dsi_display *rpi_dsi_display = mipi_dsi_get_drvdata(dsi);

	dev_info(&dsi->dev, "removing driver\n");
	mipi_dsi_detach(dsi);
	drm_panel_remove(&rpi_dsi_display->panel);
	rpi_dsi_display_debugfs_remove(rpi_dsi_display);
}

/* ==================================================================
 * Device Tree matching
 * ==================================================================
 */

static const struct of_device_id rpi_dsi_display_ids[] = {
	{ .compatible = "hd,hd35074c30-h", .data = &hd35074c30h_desc },
	{}
};
MODULE_DEVICE_TABLE(of, rpi_dsi_display_ids);

static struct mipi_dsi_driver rpi_dsi_display_driver = {
	.probe = rpi_dsi_display_probe,
	.remove = rpi_dsi_display_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = rpi_dsi_display_ids,
	},
};

module_mipi_dsi_driver(rpi_dsi_display_driver);

MODULE_AUTHOR("Hardware Engineer");
MODULE_DESCRIPTION("RPi DSI ST7703 Panel Driver for HD35074C30-H 3.5 640x480");
MODULE_VERSION(DRV_VERSION);
MODULE_LICENSE("GPL");
