// SPDX-License-Identifier: GPL-2.0
/*
 * RPi DSI Display Driver - GH7013
 * Panel: BOE WV040X00-Q00 (4.0" 1024x768 IPS)
 *
 * Format follows verified ST7701S driver:
 *   - no regulator/supply handling in panel driver
 *   - backlight acquired via drm_panel_of_backlight()
 *   - DCS 0x51 backlight fallback if DT has no backlight
 *   - DRM core handles panel->backlight enable/disable
 *   - 0x11 in prepare, 0x29 in enable
 *   - RESET GPIO16 active-low: 20ms assert -> 150ms release
 *   - prepare_prev_first = true
 *
 * Init sequence follows:
 *   GH7013_BOE4.0_WV040X00-Q00-D000_MIPI_V1-2power+PWIC-20260729.txt
 *
 * Timing:
 *   Hsync=60, HBP=60, HFP=80
 *   Vsync=8, VBP=8, VFP=16
 *   PCLK=58MHz -> ~59.23Hz
 *
 * Verified configuration:
 *   - 4 lane, RGB888, clock=58000
 *   - mode_flags = VIDEO_HSE | VIDEO | LPM | CLOCK_NON_CONTINUOUS
 */

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/backlight.h>
#include <video/mipi_display.h>

#define DRV_NAME "panel-boe-40-gh7013"
#define DRV_VERSION "1.0"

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
 * GH7013 vendor init sequence
 *
 * Generic_Short_Write_1P -> mipi_dsi_dcs_write_seq_multi
 * 0x11 (SLPOUT) is sent in prepare, 0x29 (DISPON) in enable.
 * ==================================================================
 */
static int gh7013_init_sequence(struct mipi_dsi_device *dsi)
{
	struct mipi_dsi_multi_context ctx = { .dsi = dsi };

	dev_dbg(&dsi->dev, "starting init sequence\n");

	// /* Wait for panel power rails to stabilize */
	// msleep(50);

	/* ---- PAGE1 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xea, 0x07);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xeb, 0x12);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0a, 0x90);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x17, 0x35);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x1d, 0x33);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x21, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x28, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x29, 0x27);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2a, 0x63);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2b, 0xb5);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2c, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2d, 0x33);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2f, 0xf3);

	/* ---- PAGE2 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x02);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x39, 0xa0);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x01, 0x12);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x02, 0x1d);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x03, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x04, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x05, 0x44);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x06, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x07, 0x11);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x08, 0x11);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x09, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0a, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0b, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0c, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0d, 0x19);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0e, 0x39);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0f, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x10, 0x3f);

	mipi_dsi_dcs_write_seq_multi(&ctx, 0x20, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x21, 0x12);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x22, 0x1d);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x23, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x24, 0x09);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x25, 0x40);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x26, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x27, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x28, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x29, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2a, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2b, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2c, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2d, 0x19);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2e, 0x39);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2f, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x30, 0x3f);

	/* ---- PAGE4 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x00, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x01, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x02, 0x80);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x03, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x04, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x06, 0x16);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x07, 0x03);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x08, 0x13);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x09, 0x0a);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0a, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0b, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x22, 0x80);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x24, 0x08);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2a, 0x00);

	/* ---- PAGE5 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x05);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x00, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x01, 0x08);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x02, 0x55);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x03, 0x05);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x04, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x05, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x06, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x07, 0x13);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x08, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x09, 0x66);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0d, 0x22);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x10, 0x08);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x11, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x12, 0x55);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x13, 0x05);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x19, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x1a, 0x76);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x23, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x43, 0x13);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x40, 0x44);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x41, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x30, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x31, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x32, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x33, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x34, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x35, 0xb4);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x36, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x37, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x38, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x39, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x3a, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x44, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x45, 0x81);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x46, 0x05);

	/* ---- PAGE6 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x06);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x00, 0x23);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x01, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x02, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x06, 0xcd);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x08, 0x67);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x09, 0x45);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0a, 0x23);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0b, 0x01);

	/* ---- PAGE7 GIP LEFT ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x07);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x00, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x01, 0x20);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x02, 0x20);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x03, 0x21);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x04, 0x21);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x05, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x06, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x07, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x08, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x09, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0a, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0c, 0x15);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0d, 0x15);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0e, 0x17);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x0f, 0x17);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x10, 0x11);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x11, 0x11);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x12, 0x13);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x13, 0x13);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x14, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x15, 0x0d);

	/* ---- PAGE7 GIP RIGHT ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x20, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x21, 0x20);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x22, 0x20);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x23, 0x21);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x24, 0x21);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x25, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x26, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x27, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x28, 0x04);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x29, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2a, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2b, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2c, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2d, 0x14);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2e, 0x16);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x2f, 0x16);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x30, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x31, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x32, 0x12);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x33, 0x12);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x34, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x35, 0x0d);

	/* ---- PAGE8 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x08);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x10, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x12, 0xda);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x14, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x18, 0x10);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x22, 0x69);

	/* ---- PAGEf ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x00, 0x01);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0x01, 0x10);

	/* ---- PAGE0 ---- */
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xee, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xea, 0x00);
	mipi_dsi_dcs_write_seq_multi(&ctx, 0xeb, 0x00);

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
 * Display timing: 1024x768 @ ~59.23Hz
 * Hsync=60, HBP=60, HFP=80, Vsync=8, VBP=8, VFP=16, PCLK=58MHz
 * ==================================================================
 */
static const struct drm_display_mode gh7013_mode = {
	.clock = 58000,
	.hdisplay = 1024,
	.hsync_start = 1024 + 80,		/* HFP = 80 */
	.hsync_end = 1024 + 80 + 60,		/* HSync = 60 */
	.htotal = 1024 + 80 + 60 + 60,		/* HBP = 60 -> 1224 */
	.vdisplay = 768,
	.vsync_start = 768 + 16,		/* VFP = 16 */
	.vsync_end = 768 + 16 + 8,		/* VSync = 8 */
	.vtotal = 768 + 16 + 8 + 8,		/* VBP = 8 -> 800 */
	.width_mm = 81,
	.height_mm = 61,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
	.flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC,
};

static const struct power_on_timing gh7013_pwr_timing = {
	.post_reset = 50,	/* reserved, unused */
	.reset_low = 20,	/* RESET assert duration */
	.after_reset = 150,	/* wait after RESET release */
	.slpout = 600,		/* wait after 0x11 */
};

static const struct rpi_dsi_display_desc gh7013_desc = {
	.mode = &gh7013_mode,
	.lanes = 4,		/* 先 4-lane 调试，后续可改 2/1 */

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
	.init_sequence = gh7013_init_sequence,
	.pwr_timing = &gh7013_pwr_timing,
	.do_sw_reset = true,	/* reserved, unused */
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
	struct rpi_dsi_display *rpi_dsi_display = to_rpi_dsi_display(panel);
	struct mipi_dsi_multi_context ctx = {
		.dsi = rpi_dsi_display->dsi,
	};

	dev_info(panel->dev, "enable: sending 0x29 (DISPON)\n");
	mipi_dsi_dcs_set_display_on_multi(&ctx);
	if (ctx.accum_err) {
		dev_err(panel->dev, "enable: 0x29 failed: %d\n", ctx.accum_err);
		return ctx.accum_err;
	}
	msleep(50);

	return 0;
}

/*
 * disable - turn display off (0x28).
 */
static int rpi_dsi_display_disable(struct drm_panel *panel)
{
	struct rpi_dsi_display *rpi_dsi_display = to_rpi_dsi_display(panel);
	struct mipi_dsi_multi_context ctx = {
		.dsi = rpi_dsi_display->dsi,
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
	{ .compatible = "boe,wv040x00-q00", .data = &gh7013_desc },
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
MODULE_DESCRIPTION("RPi DSI GH7013 Panel Driver for BOE WV040X00-Q00 4.0 1024x768");
MODULE_VERSION(DRV_VERSION);
MODULE_LICENSE("GPL");