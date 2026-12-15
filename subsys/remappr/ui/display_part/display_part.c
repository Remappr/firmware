// Pattern check: Adapter (Tier 1) — extended — registers any Zephyr display driver under the part registry, as drivers/input/qdec/remappr_qdec_adapter.c does for gpio-qdec; own settings via a Dispatch Map (Tier 0).
/*
 * Remappr display parts (display part design §2): one DISPLAY part per panel,
 * each with its own canvas, brightness, inversion and rotation.
 *
 * Panels: every okay `remappr,display` node (its `display` phandle), or, when
 * there is none, the chosen `zephyr,display`. The canvas is packed into the
 * panel's own pixel format band by band (one shared band buffer), with the
 * rotation and inversion applied there, so they work on every driver.
 * Brightness goes to the driver's brightness, else its contrast.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_display

#include <errno.h>
#include <stddef.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <remappr/canvas.h>
#include <remappr/display_part.h>
#include <remappr/part.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif
#if defined(CONFIG_REMAPPR_POWER_LEVELS)
#include <remappr/part_output.h>
#endif

LOG_MODULE_REGISTER(remappr_display_part, CONFIG_REMAPPR_DISPLAY_PART_LOG_LEVEL);

struct disp {
	const struct device *dev;
	uint16_t pw; /* panel size, physical */
	uint16_t ph;
	uint8_t *fb;
	struct remappr_canvas cv;
	struct remappr_canvas_format fmt;
	bool up; /* panel ready and its format known */
	bool sent; /* the panel shows the canvas whose CRC is sent_crc */
	uint32_t sent_crc;
	uint8_t brightness;
	uint8_t invert;
	uint8_t rotation;
	uint8_t out_pct; /* what the power level allows, % */
	uint8_t shown;   /* brightness % on the panel (100 = the driver's own start-up) */
#if defined(CONFIG_REMAPPR_POWER_LEVELS)
	struct remappr_part_output_state out;
#endif
};

/* Room for the canvas in either orientation. */
#define DISP_FB_BYTES(panel)                                                                       \
	MAX(REMAPPR_CANVAS_BYTES(DT_PROP(panel, width), DT_PROP(panel, height)),                   \
	    REMAPPR_CANVAS_BYTES(DT_PROP(panel, height), DT_PROP(panel, width)))

#define DISP_FB(sfx, panel) static uint8_t disp_fb_##sfx[DISP_FB_BYTES(panel)];

#define DISP_ENTRY(sfx, panel)                                                                     \
	{                                                                                          \
		.dev = DEVICE_DT_GET(panel),                                                       \
		.pw = DT_PROP(panel, width),                                                       \
		.ph = DT_PROP(panel, height),                                                      \
		.fb = disp_fb_##sfx,                                                               \
		.brightness = 100U,                                                                \
		.out_pct = 100U,                                                                   \
		.shown = 100U,                                                                     \
	},

#define INST_PANEL(n) DT_INST_PHANDLE(n, display)
#define INST_FB(n)    DISP_FB(n, INST_PANEL(n))
#define INST_ENTRY(n) DISP_ENTRY(n, INST_PANEL(n))

#if DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) > 0
#define DISP_COUNT DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT)
DT_INST_FOREACH_STATUS_OKAY(INST_FB)
static struct disp disps[] = {DT_INST_FOREACH_STATUS_OKAY(INST_ENTRY)};
#elif DT_HAS_CHOSEN(zephyr_display)
#define DISP_COUNT 1
#define DISP_CHOSEN 1
DISP_FB(chosen, DT_CHOSEN(zephyr_display))
static struct disp disps[] = {DISP_ENTRY(chosen, DT_CHOSEN(zephyr_display))};
#else
#define DISP_COUNT 0
static struct disp disps[1];
#endif

/* One lock for every panel and the shared band buffer. */
static K_MUTEX_DEFINE(disp_lock);
static uint8_t band[CONFIG_REMAPPR_DISPLAY_PART_BAND_BYTES];
static void (*redraw_fn)(uint8_t d);

static struct disp *at(uint8_t d)
{
	return (d < DISP_COUNT) ? &disps[d] : NULL;
}

/* ---- panel format -------------------------------------------------------------- */

/* Colour and grey formats: every pixel lit (white) or dark (black). */
static const struct {
	enum display_pixel_format pf;
	struct remappr_canvas_format f;
} byte_formats[] = {
	{PIXEL_FORMAT_RGB_888,
	 {.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 3, .fg = {0xFF, 0xFF, 0xFF}}},
	{PIXEL_FORMAT_ARGB_8888,
	 {.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 4, .fg = {0xFF, 0xFF, 0xFF, 0xFF},
	  .bg = {0x00, 0x00, 0x00, 0xFF}}},
	{PIXEL_FORMAT_RGB_565, {.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 2, .fg = {0xFF, 0xFF}}},
	{PIXEL_FORMAT_RGB_565X, {.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 2, .fg = {0xFF, 0xFF}}},
	{PIXEL_FORMAT_L_8, {.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 1, .fg = {0xFF}}},
	{PIXEL_FORMAT_AL_88,
	 {.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 2, .fg = {0xFF, 0xFF}, .bg = {0x00, 0xFF}}},
};

static int format_of(const struct display_capabilities *cap, struct remappr_canvas_format *f)
{
	const enum display_pixel_format pf = cap->current_pixel_format;

	if (pf == PIXEL_FORMAT_MONO01 || pf == PIXEL_FORMAT_MONO10) {
		*f = (struct remappr_canvas_format){
			.layout = (cap->screen_info & SCREEN_INFO_MONO_VTILED)
					  ? REMAPPR_CANVAS_MONO_VTILED
					  : REMAPPR_CANVAS_MONO_HTILED,
			.msb_first = (cap->screen_info & SCREEN_INFO_MONO_MSB_FIRST) != 0U,
			.lit_is_one = (pf == PIXEL_FORMAT_MONO01),
		};
		return 0;
	}
	for (size_t i = 0; i < ARRAY_SIZE(byte_formats); i++) {
		if (byte_formats[i].pf == pf) {
			*f = byte_formats[i].f;
			return 0;
		}
	}
	return -ENOTSUP;
}

/* ---- panel I/O (disp_lock held) ------------------------------------------------ */

static int flush(struct disp *p)
{
	if (!p->up) {
		return -ENODEV;
	}
	const uint32_t crc = crc32_ieee(p->fb, REMAPPR_CANVAS_BYTES(p->cv.w, p->cv.h));

	if (p->sent && crc == p->sent_crc) {
		return 0; /* nothing changed since the last write */
	}
	const uint8_t unit = remappr_canvas_row_unit(&p->fmt);
	const size_t unit_bytes = remappr_canvas_band_bytes(&p->fmt, p->pw, unit);

	if (unit_bytes > sizeof(band)) {
		return -ENOMEM;
	}
	const uint16_t step = (uint16_t)((sizeof(band) / unit_bytes) * unit);

	for (uint16_t y = 0; y < p->ph; y += step) {
		const uint16_t rows = MIN(step, (uint16_t)(p->ph - y));
		const size_t n = remappr_canvas_pack(&p->cv, p->pw, p->ph, p->rotation,
						     p->invert != 0U, &p->fmt, y, rows, band,
						     sizeof(band));
		if (n == 0U) {
			return -EINVAL;
		}
		const struct display_buffer_descriptor desc = {
			.buf_size = n, .width = p->pw, .height = rows, .pitch = p->pw,
		};
		const int err = display_write(p->dev, 0, y, &desc, band);

		if (err != 0) {
			p->sent = false;
			return err;
		}
	}
	p->sent = true;
	p->sent_crc = crc;
	return 0;
}

/* The canvas at the panel's rotation, cleared. */
static void relayout(struct disp *p)
{
	uint16_t w, h;

	remappr_canvas_logical_size(p->pw, p->ph, p->rotation, &w, &h);
	remappr_canvas_init(&p->cv, p->fb, w, h);
}

/* Brightness x what the power level allows, to the panel. */
static void level_apply(struct disp *p)
{
	const uint8_t eff = (p->out_pct == 0U)
				    ? 0U
				    : (uint8_t)MAX(1U, (p->brightness * p->out_pct) / 100U);

	if (!p->up || eff == p->shown) {
		return;
	}
	int rc;

	if (eff == 0U) {
		rc = display_blanking_on(p->dev);
	} else {
		const uint8_t v = (uint8_t)((CONFIG_REMAPPR_DISPLAY_PART_FULL * eff) / 100U);

		rc = display_set_brightness(p->dev, v);
		if (rc == -ENOSYS || rc == -ENOTSUP) {
			rc = display_set_contrast(p->dev, v);
		}
		if (rc == 0 && p->shown == 0U) {
			rc = display_blanking_off(p->dev);
		}
	}
	if (rc == -ENOSYS || rc == -ENOTSUP) {
		rc = 0; /* the panel has no such control: nothing to retry */
	}
	if (rc != 0) {
		/* Keep the old level as what is shown, so the next apply retries
		 * instead of believing the panel already changed. */
		LOG_WRN("%s brightness %u%% -> %u%% failed (%d)", p->dev->name, p->shown,
			eff, rc);
		return;
	}
	LOG_DBG("%s brightness %u%% -> %u%%", p->dev->name, p->shown, eff);
	p->shown = eff;
}

/* ---- public API ---------------------------------------------------------------- */

uint8_t remappr_display_count(void)
{
	return DISP_COUNT;
}

const struct device *remappr_display_dev(uint8_t d)
{
	const struct disp *p = at(d);

	return (p == NULL) ? NULL : p->dev;
}

int remappr_display_panel_size(uint8_t d, uint16_t *w, uint16_t *h)
{
	const struct disp *p = at(d);

	if (p == NULL) {
		return -ENOENT;
	}
	*w = p->pw;
	*h = p->ph;
	return 0;
}

int remappr_display_of(const struct device *dev)
{
	for (uint8_t d = 0; d < DISP_COUNT; d++) {
		if (disps[d].dev == dev) {
			return d;
		}
	}
	return -ENOENT;
}

struct remappr_canvas *remappr_display_begin(uint8_t d)
{
	struct disp *p = at(d);

	if (p == NULL || !p->up) {
		return NULL;
	}
	k_mutex_lock(&disp_lock, K_FOREVER);
	return &p->cv;
}

int remappr_display_end(uint8_t d)
{
	struct disp *p = at(d);

	if (p == NULL) {
		return -ENOENT;
	}
	const int err = flush(p);

	k_mutex_unlock(&disp_lock);
	return err;
}

void remappr_display_set_redraw(void (*fn)(uint8_t d))
{
	redraw_fn = fn;
}

static int display_part_init(void)
{
	for (uint8_t d = 0; d < DISP_COUNT; d++) {
		struct disp *p = &disps[d];
		struct display_capabilities cap;

		if (!device_is_ready(p->dev)) {
			LOG_WRN("panel %s not ready", p->dev->name);
			continue;
		}
		display_get_capabilities(p->dev, &cap);
		if (format_of(&cap, &p->fmt) != 0) {
			LOG_WRN("panel %s: pixel format 0x%x not drawable", p->dev->name,
				cap.current_pixel_format);
			continue;
		}
		k_mutex_lock(&disp_lock, K_FOREVER);
		relayout(p);
		p->up = true;
		(void)flush(p);
		(void)display_blanking_off(p->dev);
		level_apply(p);
		k_mutex_unlock(&disp_lock);
		LOG_INF("Display %u: %s %ux%u", d, p->dev->name, p->pw, p->ph);
	}
	return 0;
}

SYS_INIT(display_part_init, APPLICATION, 90);

/* ---- the part ------------------------------------------------------------------ */

/* No panel, no part: nothing to register (config-gates rule). */
#if defined(CONFIG_REMAPPR_PART) && (DISP_COUNT > 0)

static const struct remappr_part_setting disp_settings[] = {
	{
		.id = REMAPPR_SENSOR_BRIGHTNESS, .type = REMAPPR_PART_TYPE_INT,
		.unit = REMAPPR_PART_UNIT_PERCENT, .min = 1, .max = 100, .step = 1,
		.name = "Brightness",
	},
	{
		.id = REMAPPR_SENSOR_INVERT, .type = REMAPPR_PART_TYPE_BOOL,
		.flags = REMAPPR_PART_FLAG_ADVANCED, .name = "Invert",
	},
	{
		.id = REMAPPR_SENSOR_ROTATION, .type = REMAPPR_PART_TYPE_ENUM,
		.flags = REMAPPR_PART_FLAG_ADVANCED, .option_count = 4U,
		.options = {REMAPPR_SENSOR_ROTATION_0, REMAPPR_SENSOR_ROTATION_90,
			    REMAPPR_SENSOR_ROTATION_180, REMAPPR_SENSOR_ROTATION_270},
		.name = "Rotation",
	},
#if defined(CONFIG_REMAPPR_POWER_LEVELS)
	REMAPPR_PART_SETTINGS_SLEEP_DIM(0U),
#endif
};
REMAPPR_PART_SETTINGS_FIT(disp_settings);

/* What a change of each own setting does (disp_lock held); true = the
 * canvas was reset and the consumer must draw again. */
static bool on_brightness(struct disp *p)
{
	level_apply(p);
	return false;
}

static bool on_invert(struct disp *p)
{
	p->sent = false;
	(void)flush(p);
	return false;
}

static bool on_rotation(struct disp *p)
{
	p->sent = false;
	relayout(p);
	(void)flush(p);
	return true;
}

/* Own setting id -> its field and what a change does (Dispatch Map). */
static const struct {
	uint8_t id;
	size_t offset;
	bool (*changed)(struct disp *p);
} own[] = {
	{REMAPPR_SENSOR_BRIGHTNESS, offsetof(struct disp, brightness), on_brightness},
	{REMAPPR_SENSOR_INVERT, offsetof(struct disp, invert), on_invert},
	{REMAPPR_SENSOR_ROTATION, offsetof(struct disp, rotation), on_rotation},
};

static int own_index(uint8_t id)
{
	for (size_t i = 0; i < ARRAY_SIZE(own); i++) {
		if (own[i].id == id) {
			return (int)i;
		}
	}
	return -1;
}

#if defined(CONFIG_REMAPPR_POWER_LEVELS)
static void out_apply(void *user, uint8_t pct)
{
	struct disp *p = user;

	k_mutex_lock(&disp_lock, K_FOREVER);
	p->out_pct = pct;
	level_apply(p);
	k_mutex_unlock(&disp_lock);
}

/* The "In sleep" state of @p p, its hook set on first use. */
static struct remappr_part_output_state *out_of(struct disp *p)
{
	if (p->out.apply_to == NULL) {
		p->out.apply_to = out_apply;
		p->out.user = p;
	}
	return &p->out;
}
#endif

static struct disp *of(const struct device *dev)
{
	const int d = remappr_display_of(dev);

	return (d < 0) ? NULL : &disps[d];
}

static bool disp_ready(const struct device *dev)
{
	return device_is_ready(dev);
}

static int disp_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	struct disp *p = of(dev);
	const int i = own_index(id);

	ARG_UNUSED(ch);
	if (p == NULL) {
		return -ENODEV;
	}
	if (i >= 0) {
		*value = *((const uint8_t *)p + own[i].offset);
		return 0;
	}
#if defined(CONFIG_REMAPPR_POWER_LEVELS)
	return remappr_part_output_get(out_of(p), id, value);
#else
	return -EINVAL;
#endif
}

static int disp_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		    int32_t *applied)
{
	struct disp *p = of(dev);
	const int i = own_index(id);

	ARG_UNUSED(ch);
	if (p == NULL) {
		return -ENODEV;
	}
	if (i < 0) {
#if defined(CONFIG_REMAPPR_POWER_LEVELS)
		return remappr_part_output_set(out_of(p), id, value, applied);
#else
		return -EINVAL;
#endif
	}
	k_mutex_lock(&disp_lock, K_FOREVER);
	*((uint8_t *)p + own[i].offset) = (uint8_t)value;
	*applied = value;
	const bool reset = own[i].changed(p);

	k_mutex_unlock(&disp_lock);
	if (reset && redraw_fn != NULL) {
		redraw_fn((uint8_t)remappr_display_of(dev));
	}
	return 0;
}

#if defined(CONFIG_REMAPPR_POWER_LEVELS)
static int disp_power(const struct device *dev, enum remappr_power_level level)
{
	struct disp *p = of(dev);

	return (p == NULL) ? -ENODEV : remappr_part_output_power(out_of(p), level);
}
#endif

static const struct remappr_part_api disp_api = {
	.ready = disp_ready,
	.get = disp_get,
	.set = disp_set,
#if defined(CONFIG_REMAPPR_POWER_LEVELS)
	.power = disp_power,
#endif
};

#define DISP_PART(sfx, panel, ...)                                                                 \
	static const struct remappr_part_io disp_io_##sfx[] = {{                                   \
		.kind = REMAPPR_PART_IO_DISPLAY,                                                   \
		.count = 1U,                                                                       \
		.a = DT_PROP(panel, width),                                                        \
		.b = DT_PROP(panel, height),                                                       \
	}};                                                                                        \
	static const struct remappr_part_desc disp_desc_##sfx = {                                  \
		.name = "Display",                                                                 \
		.cls = REMAPPR_SENSOR_CLASS_DISPLAY,                                               \
		.io = disp_io_##sfx,                                                               \
		.io_count = 1U,                                                                    \
		.settings = disp_settings,                                                         \
		.setting_count = ARRAY_SIZE(disp_settings),                                        \
	};                                                                                         \
	REMAPPR_PART_DEFINE(display_part_##sfx, .desc = &disp_desc_##sfx,                          \
			    .dev = DEVICE_DT_GET(panel), .api = &disp_api, __VA_ARGS__);

#define INST_PART(n)                                                                               \
	REMAPPR_PART_DT_INST_DEFAULTS_DEFINE(n)                                                    \
	DISP_PART(n, INST_PANEL(n), REMAPPR_PART_DT_INST_DEFAULTS(n))

#if DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) > 0
DT_INST_FOREACH_STATUS_OKAY(INST_PART)
#elif defined(DISP_CHOSEN)
DISP_PART(chosen, DT_CHOSEN(zephyr_display), .defaults = NULL)
#endif

#endif /* CONFIG_REMAPPR_PART && DISP_COUNT > 0 */
