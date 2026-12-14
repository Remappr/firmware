/*
 * Remappr device power levels (sleep / wake design, 2026-10-23).
 *
 * One idle clock per device: every input is activity; time since the last
 * activity picks the level. ACTIVE -> IDLE -> SLEEP -> OFF, each after its own
 * timeout (0 = that level is never entered). While external power is present
 * the device stays ACTIVE (no timers at all on USB power).
 *
 * Pure logic, injected time (native_sim-tested). The service that owns the
 * timer and applies a level to the parts and the radio is subsys/remappr/power.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_POWER_H_
#define REMAPPR_POWER_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/byte_order.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Power levels, lightest first. A part decides what each means for it. */
enum remappr_power_level {
	/** Everything runs. */
	REMAPPR_POWER_ACTIVE = 0,
	/** Short idle: parts drop to their own low-power modes, nothing is off. */
	REMAPPR_POWER_IDLE = 1,
	/** Radio off, outputs as configured, inputs only as wake sources. RAM and
	 *  the radio session stay, so waking needs no handshake. */
	REMAPPR_POWER_SLEEP = 2,
	/** System off: wake is a reboot (a key / motion wake source). */
	REMAPPR_POWER_OFF = 3,
};

/** Battery defaults: idle 5 s, sleep 5 min, never off. */
#define REMAPPR_POWER_IDLE_MS_DEFAULT  5000U
#define REMAPPR_POWER_SLEEP_MS_DEFAULT 300000U
#define REMAPPR_POWER_OFF_MS_DEFAULT   0U

/** Time from the last activity to each level; 0 = never. */
struct remappr_power_timeouts {
	uint32_t idle_ms;
	uint32_t sleep_ms;
	uint32_t off_ms;
};

struct remappr_power {
	struct remappr_power_timeouts t;
	enum remappr_power_level level;
	uint32_t last_activity_ms;
	bool external; /**< external (USB) power present: stay ACTIVE */
	bool held;     /**< an input is held down: no deeper than IDLE */
	/** Deepest level allowed (OFF = no cap): a cluster coordinator with members
	 *  joined stops at SLEEP, since system off cannot be woken over the link. */
	enum remappr_power_level cap;
	/** A cluster leader's level this device follows, or REMAPPR_POWER_NO_LEADER
	 *  (its own clock decides). */
	uint8_t leader;
	/** While following: own activity this recent keeps it ACTIVE. */
	uint32_t grace_ms;
};

/** No leader: the device's own clock decides (remappr_power_set_leader). */
#define REMAPPR_POWER_NO_LEADER 0xFFU

/** Start ACTIVE at @p now_ms. @p t NULL = the defaults. */
void remappr_power_init(struct remappr_power *p, const struct remappr_power_timeouts *t,
			uint32_t now_ms);

/** New timeouts; the level follows at the next tick. @p t NULL = the defaults. */
void remappr_power_set_timeouts(struct remappr_power *p, const struct remappr_power_timeouts *t);

/** An input happened: back to ACTIVE. @return the level now (ACTIVE). */
enum remappr_power_level remappr_power_activity(struct remappr_power *p, uint32_t now_ms);

/** External power came or went. Present = ACTIVE and the idle clock restarts.
 *  @return the level now. */
enum remappr_power_level remappr_power_set_external(struct remappr_power *p, bool present,
						    uint32_t now_ms);

/** An input is held down (true) or every input is up again. A held key sends
 *  no events while it stays down, so the clock alone would sleep under it;
 *  while held the level goes no deeper than IDLE. The release is activity of
 *  its own (remappr_power_activity), so the clock restarts from it. */
void remappr_power_set_held(struct remappr_power *p, bool held);

/** Follow a cluster leader's @p level (an enum remappr_power_level), or stop
 *  following (REMAPPR_POWER_NO_LEADER: the own clock resumes from now). While
 *  following, external power is ignored and the level is the leader's, except
 *  within @p grace_ms of the device's own activity (ACTIVE): its input reaches
 *  the leader only after a heartbeat that predates it. */
void remappr_power_set_leader(struct remappr_power *p, uint8_t level, uint32_t grace_ms,
			      uint32_t now_ms);

/** The deepest level allowed from now (REMAPPR_POWER_OFF = no cap). */
void remappr_power_set_cap(struct remappr_power *p, enum remappr_power_level cap);

/** Time passed: @return the level for @p now_ms (it only deepens here, except
 *  while following a leader, which may also wake it). */
enum remappr_power_level remappr_power_tick(struct remappr_power *p, uint32_t now_ms);

/** Milliseconds from @p now_ms until the level deepens, or UINT32_MAX when it
 *  never will (deepest reachable level already, or external power). */
uint32_t remappr_power_next_ms(const struct remappr_power *p, uint32_t now_ms);

/** Full output brightness, in percent. */
#define REMAPPR_POWER_OUTPUT_FULL 100U
/** Default dim level of an output in sleep, percent. */
#define REMAPPR_POWER_OUTPUT_DIM_DEFAULT 20U

/**
 * How bright an output (LEDs, a display) is at @p level, in percent of what it
 * shows awake: ACTIVE and IDLE full; SLEEP by @p sleep_mode
 * (REMAPPR_SENSOR_SLEEP_OFF / _DIM at @p dim_pct / _ON); OFF dark. An unknown
 * mode is dark; @p dim_pct is clamped to 100.
 */
uint8_t remappr_power_output_pct(enum remappr_power_level level, uint8_t sleep_mode,
				 uint8_t dim_pct);

/** An output part's "In sleep" settings (SLEEP_MODE, SLEEP_DIM_PCT), one per
 *  output (or channel). Adapters keep these and answer get / set with them. */
struct remappr_power_output {
	uint8_t mode;    /* REMAPPR_SENSOR_SLEEP_* */
	uint8_t dim_pct; /* 1..100                 */
};

/** Off in sleep, 20 % when dimmed: an output stays dark unless the user picks
 *  otherwise. */
void remappr_power_output_init(struct remappr_power_output *o);

/** @p id's value (SLEEP_MODE or SLEEP_DIM_PCT). @return 0, or -EINVAL for
 *  another id. */
int remappr_power_output_get(const struct remappr_power_output *o, uint8_t id, int32_t *value);

/** Set @p id (the subsystem has checked @p value against the descriptor).
 *  @return 0, or -EINVAL for another id or a value out of range. */
int remappr_power_output_set(struct remappr_power_output *o, uint8_t id, int32_t value);

/* ---- settings: the config's TBL_POWER ----------------------------------------- */

/*
 * TBL_POWER v1 wire form (little-endian), 16 bytes:
 *   u16 set       ; REMAPPR_POWER_SET_* (unknown bits ignored)
 *   u8  flags     ; 0 (reserved)
 *   u8  reserved  ; 0
 *   u32 idle_ms   ; 0 = never, else 1 s .. 1 h
 *   u32 sleep_ms  ; 0 = never, else 10 s .. 24 h
 *   u32 off_ms    ; 0 = never, else 1 min .. 7 days
 * A clear set bit keeps the build default. On external power nothing sleeps,
 * whatever these say. Bytes past 16 are skipped so a later version may append.
 */
#define REMAPPR_POWER_SETTINGS_LEN 16U

#define REMAPPR_POWER_SET_IDLE  (1U << 0)
#define REMAPPR_POWER_SET_SLEEP (1U << 1)
#define REMAPPR_POWER_SET_OFF   (1U << 2)

#define REMAPPR_POWER_IDLE_MS_MIN  1000U
#define REMAPPR_POWER_IDLE_MS_MAX  3600000U
#define REMAPPR_POWER_SLEEP_MS_MIN 10000U
#define REMAPPR_POWER_SLEEP_MS_MAX 86400000U
#define REMAPPR_POWER_OFF_MS_MIN   60000U
#define REMAPPR_POWER_OFF_MS_MAX   604800000U

/** Decoded TBL_POWER: only the fields named in @ref set are meaningful. */
struct remappr_power_settings {
	uint16_t set;
	struct remappr_power_timeouts t;
};

/* 0 (never) or inside [min, max]. */
static inline bool remappr_power_ms_ok(uint32_t ms, uint32_t min, uint32_t max)
{
	return ms == 0U || (ms >= min && ms <= max);
}

/** Read the 16-byte wire form; @return false (and @p out zeroed) when a set
 *  field is out of range. */
static inline bool remappr_power_settings_get(const uint8_t in[REMAPPR_POWER_SETTINGS_LEN],
					      struct remappr_power_settings *out)
{
	const uint16_t set = rd_u16(&in[0]);
	const struct remappr_power_settings s = {
		.set = set,
		.t = {
			.idle_ms = (set & REMAPPR_POWER_SET_IDLE) ? rd_u32(&in[4]) : 0U,
			.sleep_ms = (set & REMAPPR_POWER_SET_SLEEP) ? rd_u32(&in[8]) : 0U,
			.off_ms = (set & REMAPPR_POWER_SET_OFF) ? rd_u32(&in[12]) : 0U,
		},
	};

	*out = (struct remappr_power_settings){0};
	if (!remappr_power_ms_ok(s.t.idle_ms, REMAPPR_POWER_IDLE_MS_MIN, REMAPPR_POWER_IDLE_MS_MAX) ||
	    !remappr_power_ms_ok(s.t.sleep_ms, REMAPPR_POWER_SLEEP_MS_MIN,
				 REMAPPR_POWER_SLEEP_MS_MAX) ||
	    !remappr_power_ms_ok(s.t.off_ms, REMAPPR_POWER_OFF_MS_MIN, REMAPPR_POWER_OFF_MS_MAX)) {
		return false;
	}
	*out = s;
	return true;
}

/** The timeouts @p s gives: its set fields over the defaults. */
static inline struct remappr_power_timeouts
remappr_power_settings_timeouts(const struct remappr_power_settings *s)
{
	struct remappr_power_timeouts t = {
		.idle_ms = REMAPPR_POWER_IDLE_MS_DEFAULT,
		.sleep_ms = REMAPPR_POWER_SLEEP_MS_DEFAULT,
		.off_ms = REMAPPR_POWER_OFF_MS_DEFAULT,
	};

	if (s->set & REMAPPR_POWER_SET_IDLE) {
		t.idle_ms = s->t.idle_ms;
	}
	if (s->set & REMAPPR_POWER_SET_SLEEP) {
		t.sleep_ms = s->t.sleep_ms;
	}
	if (s->set & REMAPPR_POWER_SET_OFF) {
		t.off_ms = s->t.off_ms;
	}
	return t;
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_POWER_H_ */
