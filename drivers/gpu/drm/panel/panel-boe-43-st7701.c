// SPDX-License-Identifier: GPL-2.0
/*
 * RPi DSI Display Driver - Sitronix ST7701S
 * Panel: BOE 4.3" 480x800 IPS (EV043WVQ-N11 / H43G12-00W)
 *
 * Init sequence follows vendor file ST7701S_BOE4.3IPS(EV043WVQ-N11)_FW_v2.txt
 * Timing from panel datasheet:
 *   Hsync=10, HBP=120, HFP=120, VBP=8, VFP=8, PCLK=36MHz
 *
 * Version history:
 *   v1.0 (2026-04-14): initial
 *   v1.1 (2026-09-10): aligned with vendor script, brought up on vc4
 *   v1.2 (2026-09-11): robustness improvements
 *                      - init_sequence failure now propagates error
 *                      - backlight: distinguish -ENODEV from -EPROBE_DEFER
 *                      - attach: silence -EPROBE_DEFER
 *                      - disable/unprepare: warn on failure
 *
 * Verified working configuration (do not change without reason):
 *   - 2 lane, RGB888, clock=36000 (60Hz) or 41666 (70Hz)
 *   - mode_flags = VIDEO_HSE | VIDEO | LPM | CLOCK_NON_CONTINUOUS
 *   - RESET GPIO16 active-low: 20ms assert -> 150ms release
 *   - 0x11 issued after init_sequence, 0x29 in enable callback
 */

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/backlight.h>
#include <video/mipi_display.h>

#define DRV_NAME "panel-st7701s"
#define DRV_VERSION "1.2"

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
 *
 * do_sw_reset - reserved, currently unused
 *               (soft_reset is not invoked by this driver)
 */
struct rpi_dsi_display_desc {
	const struct drm_display_mode *mode;
	unsigned int lanes;
	unsigned long flags;
	enum mipi_dsi_pixel_format format;
	int (*init_sequence)(struct mipi_dsi_device *dsi);
	const struct power_on_timing *pwr_timing;
	bool do_sw_reset;
};

struct rpi_dsi_display {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	const struct rpi_dsi_display_desc *desc;
	struct gpio_desc *reset;
	enum drm_panel_orientation orientation;
};

static inline struct rpi_dsi_display *to_rpi_dsi_display(struct drm_panel *panel)
{
	return container_of(panel, struct rpi_dsi_display, panel);
}

/* ==================================================================
 * Vendor init sequence.
 *
 * Copied from ST7701S_BOE4.3IPS(EV043WVQ-N11)_FW_v2.txt.
 *
 * Notes:
 *   - 0x11/0x29 are not included here; they are sent by the panel
 *     framework in prepare/enable callbacks.
 *   - 0x3A=0x70 sets pixel format to RGB888 (24bpp).
 *   - Ends by switching back to Page 0 so later commands are not
 *     misinterpreted.
 *
 * Error handling:
 *   mipi_dsi_dcs_write_seq_multi accumulates errors in ctx.accum_err.
 *   We check once at the end and bail out on any error to avoid
 *   leaving the panel in an undefined register state.
 * ==================================================================
 */
static int st7701s_init_sequence(struct mipi_dsi_device *dsi)
{
	struct mipi_dsi_multi_context ctx = { .dsi = dsi };

	dev_dbg(&dsi->dev, "starting init sequence\n");

	// /* Wait for panel power rails to stabilize */
	// msleep(50);

	/* ---- Page 3: enable Command2 BK3 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x13);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xEF, 0x08);

	/* ---- Page 0: user command page ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x10);

	/* Pixel format: 0x70 = RGB888 (24bpp) */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x3A, 0x70);

	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC0, 0x63, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC1, 0x0D, 0x02);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC2, 0x17, 0x08);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xCC, 0x10);

	/* Positive / negative gamma correction */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB0, 0x40, 0xC9, 0x94, 0x0E, 0x10, 0x05, 0x0B,
				      0x09, 0x08, 0x26, 0x04, 0x52, 0x10, 0x69, 0x6B, 0x69);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB1, 0x40, 0xD2, 0x98, 0x0C, 0x92, 0x07, 0x09,
				      0x08, 0x07, 0x25, 0x02, 0x0E, 0x0C, 0x6E, 0x78, 0x55);

	/* ---- Page 1: power settings ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x11);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB0, 0x5D);   /* Vop amplitude */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB1, 0x4E);   /* VCOM amplitude */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB2, 0x87);   /* VGH voltage */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB3, 0x80);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB5, 0x4E);   /* VGL voltage */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB7, 0x85);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB8, 0x21);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xB9, 0x10, 0x1F);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xBB, 0x03);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xBC, 0x00);   /* Power pumping clk */

	/* Source pre-drive timing */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC1, 0x78);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xC2, 0x78);

	/* MIPI settings */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xD0, 0x88);

	/* Timing and gate mode */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE0, 0x00, 0x3A, 0x02);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE1, 0x04, 0xA0, 0x00, 0xA0, 0x05, 0xA0, 0x00, 0xA0,
				      0x00, 0x40, 0x40);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE2, 0x30, 0x00, 0x40, 0x40, 0x32, 0xA0, 0x00, 0xA0,
				      0x00, 0xA0, 0x00, 0xA0, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE3, 0x00, 0x00, 0x33, 0x33);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE4, 0x44, 0x44);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE5, 0x09, 0x2E, 0xA0, 0xA0, 0x0B, 0x30, 0xA0, 0xA0,
				      0x05, 0x2A, 0xA0, 0xA0, 0x07, 0x2C, 0xA0, 0xA0);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE6, 0x00, 0x00, 0x33, 0x33);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE7, 0x44, 0x44);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xE8, 0x08, 0x2D, 0xA0, 0xA0, 0x0A, 0x2F, 0xA0, 0xA0,
				      0x04, 0x29, 0xA0, 0xA0, 0x06, 0x2B, 0xA0, 0xA0);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xEB, 0x00, 0x00, 0x4E, 0x4E, 0x00, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xEC, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xED, 0xB0, 0x2B, 0x98, 0xA4, 0x56, 0x7F, 0xFF, 0xFF,
				      0xFF, 0xFF, 0xF7, 0x65, 0x4A, 0x89, 0xB2, 0x0B);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xEF, 0x08, 0x08, 0x08, 0x45, 0x3F, 0x54);

	/* ---- Back to Page 0 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x00);

	/* Check accumulated error once; bail out early on failure */
	if (ctx.accum_err) {
		dev_err(&dsi->dev, "init sequence failed, errors=%d\n",
			ctx.accum_err);
		return ctx.accum_err;
	}

	/*
	 * ==== BIST test block (debug only, disabled by default) ====
	 *
	 * Purpose: internal checkerboard self-test to verify panel hardware.
	 *          When enabled, the panel displays a test pattern independent
	 *          of the video stream.
	 *
	 * Enable:
	 *   1. Change the #if 0 below to #if 1
	 *   2. Rebuild module, install, reboot
	 *   3. Observe panel for pattern
	 *
	 * IMPORTANT: revert to #if 0 after verification, otherwise the BIST
	 *            pattern will cover the normal image.
	 */
#if 0
	/* Switch to Page 0x12 */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x12);
	/* Enable BIST */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xD1, 0x81);
	/* Checkerboard mode */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xD2, 0x06);
	/* Back to Page 0 */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x00);

	if (ctx.accum_err)
		dev_err(&dsi->dev, "BIST commands failed: %d\n", ctx.accum_err);
	else
		dev_info(&dsi->dev, "BIST enabled\n");
#endif

	dev_info(&dsi->dev, "init sequence complete, errors=0\n");
	return 0;
}

/* ==================================================================
 * Display timing: 480x800
 *
 * clock=36000 -> ~60.3 Hz
 * clock=41666 -> ~69.8 Hz (clean integer division of 2GHz PLLD on vc4)
 *
 * Both work; 60Hz is closer to panel spec, 70Hz is cleaner on vc4.
 * ==================================================================
 */
static const struct drm_display_mode st7701s_mode = {
	.clock = 36000,
	.hdisplay = 480,
	.hsync_start = 480 + 120,        /* HFP = 120 */
	.hsync_end = 480 + 120 + 10,     /* HSync = 10 */
	.htotal = 480 + 120 + 10 + 120,  /* HBP = 120 -> 730 */
	.vdisplay = 800,
	.vsync_start = 800 + 8,          /* VFP = 8 */
	.vsync_end = 800 + 8 + 2,        /* VSync = 2 */
	.vtotal = 800 + 8 + 2 + 8,       /* VBP = 8 -> 818 */
	.width_mm = 56,
	.height_mm = 94,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
	.flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC,
};

static const struct power_on_timing st7701s_pwr_timing = {
	.post_reset = 50,    /* reserved, unused */
	.reset_low = 20,     /* RESET assert duration */
	.after_reset = 150,  /* wait after RESET release */
	.slpout = 120,       /* wait after 0x11 */
};

static const struct rpi_dsi_display_desc st7701s_desc = {
	.mode = &st7701s_mode,
	.lanes = 2,

	/*
	 * mode_flags - verified working combination for vc4 + ST7701S,
	 *              do not change without a specific reason.
	 *
	 *   MIPI_DSI_MODE_VIDEO_HSE
	 *       Send sync events in HS mode. Required on vc4, otherwise
	 *       the panel does not receive sync information.
	 *
	 *   MIPI_DSI_MODE_VIDEO
	 *       Video mode (not command mode).
	 *
	 *   MIPI_DSI_MODE_LPM
	 *       Allow commands to be sent in low-power mode.
	 *
	 *   MIPI_DSI_CLOCK_NON_CONTINUOUS
	 *       Stop DSI clock when idle. ST7701S relies on this to
	 *       distinguish command phase from idle phase.
	 */
	.flags = MIPI_DSI_MODE_VIDEO_HSE |
		 MIPI_DSI_MODE_VIDEO |
		 MIPI_DSI_MODE_LPM |
		 MIPI_DSI_CLOCK_NON_CONTINUOUS,
	.format = MIPI_DSI_FMT_RGB888,
	.init_sequence = st7701s_init_sequence,
	.pwr_timing = &st7701s_pwr_timing,
	.do_sw_reset = true,   /* reserved, unused */
};

/* ==================================================================
 * DRM panel callbacks
 * ==================================================================
 */

/*
 * prepare - power on, reset, and send init sequence.
 *
 * Return:
 *   0        success
 *   nonzero  failure; DRM will abort the subsequent enable stage
 *
 * Note: on any error we must return immediately, otherwise DRM believes
 *       the panel is fine and the fault gets masked to a harder-to-debug
 *       state.
 */
static int rpi_dsi_display_prepare(struct drm_panel *panel)
{
	struct rpi_dsi_display *rpi_dsi_display = to_rpi_dsi_display(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = rpi_dsi_display->dsi };
	int ret;

	dev_info(panel->dev, "prepare: enter\n");

	/*
	 * Reset timing (GPIO_ACTIVE_LOW):
	 *   logical 1 = physical low  = assert reset
	 *   logical 0 = physical high = release reset
	 */
	if (rpi_dsi_display->reset) {
		dev_dbg(panel->dev, "prepare: assert reset (%lums low)\n",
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
 *
 * Called by DRM before the video stream starts. Failure is logged but
 * does not abort the power sequence.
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
	return 0;
}

static void rpi_dsi_display_remove(struct mipi_dsi_device *dsi)
{
	struct rpi_dsi_display *rpi_dsi_display = mipi_dsi_get_drvdata(dsi);

	dev_info(&dsi->dev, "removing driver\n");
	mipi_dsi_detach(dsi);
	drm_panel_remove(&rpi_dsi_display->panel);
}

/* ==================================================================
 * Device Tree matching
 * ==================================================================
 */

static const struct of_device_id rpi_dsi_display_ids[] = {
	{ .compatible = "boe,ev043wvq-n11", .data = &st7701s_desc },
	{}
};
MODULE_DEVICE_TABLE(of, rpi_dsi_display_ids);

static struct mipi_dsi_driver rpi_dsi_display_driver = {
	.probe = rpi_dsi_display_probe,
	.remove = rpi_dsi_display_remove,
	.driver = {
		.name = "cm_dsi_st7701s",
		.of_match_table = rpi_dsi_display_ids,
	},
};

module_mipi_dsi_driver(rpi_dsi_display_driver);

MODULE_AUTHOR("Hardware Engineer");
MODULE_DESCRIPTION("RPi DSI ST7701S Panel Driver for BOE 4.3 480x800");
MODULE_VERSION(DRV_VERSION);
MODULE_LICENSE("GPL");