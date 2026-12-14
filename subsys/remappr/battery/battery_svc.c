// Pattern check: Observer (Tier 1) — extended — the sampler notifies the REMAPPR_BATTERY_LISTENER_DEFINE section (<remappr/battery_svc.h>); the part adapter follows drivers/input/qdec/remappr_qdec_adapter.c.
/*
 * Remappr battery service (see remappr/battery_svc.h): the one battery sampler
 * on the system work queue, its listeners, and the battery part.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/sys/util.h>

#include <dt-bindings/remappr/sensor.h>
#include <remappr/battery_svc.h>

#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#if defined(CONFIG_REMAPPR_SCREEN)
#include <remappr/screen_svc.h>
#endif
#endif

LOG_MODULE_REGISTER(remappr_battery, CONFIG_REMAPPR_BATTERY_SVC_LOG_LEVEL);

/* The optional charger status pin of the `remappr,battery` node. */
#define BATT_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_battery)
#if DT_NODE_EXISTS(BATT_NODE) && DT_NODE_HAS_PROP(BATT_NODE, charging_gpios)
#define BATT_HAVE_CHG 1
static const struct gpio_dt_spec batt_chg = GPIO_DT_SPEC_GET(BATT_NODE, charging_gpios);
static struct gpio_callback batt_chg_cb;
#else
#define BATT_HAVE_CHG 0
#endif

/* Settings (the part's), written by the control thread, read by the work. */
static atomic_t set_low_pct = ATOMIC_INIT(CONFIG_REMAPPR_BATTERY_LOW_PCT);
static atomic_t set_report_ms = ATOMIC_INIT(CONFIG_REMAPPR_BATTERY_REPORT_MS);
static atomic_t set_show = ATOMIC_INIT(REMAPPR_SENSOR_BATTERY_SHOW_LOW);

/* The last reading; the work writes it, anyone reads it. */
static struct k_spinlock lock;
static struct remappr_battery_reading last;
static bool have_last;
static struct remappr_battery_watch watch;
/* A low warning that came while asleep: shown at the wake instead. */
static atomic_t low_show_pending;

static void sample_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(sample_work, sample_work_fn);
static void show_work_fn(struct k_work *w);
static K_WORK_DEFINE(show_work, show_work_fn);

static bool asleep(void)
{
#if defined(CONFIG_REMAPPR_POWER)
	return remappr_power_svc_level() >= REMAPPR_POWER_SLEEP;
#else
	return false;
#endif
}

static void notify_show(const struct remappr_battery_reading *r, bool low)
{
	LOG_INF("Showing the battery: %u%%%s%s", r->soc_percent, r->charging ? " charging" : "",
		low ? " LOW" : "");
	STRUCT_SECTION_FOREACH(remappr_battery_listener, l) {
		if (l->show != NULL) {
			l->show(r, low, CONFIG_REMAPPR_BATTERY_SHOW_MS);
		}
	}
}

static int read_now(struct remappr_battery_reading *r)
{
	const int err = remappr_battery_read(r);

#if BATT_HAVE_CHG
	if (err == 0 && gpio_pin_get_dt(&batt_chg) > 0) {
		r->charging = true;
	}
#endif
	return err;
}

static void sample_work_fn(struct k_work *w)
{
	struct remappr_battery_reading r;
	bool show = false;
	bool low;

	ARG_UNUSED(w);
	(void)k_work_schedule(&sample_work, K_MSEC(atomic_get(&set_report_ms)));

	if (read_now(&r) != 0) {
		return;
	}
	K_SPINLOCK(&lock) {
		last = r;
		have_last = true;
		show = remappr_battery_watch_update(&watch, &r, (uint8_t)atomic_get(&set_low_pct),
						    (uint8_t)atomic_get(&set_show),
						    k_uptime_get_32());
		low = watch.low;
	}
	LOG_DBG("%u%% %u mV%s%s", r.soc_percent, r.millivolts, r.charging ? " charging" : "",
		low ? " LOW" : "");

	STRUCT_SECTION_FOREACH(remappr_battery_listener, l) {
		if (l->reading != NULL) {
			l->reading(&r);
		}
	}
	if (!show) {
		return;
	}
	/* A low warning while asleep would light the outputs the sleep turned
	 * off: it waits for the wake (remappr_battery_power). */
	if (asleep()) {
		atomic_set(&low_show_pending, 1);
		return;
	}
	notify_show(&r, low);
}

static void show_work_fn(struct k_work *w)
{
	struct remappr_battery_reading r;
	bool have;
	bool low;

	ARG_UNUSED(w);
	K_SPINLOCK(&lock) {
		r = last;
		have = have_last;
		low = watch.low;
	}
	if (!have && read_now(&r) != 0) {
		return;
	}
	notify_show(&r, low);
}

int remappr_battery_svc_get(struct remappr_battery_reading *out)
{
	int err = -ENODATA;

	K_SPINLOCK(&lock) {
		if (have_last) {
			*out = last;
			err = 0;
		}
	}
	return err;
}

bool remappr_battery_svc_low(void)
{
	bool low;

	K_SPINLOCK(&lock) {
		low = watch.low;
	}
	return low;
}

void remappr_battery_svc_show(void)
{
	if (atomic_get(&set_show) == REMAPPR_SENSOR_BATTERY_SHOW_NEVER) {
		return;
	}
	(void)k_work_submit(&show_work);
}

void remappr_battery_svc_sample(void)
{
	(void)k_work_reschedule(&sample_work, K_NO_WAIT);
}

#if defined(CONFIG_REMAPPR_POWER)
/* Waking with a low warning held back: show it now. */
static void battery_power_changed(enum remappr_power_level level)
{
	if (level == REMAPPR_POWER_ACTIVE && atomic_cas(&low_show_pending, 1, 0)) {
		(void)k_work_submit(&show_work);
	}
}

REMAPPR_POWER_LISTENER_DEFINE(battery_power, battery_power_changed);
#endif

#if BATT_HAVE_CHG
static void chg_changed(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	remappr_battery_svc_sample(); /* plugging in shows at once */
}

static void chg_init(void)
{
	if (!gpio_is_ready_dt(&batt_chg) || gpio_pin_configure_dt(&batt_chg, GPIO_INPUT) != 0) {
		LOG_WRN("charging pin not ready");
		return;
	}
	gpio_init_callback(&batt_chg_cb, chg_changed, BIT(batt_chg.pin));
	if (gpio_add_callback_dt(&batt_chg, &batt_chg_cb) != 0 ||
	    gpio_pin_interrupt_configure_dt(&batt_chg, GPIO_INT_EDGE_BOTH) != 0) {
		LOG_WRN("charging pin: no interrupt, read at each sample only");
	}
}
#endif

static int battery_svc_init(void)
{
#if BATT_HAVE_CHG
	chg_init();
#endif
	(void)k_work_schedule(&sample_work, K_MSEC(CONFIG_REMAPPR_BATTERY_FIRST_MS));
	return 0;
}

SYS_INIT(battery_svc_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

/* ---- bench shell ----------------------------------------------------------------- */

#if defined(CONFIG_SHELL)
#include <zephyr/shell/shell.h>

static int cmd_battery(const struct shell *sh, size_t argc, char **argv)
{
	struct remappr_battery_reading r;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (remappr_battery_svc_get(&r) != 0) {
		shell_print(sh, "no reading yet");
		return 0;
	}
	shell_print(sh, "%u%% %u mV%s%s", r.soc_percent, r.millivolts,
		    r.charging ? " charging" : "", remappr_battery_svc_low() ? " LOW" : "");
	return 0;
}

static int cmd_battery_show(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	remappr_battery_svc_show();
	return 0;
}

static int cmd_battery_sample(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	remappr_battery_svc_sample();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(battery_cmds,
	SHELL_CMD(show, NULL, "Show the charge on the device (the show-battery key)",
		  cmd_battery_show),
	SHELL_CMD(sample, NULL, "Take a reading now", cmd_battery_sample),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(battery, &battery_cmds, "Last battery reading", cmd_battery);
#endif

/* ---- the battery part ------------------------------------------------------------ */

#if defined(CONFIG_REMAPPR_PART)

static const struct remappr_part_setting batt_settings[] = {
	{
		.id = REMAPPR_SENSOR_BATTERY_LOW_PCT, .type = REMAPPR_PART_TYPE_INT,
		.unit = REMAPPR_PART_UNIT_PERCENT, .min = 5, .max = 50, .step = 1,
		.name = "Low at",
	},
	{
		.id = REMAPPR_SENSOR_BATTERY_SHOW, .type = REMAPPR_PART_TYPE_ENUM,
		.option_count = 3U,
		.options = {REMAPPR_SENSOR_BATTERY_SHOW_NEVER, REMAPPR_SENSOR_BATTERY_SHOW_ON_DEMAND,
			    REMAPPR_SENSOR_BATTERY_SHOW_LOW},
		.name = "Show on dev",
	},
	{
		.id = REMAPPR_SENSOR_BATTERY_REPORT_MS, .type = REMAPPR_PART_TYPE_INT,
		.flags = REMAPPR_PART_FLAG_ADVANCED, .unit = REMAPPR_PART_UNIT_MS, .min = 10000,
		.max = 600000, .step = 1000, .name = "Read every",
	},
};
REMAPPR_PART_SETTINGS_FIT(batt_settings);

static const struct remappr_part_metric batt_metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_BATTERY_LEVEL, .max = 100},
	{.id = REMAPPR_SENSOR_METRIC_BATTERY_MV, .max = 5000},
	{.id = REMAPPR_SENSOR_METRIC_BATTERY_CHARGING, .max = 1},
};

static const struct remappr_part_desc batt_desc = {
	.name = "Battery",
	.cls = REMAPPR_SENSOR_CLASS_BATTERY,
	.settings = batt_settings,
	.setting_count = ARRAY_SIZE(batt_settings),
	.metrics = batt_metrics,
	.metric_count = ARRAY_SIZE(batt_metrics),
};

static const struct {
	uint8_t id;
	atomic_t *value;
} batt_values[] = {
	{REMAPPR_SENSOR_BATTERY_LOW_PCT, &set_low_pct},
	{REMAPPR_SENSOR_BATTERY_REPORT_MS, &set_report_ms},
	{REMAPPR_SENSOR_BATTERY_SHOW, &set_show},
};

static atomic_t *batt_setting(uint8_t id)
{
	for (size_t i = 0; i < ARRAY_SIZE(batt_values); i++) {
		if (batt_values[i].id == id) {
			return batt_values[i].value;
		}
	}
	return NULL;
}

static bool batt_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return true;
}

static int batt_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	atomic_t *v = batt_setting(id);

	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	if (v == NULL) {
		return -EINVAL;
	}
	*value = (int32_t)atomic_get(v);
	return 0;
}

static int batt_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		    int32_t *applied)
{
	atomic_t *v = batt_setting(id);

	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	if (v == NULL) {
		return -EINVAL;
	}
	atomic_set(v, value);
	*applied = value;
	/* A new threshold or period takes effect with a fresh reading. */
	remappr_battery_svc_sample();
	return 0;
}

static int batt_metrics_get(const struct device *dev, uint8_t ch, int32_t *values)
{
	struct remappr_battery_reading r;

	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	if (remappr_battery_svc_get(&r) != 0) {
		return -EAGAIN;
	}
	values[0] = r.soc_percent;
	values[1] = r.millivolts;
	values[2] = r.charging ? 1 : 0;
	return 0;
}

static const struct remappr_part_api batt_api = {
	.ready = batt_ready,
	.get = batt_get,
	.set = batt_set,
	.metrics = batt_metrics_get,
};

/* The cell is read through the battery source, not a device of its own. */
REMAPPR_PART_DEFINE(battery_part, .desc = &batt_desc, .dev = NULL, .api = &batt_api);

#endif /* CONFIG_REMAPPR_PART */

#if defined(CONFIG_REMAPPR_SCREEN)
/* What a screen can show of the battery (display part design §3.1). */
static int screen_read(uint8_t id, struct remappr_screen_value *v)
{
	struct remappr_battery_reading r;

	if (remappr_battery_svc_get(&r) != 0 || r.soc_percent == REMAPPR_BATTERY_SOC_UNKNOWN) {
		return -ENODATA;
	}
	v->num = (id == REMAPPR_SCREEN_SRC_CHARGING) ? (int32_t)r.charging : r.soc_percent;
	return 0;
}

REMAPPR_SCREEN_SOURCE_DEFINE(battery_screen, REMAPPR_SCREEN_SRC_BATTERY,
			     REMAPPR_SCREEN_SRC_CHARGING, screen_read);

static void screen_kick(const struct remappr_battery_reading *r)
{
	ARG_UNUSED(r);
	remappr_screen_changed();
}

REMAPPR_BATTERY_LISTENER_DEFINE(battery_screen_kick, .reading = screen_kick);
#endif
