// Pattern check: Adapter (Tier 1) — applied — each part driver's own API is adapted to one remappr_part_api the subsystem drives, so drivers stay unchanged and every part looks the same to the framework.
/*
 * Remappr part registry and subsystem (docs/plans/sensor-settings-plan.md §6) — the
 * Zephyr side of <remappr/part.h>. Every hardware addon plugs in here the same
 * way: driver + adapter + binding, nothing else.
 *
 * A part adapter (drivers/<kind>/<part>/remappr_<part>_adapter.c) registers one entry
 * per instance with REMAPPR_PART_DEFINE: the descriptor (its tables), the
 * driver device, the hooks below that map registry ids onto the driver's own
 * calls, and the board's remappr,setting-defaults. Nothing else names a part.
 * Parts are indexed in link order (the entries' names, sorted).
 *
 * The subsystem (subsys/remappr/part) then, for every part:
 *   - settles it once the adapter says it is ready: reads each setting's value
 *     as the default, applies the board's remappr,setting-defaults over it, and
 *     applies the active config's TBL_SENSOR entries (held until then);
 *   - validates a config's TBL_SENSOR before it is committed, and applies it
 *     when it is (a setting the config leaves out goes back to its default);
 *   - serves the SENSOR namespace: live SET_SETTING values last until the next
 *     COMMIT; procedure results are stored per unit and restored at start;
 *   - lets the personality drive the settings it owns (RESOLUTION, READ_PERIOD)
 *     through remappr_part_set().
 * Call everything from one thread (the one that owns the control plane); the
 * settle retry runs on the system work queue under the subsystem's lock.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PART_REGISTRY_H_
#define REMAPPR_PART_REGISTRY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/iterable_sections.h>

#include <remappr/part.h>
#include <remappr/power.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_part_off_wake;

struct remappr_control;

/**
 * What an adapter does for the subsystem. @ref ready, @ref get and @ref set are
 * required; the rest may be NULL when the descriptor lists no procedure or no
 * metric. Each returns 0 or a negative errno: -EINVAL for an id, value or step
 * the adapter refuses, -EAGAIN while the part cannot do it yet, another
 * negative value for a bus or state failure.
 *
 * @p ch is the channel (< the descriptor's channels). A single-unit part only
 * ever sees 0; a setting not flagged PER_CHANNEL is asked for on channel 0;
 * a PER_CHANNEL procedure may be run with REMAPPR_PART_CH_ALL.
 */
struct remappr_part_api {
	/** True once @ref get answers for every setting (the part is up). */
	bool (*ready)(const struct device *dev);
	/** The value setting @p id has now. */
	int (*get)(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value);
	/** Set @p id (checked and snapped to the descriptor already); *@p applied
	 *  is what the hardware took. May be called before @ref ready: the
	 *  adapter keeps the value and the part takes it as it comes up. */
	int (*set)(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		   int32_t *applied);
	/** Take step @p step of procedure @p proc; *@p st is its status after. */
	int (*run)(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t step,
		   struct remappr_part_status *st);
	/** Procedure @p proc's status now. */
	int (*status)(const struct device *dev, uint8_t ch, uint8_t proc,
		      struct remappr_part_status *st);
	/** One reading per descriptor metric, in its order. */
	int (*metrics)(const struct device *dev, uint8_t ch, int32_t *values);
	/** Procedure @p proc's stored result, or -ENOENT: @return its length. */
	int (*result_export)(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t *buf,
			     size_t cap);
	/** Restore a result exported earlier (NULL / 0 forgets it). */
	int (*result_import)(const struct device *dev, uint8_t ch, uint8_t proc,
			     const uint8_t *buf, size_t len);
	/** Does procedure @p proc have a result (so its gated options are valid)? */
	bool (*has_result)(const struct device *dev, uint8_t ch, uint8_t proc);
	/** What procedure @p proc's last result suggests for the part's own
	 *  settings, up to @p max into @p out. @return how many (0 = none). */
	int (*suggest)(const struct device *dev, uint8_t ch, uint8_t proc,
		       struct remappr_part_suggestion *out, uint8_t max);
	/** Follow the device power level: what each level means is the part's
	 *  own (rest modes, wake interrupts, outputs off / dim per its settings).
	 *  An input that declares REMAPPR_PART_IO_F_WAKE must still wake the
	 *  device at SLEEP. NULL = the part ignores power levels. */
	int (*power)(const struct device *dev, enum remappr_power_level level);
	/** Power off (system off: RAM is lost, a wake is a reboot): the pins
	 *  that wake the device from there (sense lines, an IRQ) and the outputs
	 *  held active through it (a matrix's drive lines). No side effects; the
	 *  power service asks the chip's wake backend about each pin. NULL = the
	 *  part cannot say, so a part with a wake input cannot wake from off. */
	int (*off_wake)(const struct device *dev, struct remappr_part_off_wake *w);
	/** Power off is next: stop, and refuse with -EBUSY while an input is
	 *  active (pressed, moving). The service then holds and arms the pins. */
	int (*prepare_off)(const struct device *dev);
	/** The power off after a successful prepare_off did not happen (another
	 *  input was active): carry on as before. */
	void (*cancel_off)(const struct device *dev);
};

/** A part's pins for power off (remappr_part_api.off_wake). */
struct remappr_part_off_wake {
	const struct gpio_dt_spec *wake; /* active = wake */
	uint8_t wake_count;
	const struct gpio_dt_spec *hold; /* held at their active level */
	uint8_t hold_count;
};

#if defined(CONFIG_REMAPPR_PART)
/** The subsystem's own state for one part (subsys/remappr/part): each
 *  REMAPPR_PART_DEFINE allocates one, so an image holds exactly as many as
 *  it has parts. Every field is under the subsystem's lock; adapters never
 *  touch it. Indexed by channel where a setting or procedure is PER_CHANNEL;
 *  everything else lives on channel 0. */
struct remappr_part_slot {
	/* Each setting's default, by channel and descriptor position: the
	 * hardware's value at settle with the board's defaults over it. */
	int32_t dflt[CONFIG_REMAPPR_PART_CHANNELS_MAX][CONFIG_REMAPPR_PART_SETTINGS_MAX];
	uint32_t known[CONFIG_REMAPPR_PART_CHANNELS_MAX]; /* positions whose dflt was captured */
	uint32_t live[CONFIG_REMAPPR_PART_CHANNELS_MAX];  /* positions holding a live SET      */
	uint32_t early;       /* positions the personality set before settle (ch 0) */
	uint8_t store_due[CONFIG_REMAPPR_PART_CHANNELS_MAX]; /* procedure positions to store once DONE */
	bool settled;
};
#endif

/** One registered sensor. Constant: lives in flash. */
struct remappr_part {
	/** The subsystem's state for this part (REMAPPR_PART_DEFINE sets it). */
	struct remappr_part_slot *state;
	const struct remappr_part_desc *desc;
	const struct device *dev;
	const struct remappr_part_api *api;
	/** The board's remappr,setting-defaults: id, value pairs (channel 0). */
	const int32_t *defaults;
	uint8_t default_count; /* cells (2 per pair) */
	/** The board's remappr,channel-defaults: ch, id, value triples. */
	const int32_t *ch_defaults;
	uint8_t ch_default_count; /* cells (3 per triple) */
};

/** The board defaults of devicetree instance @p n of the calling adapter's
 *  compatible, as initialisers for struct remappr_part: put
 *  REMAPPR_PART_DT_INST_DEFAULTS_DEFINE(n) at file scope, then
 *  REMAPPR_PART_DT_INST_DEFAULTS(n) inside REMAPPR_PART_DEFINE. */
#define REMAPPR_PART_DT_INST_DEFAULTS_DEFINE(n)                                                     \
	IF_ENABLED(DT_INST_NODE_HAS_PROP(n, remappr_setting_defaults),                              \
		   (static const int32_t remappr_part_dflt_##n[] =                                  \
			    DT_INST_PROP(n, remappr_setting_defaults);))                            \
	IF_ENABLED(DT_INST_NODE_HAS_PROP(n, remappr_channel_defaults),                              \
		   (static const int32_t remappr_part_chdflt_##n[] =                                \
			    DT_INST_PROP(n, remappr_channel_defaults);))

#define REMAPPR_PART_DT_INST_DEFAULTS(n)                                                            \
	.defaults = COND_CODE_1(DT_INST_NODE_HAS_PROP(n, remappr_setting_defaults),                 \
				(remappr_part_dflt_##n), (NULL)),                                   \
	.default_count = DT_INST_PROP_LEN_OR(n, remappr_setting_defaults, 0),                       \
	.ch_defaults = COND_CODE_1(DT_INST_NODE_HAS_PROP(n, remappr_channel_defaults),              \
				   (remappr_part_chdflt_##n), (NULL)),                              \
	.ch_default_count = DT_INST_PROP_LEN_OR(n, remappr_channel_defaults, 0)

/**
 * Register a sensor. Place at file scope in an adapter, once per instance:
 *
 *     REMAPPR_PART_DEFINE(paw3395_part_0,
 *             .desc = &paw3395_desc,
 *             .dev = DEVICE_DT_INST_GET(0),
 *             .api = &paw3395_part_api);
 *
 * It also allocates the part's state in RAM, so the subsystem keeps no table
 * sized for the most parts a device could have.
 */
#define REMAPPR_PART_DEFINE(_name, ...)                                                            \
	static struct remappr_part_slot _name##_slot;                                             \
	static const STRUCT_SECTION_ITERABLE(remappr_part, _name) = {.state = &_name##_slot,       \
								     __VA_ARGS__}

/** A build-time check that the settings table @p _settings (an array) fits
 *  the subsystem's per-part state, CONFIG_REMAPPR_PART_SETTINGS_MAX. Put it
 *  at file scope next to the table. */
#if defined(CONFIG_REMAPPR_PART_SETTINGS_MAX)
#define REMAPPR_PART_SETTINGS_FIT(_settings)                                                       \
	BUILD_ASSERT(ARRAY_SIZE(_settings) <= CONFIG_REMAPPR_PART_SETTINGS_MAX,                    \
		     #_settings " lists more settings than CONFIG_REMAPPR_PART_SETTINGS_MAX")
#else
#define REMAPPR_PART_SETTINGS_FIT(_settings) BUILD_ASSERT(1, "no part subsystem")
#endif

/** Take every part to power level @p level (parts without a power op are
 *  left as they are). @return 0, or the first error a part gave (the rest are
 *  still told). */
int remappr_part_power(enum remappr_power_level level);

/** The part declares an input that wakes the device (REMAPPR_PART_IO_F_WAKE). */
bool remappr_part_has_wake_input(const struct remappr_part *p);

/** Start the subsystem: restore stored procedure results and settle every
 *  sensor that is ready (the rest settle as they come up). Idempotent. */
int remappr_part_start(void);

/** Sensors registered. */
uint8_t remappr_part_count(void);

/** Try every part not settled yet again from the quick period (a part just
 *  started, §5.2 side-gated parts). */
void remappr_part_resettle(void);

/** The sensor at @p index, or NULL. */
const struct remappr_part *remappr_part_at(uint8_t index);

/** The index of the first part of class @p cls that lists setting @p id, or
 *  -ENOENT. */
int remappr_part_find(uint8_t cls, uint8_t id);

/** Like remappr_part_find, from index @p from on: walk every part of a class
 *  with `for (int i = find(cls, id); i >= 0; i = find_next(i + 1, cls, id))`. */
int remappr_part_find_next(uint8_t from, uint8_t cls, uint8_t id);

/**
 * Which of its class the part on device @p dev is: 0 for the first part of
 * class @p cls (in part index order, which follows devicetree order for one
 * adapter), 1 for the second, ... So a personality names "encoder 1" by the
 * device an input event came from, never by a driver or an event code.
 * @return the rank, or -ENOENT when no part of that class sits on @p dev.
 */
int remappr_part_class_rank(const void *dev, uint8_t cls);

/** How many parts of class @p cls the image has: a personality sizes what it
 *  owns per part (an encoder's detent count, say) from this, never from a
 *  devicetree compatible. */
uint8_t remappr_part_class_count(uint8_t cls);

/**
 * Put @p id on part @p index back to its default: the value it had when the
 * part settled, with the board's remappr,setting-defaults over it. For the
 * personality's "no override" (a config field of 0 meaning the board's value).
 * @return 0, -ENOENT (no such part or setting), -EAGAIN (the part has not
 *         settled yet, so it still holds its default), -ENODATA (the
 *         personality set it before it settled, so no default was captured),
 *         or the adapter's error.
 */
int remappr_part_reset(uint8_t index, uint8_t id, int32_t *applied);

/**
 * Set @p id on sensor @p index for the personality or the image itself (a
 * PERSONALITY setting such as RESOLUTION, or any other): checked and snapped
 * to the descriptor, applied at once, not a live value and not a default.
 * @return 0, -ENOENT (no such sensor or setting), -EINVAL (out of range), or
 *         the adapter's error.
 */
int remappr_part_set(uint8_t index, uint8_t id, int32_t value, int32_t *applied);

/**
 * Check a config's TBL_SENSOR against the sensors present
 * (remappr_part_entries_check). @return REMAPPR_CONFIG_OK or a negative
 * remappr_config_result.
 */
int remappr_part_config_check(const uint8_t *blob, size_t len);

/**
 * Apply a committed config's TBL_SENSOR, or (@p blob NULL) the defaults. Ends
 * every live value. A sensor not settled yet applies it when it does.
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_part_config_apply(const uint8_t *blob, size_t len);

/**
 * Settings an older personality table still names (TBL_JOYSTICK v1's
 * deadzones, say), as TBL_PART entries: the lowest config layer, used for a
 * (part, setting, channel) the active config's TBL_PART leaves out. A
 * personality hands them over from its apply, which runs before the parts'
 * (NULL / 0 clears them); an entry naming no part or setting present is
 * ignored. Kept for one release while the old tables are still read.
 */
void remappr_part_legacy_set(const struct remappr_part_entry *entries, uint16_t count);

/** The part on device @p dev (any class), or -ENOENT. */
int remappr_part_index_of(const void *dev);

/** A live SET_SETTING on channel @p ch, as the PART namespace does (for an
 *  older verb that still drives the same setting). */
int remappr_part_live_set(uint8_t index, uint8_t ch, uint8_t id, int32_t value,
			  int32_t *applied);

/** A RUN_PROCEDURE step on channel @p ch (or REMAPPR_PART_CH_ALL), as the PART
 *  namespace does, results stored. */
int remappr_part_run(uint8_t index, uint8_t ch, uint8_t proc, uint8_t step,
		     struct remappr_part_status *st);

/** What procedure @p proc's last result on channel @p ch suggests, as
 *  GET_PROCEDURE_RESULT does. @return how many, or a negative errno. */
int remappr_part_suggest(uint8_t index, uint8_t ch, uint8_t proc,
			 struct remappr_part_suggestion *out, uint8_t max);

/** Store the result procedure @p proc of part @p index now holds on channel
 *  @p ch (a result an adapter took over from an older store). */
void remappr_part_result_save(uint8_t index, uint8_t ch, uint8_t proc);

/** Wire the PART namespace into @p c (no-op without parts). Built with
 *  CONFIG_REMAPPR_CONTROL. */
void remappr_part_control_wire(struct remappr_control *c);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PART_REGISTRY_H_ */
