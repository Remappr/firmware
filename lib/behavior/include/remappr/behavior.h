/*
 * Remappr behavior engine — pure C, zero Zephyr dependency, injected time.
 *
 * The engine turns raw key make/break events (by physical position) into HID
 * keyboard reports, applying the §28 interceptor pipeline:
 *
 *     raw -> debounce -> combos -> tap-hold -> sticky -> layers -> keymap -> HID
 *
 * Concurrency model (§28): there is ONE logical engine. Input arrives through
 * a single event queue (remappr_engine_post). Timeouts are not posted as events
 * here — instead time is injected via remappr_engine_tick(now_us), which fires
 * any due tap-hold / debounce deadlines. Every state change happens in event
 * order on the caller's thread, so the core is fully deterministic and testable
 * on native_sim (and fuzzable).
 *
 * The engine never allocates: all pools live in `struct remappr_engine`, which
 * the caller owns. Pool sizes are compile-time (override the REMAPPR_BEHAVIOR_*
 * macros below, e.g. from Kconfig, §32).
 *
 * Output: whenever the settled HID keyboard state changes, the engine invokes
 * the report callback with the current state. The caller serializes it via
 * lib/hid_report (remappr_kbd_build_boot / _nkro) and submits it to USB/radio.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BEHAVIOR_H_
#define REMAPPR_BEHAVIOR_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/behavior_table.h>
#include <remappr/hid_report.h>
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
#include <remappr/autocorrect.h> /* §5.2-E matcher state embedded in the engine */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- compile-time pool sizes (Kconfig-overridable, §28/§32) -------------
 *
 * In a Zephyr build the CONFIG_REMAPPR_BEHAVIOR_* symbols (lib/behavior/Kconfig)
 * drive these; a bare pure-C build just uses the defaults below.
 */

#ifdef CONFIG_REMAPPR_BEHAVIOR_EVENT_QUEUE
#define REMAPPR_BEHAVIOR_EVENT_QUEUE CONFIG_REMAPPR_BEHAVIOR_EVENT_QUEUE
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_CAPTURED_MAX
#define REMAPPR_BEHAVIOR_CAPTURED_MAX CONFIG_REMAPPR_BEHAVIOR_CAPTURED_MAX
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_LAYER_STACK
#define REMAPPR_BEHAVIOR_LAYER_STACK CONFIG_REMAPPR_BEHAVIOR_LAYER_STACK
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_POSITIONS_MAX
#define REMAPPR_BEHAVIOR_POSITIONS_MAX CONFIG_REMAPPR_BEHAVIOR_POSITIONS_MAX
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_COMBO_MAX
#define REMAPPR_BEHAVIOR_COMBO_MAX CONFIG_REMAPPR_BEHAVIOR_COMBO_MAX
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_COMBO_KEYS
#define REMAPPR_BEHAVIOR_COMBO_KEYS CONFIG_REMAPPR_BEHAVIOR_COMBO_KEYS
#endif

#ifndef REMAPPR_BEHAVIOR_EVENT_QUEUE   /* raw input ring depth              */
#define REMAPPR_BEHAVIOR_EVENT_QUEUE 64
#endif
#ifndef REMAPPR_BEHAVIOR_CAPTURED_MAX  /* events held behind a decision    */
#define REMAPPR_BEHAVIOR_CAPTURED_MAX 64
#endif
#ifndef REMAPPR_BEHAVIOR_LAYER_STACK   /* momentary layers held at once    */
#define REMAPPR_BEHAVIOR_LAYER_STACK 8
#endif
#ifndef REMAPPR_BEHAVIOR_POSITIONS_MAX /* tracked physical key positions   */
#define REMAPPR_BEHAVIOR_POSITIONS_MAX 128
#endif
#ifndef REMAPPR_BEHAVIOR_COMBO_MAX     /* combos the keymap may define     */
#define REMAPPR_BEHAVIOR_COMBO_MAX 32
#endif
#ifndef REMAPPR_BEHAVIOR_COMBO_KEYS    /* keys captured while a combo forms */
#define REMAPPR_BEHAVIOR_COMBO_KEYS 8
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_MACRO_HELD
#define REMAPPR_BEHAVIOR_MACRO_HELD CONFIG_REMAPPR_BEHAVIOR_MACRO_HELD
#endif
#ifndef REMAPPR_BEHAVIOR_MACRO_HELD    /* keys a macro may hold down at once */
#define REMAPPR_BEHAVIOR_MACRO_HELD 8
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_LEADER_MAX
#define REMAPPR_BEHAVIOR_LEADER_MAX CONFIG_REMAPPR_BEHAVIOR_LEADER_MAX
#endif
#ifndef REMAPPR_BEHAVIOR_LEADER_MAX    /* max keys captured in a leader sequence */
#define REMAPPR_BEHAVIOR_LEADER_MAX 5
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_DYNMACRO_SLOTS
#define REMAPPR_BEHAVIOR_DYNMACRO_SLOTS CONFIG_REMAPPR_BEHAVIOR_DYNMACRO_SLOTS
#endif
#ifndef REMAPPR_BEHAVIOR_DYNMACRO_SLOTS /* runtime record/replay macro slots */
#define REMAPPR_BEHAVIOR_DYNMACRO_SLOTS 2
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_DYNMACRO_STEPS
#define REMAPPR_BEHAVIOR_DYNMACRO_STEPS CONFIG_REMAPPR_BEHAVIOR_DYNMACRO_STEPS
#endif
#ifndef REMAPPR_BEHAVIOR_DYNMACRO_STEPS /* steps a dynamic macro may record */
#define REMAPPR_BEHAVIOR_DYNMACRO_STEPS 32
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS
#define REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS CONFIG_REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS
#endif
#ifndef REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS /* pointer-idle before the auto layer pops */
#define REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS 500
#endif
#ifdef CONFIG_REMAPPR_BEHAVIOR_COMPOSITE_DEPTH
#define REMAPPR_BEHAVIOR_COMPOSITE_DEPTH CONFIG_REMAPPR_BEHAVIOR_COMPOSITE_DEPTH
#endif
#ifndef REMAPPR_BEHAVIOR_COMPOSITE_DEPTH /* max nested composite (mod-morph) hops */
#define REMAPPR_BEHAVIOR_COMPOSITE_DEPTH 8
#endif

/* Longest per-OS Unicode sequence, in macro steps: LINUX is the worst case at
 * 10 (2 modifier presses + 'u' + 2 releases + 4 hex digits + Enter). */
#ifndef REMAPPR_BEHAVIOR_UNICODE_STEPS
#define REMAPPR_BEHAVIOR_UNICODE_STEPS 12
#endif

/* Longest autocorrect sequence, in macro steps: the backspaces that delete the
 * typo, plus the replacement (up to 3 steps per character when it needs a shift
 * press/release around the tap). */
#ifndef REMAPPR_BEHAVIOR_AUTOCORRECT_STEPS
#define REMAPPR_BEHAVIOR_AUTOCORRECT_STEPS 64
#endif

/** Host input method used to type a REMAPPR_BH_UNICODE codepoint (§5.2-E).
 *  There is no HID report that carries a codepoint, so the node types a
 *  per-OS keystroke sequence instead; the host must already be set up for the
 *  selected method (see the notes on each mode) and the device cannot detect
 *  which one that is. */
enum remappr_unicode_mode {
	REMAPPR_UNICODE_NONE = 0,   /**< emit nothing; the sink callback (if any)
				     *   is still invoked                      */
	REMAPPR_UNICODE_LINUX,      /**< IBUS/GTK: Ctrl+Shift+U, hex, Enter     */
	REMAPPR_UNICODE_MACOS,      /**< Option held + hex; needs the "Unicode
				     *   Hex Input" layout selected            */
	REMAPPR_UNICODE_WINDOWS,    /**< Alt held + keypad '+' + hex; needs the
				     *   EnableHexNumpad registry value        */
	REMAPPR_UNICODE_WINCOMPOSE, /**< WinCompose: Compose, 'u', hex, Enter   */
};

/** A raw key event: physical position + edge + capture timestamp (µs). */
struct remappr_key_event {
	uint16_t position;
	bool     pressed;
	uint32_t time_us;
};

/** Diagnostic counters — drops are NEVER silent (§24). */
// pattern-check: skip appending counters to an existing POD stats struct
struct remappr_engine_stats {
	uint32_t dropped_presses;   /* queue full, a press was discarded     */
	uint32_t dropped_releases;  /* queue full AND no press to evict       */
	uint32_t forced_resolves;   /* pool exhaustion fail-open-as-tap (§28) */
	uint32_t dropped_positions; /* event position >= pos_cap              */
	uint32_t combo_overflows;   /* combo capture full: flushed early      */
	uint32_t composite_cutoffs; /* composite nesting hit COMPOSITE_DEPTH  */
};

#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
/** Hot-path cycle profile (CONFIG_REMAPPR_BEHAVIOR_PROFILE; bench-only). */
struct remappr_engine_profile {
	uint32_t pump_calls;      /* remappr_engine_pump() invocations         */
	uint64_t pump_cycles;     /* cumulative cycles spent in pump()         */
	uint32_t pump_cycles_max; /* worst single pump() in cycles             */
};
#endif

#include <remappr/behavior_callbacks.h>

/* The engine's one-usage Consumer channel: &consumer keys and the §F Consumer
 * bindings (personality adapter) share it, so it stays while either is built. */
#if REMAPPR_BH_BUILT_CONSUMER || defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#define REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL 1
#else
#define REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL 0
#endif

/* ---- internal state structs (caller-allocated, treat as opaque) --------- */

/** Per-position record so a release undoes exactly what its press did.
 *  One per position the image can see (remappr_engine_set_positions), so the
 *  fields are ordered widest-first to keep it at 28 bytes (no interior
 *  padding); 24 without the tap-hold family's retro-tap record, and 4 less
 *  again without &mouse. A behavior's fields exist only where it is built. */
// pattern-check: skip reordering an existing POD state struct to drop padding
struct remappr_pos_state {
	uint32_t last_release_us; /* for quick_tap re-press detection          */
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	/* retro_tap: a hold resolved while held alone; emit a tap on release
	 * iff no other key intervened (press_seq unchanged). */
	uint32_t retro_seq;
#endif
	/* §28 defer-release deadline, valid while release_pending is set. */
	uint32_t release_deadline_us;
	int16_t  pushed_layer;  /* momentary layer pushed (-1 = none)          */
	bool     down;          /* post-debounce physically down              */
	bool     has_output;    /* contributed something to undo on release   */
	uint8_t  out_usage;     /* HID usage emitted by this position (0=none) */
	uint8_t  out_mods;      /* modifier bits this position contributes     */
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	bool     retro_pending;
	uint8_t  retro_usage;
#endif

	/* mod-morph: trigger mods this position is masking out of the report
	 * (REMAPPR_BHF_MORPH_SUPPRESS_MODS); cleared on its release. */
	uint8_t  morph_suppress;

#if REMAPPR_BH_BUILT_MOUSE
	/* REMAPPR_BH_MOUSE: this position is holding a mouse op so its release
	 * can fire the matching release edge. */
	bool     out_mouse;
	uint8_t  mouse_op;
	uint8_t  mouse_code;
#endif

	/* REMAPPR_BH_CONSUMER / _SYS_CTRL: this position is asserting a
	 * Consumer-page / GD System Control usage, so its release clears the
	 * engine's held usage if it still owns it (the sinks are full-state, one
	 * usage). */
#if REMAPPR_BH_BUILT_CONSUMER
	bool     out_consumer;
#endif
#if REMAPPR_BH_BUILT_SYSCONTROL
	bool     out_sysctrl;
#endif

	/* §28 defer-release debounce: a release is held back until
	 * release_deadline_us. */
	bool     release_pending;

#if defined(CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK)
	/* This press fell through to the node's native control (a transparent
	 * cell at the base), so its release goes to the native sink too. */
	bool     out_native;
#endif
};

/* Consumer and System Control reports carry one usage, so the last press owns the
 * channel and only its owner's release sends 0. A key still held under it stays
 * silent until pressed again: re-sending a one-shot usage would fire it twice. */
struct remappr_held_usage {
	uint16_t owner;
	uint16_t usage; /* 0 = none */
};

/** A single in-flight tap-hold decision (§28). One at a time; nested */
/* tap-holds resolve sequentially via captured-event replay. */
struct remappr_pending {
	bool     active;
	uint16_t position;
	struct remappr_behavior bh;
	uint32_t deadline_us;
	bool     hold_sent;     /* hold_while_undecided: hold already emitted */
	bool     interrupted;   /* another key was pressed while undecided    */
	uint16_t interrupt_pos;
};

/** An in-flight tap-dance: count same-key taps until the inter-tap window
 *  lapses or another key interrupts, then fire sub[count-1] (§43.4). */
struct remappr_tapdance {
	bool     active;
	uint16_t position;
	struct remappr_behavior bh; /* the tap-dance cell (carries sub refs) */
	uint8_t  count;             /* taps seen so far                      */
	uint32_t deadline_us;       /* inter-tap window expiry               */
};

/** Combo match progress + the output it is currently driving. */
// pattern-check: skip one flag added into existing padding of a POD struct
struct remappr_combo_state {
	bool     active;       /* this combo fired and is held               */
	uint8_t  out_usage;    /* HID usage the combo output emitted          */
	uint8_t  out_mods;     /* modifier bits the combo output contributes  */
	bool     dispatched;   /* output runs through eng_apply_behavior, owned
				* by the combo's first member position       */
	int16_t  pushed_layer; /* momentary layer pushed by the combo (-1)    */
};

/** Where a calling macro resumes once the macro it CALLs ends. */
struct remappr_macro_frame {
	const struct remappr_macro *macro;
	uint16_t step_idx;     /* the step after the CALL                     */
};

// pattern-check: skip — four plain state fields on the existing player struct
/** An in-flight macro playback (§43.5). At most one runs at a time; it owns the
 *  keys/mods it presses so a WAIT (or premature config swap) can release them. */
struct remappr_macro_player {
	bool     active;
	bool     waiting;      /* paused on a WAIT step until resume_us        */
	bool     pause_release; /* paused on PAUSE_FOR_RELEASE (invoker down)  */
	bool     invoker_down; /* the invoking position is still held          */
	const struct remappr_macro *macro;
	uint16_t step_idx;     /* next step to run                            */
	uint16_t invoke_pos;   /* position that started playback (UINT16_MAX
				* = none, e.g. a dynamic-slot replay)         */
	uint32_t resume_us;    /* when waiting, the time the pause ends        */
	uint8_t  held_mods;    /* modifier bits currently held by the macro    */
	uint8_t  held_keys[REMAPPR_BEHAVIOR_MACRO_HELD]; /* usages held down   */
	uint8_t  held_key_count;
	uint8_t  pending_tap_usage; /* a TAP pressed but awaiting its default
				     * tap-duration release on resume (0 none)   */
#if REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0
	uint8_t  call_depth;   /* callers below `macro` in calls[]             */
	struct remappr_macro_frame calls[REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH];
#endif
};

/** An in-flight leader sequence (§43.5): a leader press opens capture; the next
 *  presses' usages accumulate until one matches a configured sequence (fire its
 *  output) or the prefix becomes invalid / the per-key window lapses (cancel). */
struct remappr_leader {
	bool     active;
	uint16_t position;     /* the leader key's position (drives the output) */
	uint8_t  buf[REMAPPR_BEHAVIOR_LEADER_MAX]; /* captured usages           */
	uint8_t  len;
	uint32_t window_us;    /* per-key capture window (re-armed each key)     */
	uint32_t deadline_us;  /* per-key window expiry                          */
};

/**
 * Engine instance. Caller allocates (static or stack); no heap is used.
 * Treat fields as private — mutate only through the API below.
 */
struct remappr_engine {
	const struct remappr_keymap *km;
	remappr_report_cb            report_cb;
	void                        *user;

	/* Optional system-action sink (REMAPPR_BH_SYSTEM). NULL = actions no-op. */
	remappr_system_cb            system_cb;
	void                        *system_user;

	/* Optional mouse sink (REMAPPR_BH_MOUSE). NULL = mouse behaviors no-op. */
	remappr_mouse_cb             mouse_cb;
	void                        *mouse_user;

	/* Optional output / lighting sinks (REMAPPR_BH_OUTPUT / _LIGHTING). */
	remappr_output_cb            output_cb;
	void                        *output_user;
	remappr_lighting_cb          lighting_cb;
	void                        *lighting_user;

	/* Optional base-layer persist sink (REMAPPR_BH_TO_SAVED). */
	remappr_base_persist_cb      base_persist_cb;
	void                        *base_persist_user;

	/* Optional Unicode / autocorrect sinks (§5.2-E). */
	remappr_unicode_cb           unicode_cb;
	void                        *unicode_user;
	remappr_autocorrect_cb       autocorrect_cb;
	void                        *autocorrect_user;

	/* Optional peripheral sink (REMAPPR_BH_PERIPHERAL, §5.2-J). */
	remappr_peripheral_cb        peripheral_cb;
	void                        *peripheral_user;

#if defined(CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK)
	/* Optional native-control sink: a press that resolves to a transparent
	 * cell at the base runs the input's own control instead of nothing. */
	remappr_native_cb            native_cb;
	void                        *native_user;
#endif

#if REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL
	/* Optional consumer-control (media key) sink (REMAPPR_BH_CONSUMER). */
	remappr_consumer_cb          consumer_cb;
	void                        *consumer_user;
#endif

#if REMAPPR_BH_BUILT_SYSCONTROL
	/* Optional system-control sink (REMAPPR_BH_SYS_CTRL: power/sleep/wake). */
	remappr_sysctrl_cb           sysctrl_cb;
	void                        *sysctrl_user;
#endif

#if REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL
	struct remappr_held_usage    held_consumer;
#endif
#if REMAPPR_BH_BUILT_SYSCONTROL
	struct remappr_held_usage    held_sysctrl;
#endif

	/* Raw input queue (SPSC ring; never-drop-release policy, §24). */
	struct remappr_key_event inq[REMAPPR_BEHAVIOR_EVENT_QUEUE];
	uint16_t inq_head;
	uint16_t inq_tail;
	uint16_t inq_count;

	/* Each family's state exists only where the family is built
	 * (REMAPPR_BEHAVIOR_HAS_*, lib/behavior/Kconfig). */
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	/* Events captured behind the active decision (FIFO). */
	struct remappr_key_event captured[REMAPPR_BEHAVIOR_CAPTURED_MAX];
	uint16_t cap_count;

	struct remappr_pending      pending;
#endif
#if REMAPPR_BEHAVIOR_HAS_SEQUENCES
	struct remappr_tapdance     td;
#endif
#if REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER
	struct remappr_macro_player mac;
#endif
#if REMAPPR_BEHAVIOR_HAS_SEQUENCES
	struct remappr_leader       leader;
#endif
	/* Per-position state, sized by the caller for the positions its image
	 * can see (remappr_engine_set_positions) rather than for the largest
	 * keymap any image accepts. Kept across remappr_engine_init(). An event
	 * at or past pos_cap is refused, and the last slot doubles as the
	 * encoder-tap position when the keymap leaves it free. */
	struct remappr_pos_state   *pos;
	uint16_t                    pos_cap;
	/* Count of positions with release_pending set, so the periodic tick
	 * can skip the full pos_cap deadline scan while idle (P2). */
	uint16_t                    release_pending_count;
#if REMAPPR_BEHAVIOR_HAS_COMBOS
	struct remappr_combo_state  combo[REMAPPR_BEHAVIOR_COMBO_MAX];

	/* Combo formation capture (front of the pipeline). */
	struct remappr_key_event combo_cap[REMAPPR_BEHAVIOR_COMBO_KEYS];
	uint8_t  combo_cap_count;
	bool     combo_capturing;
	bool     combo_flushing;   /* re-entrancy guard during flush          */
	uint32_t combo_deadline_us;
#endif

	/* Layer stack: pushed momentary layers above the base. */
	uint8_t  layer_stack[REMAPPR_BEHAVIOR_LAYER_STACK];
	uint8_t  layer_depth;
	uint8_t  base_layer;
	int16_t  sticky_layer; /* one-shot layer armed for next key (-1 none) */

	/* Output state. */
	struct remappr_kbd_state out;
	uint8_t  held_mods;        /* mods from held modifier keys + holds    */
	uint8_t  suppress_mods;    /* mods masked out of the report (mod-morph) */
	uint8_t  sticky_mods;      /* one-shot mods armed/applied             */
	uint8_t  sticky_usage;     /* one-shot key usage armed/applied (0 none) */
	bool     sticky_armed;     /* sticky_mods/usage waiting to be consumed */
	bool     sticky_timed;     /* sticky_deadline_us is armed              */
	int16_t  sticky_owner_pos; /* position that consumed sticky (-1 none) */
	uint32_t sticky_deadline_us; /* auto-release an unconsumed sticky once
				      * now_us reaches this (iff sticky_timed) */

	/* Last real key emitted + the report mods active then, for KEY_REPEAT. */
	uint8_t  last_usage;       /* 0 = nothing emitted yet to repeat        */
	uint8_t  last_mods;        /* report-visible mods captured at emit time */

	/* caps_word: while set, output_usage auto-shifts letters and ends the
	 * mode on the first non-continuation key (Caps Word). */
	bool     caps_word_active;
	/* Idle deadline: caps-word auto-exits once now_us reaches this. Armed
	 * (caps_word_timed) on toggle and re-armed on each emitted continuation
	 * key from keymap->caps_word_idle_ms; an idle_ms of 0 leaves it unarmed
	 * (never auto-exit). */
	bool     caps_word_timed;
	uint32_t caps_word_deadline_us;

	/* §5.2-I device locks + §5.2-C runtime term tuning + §5.2-E autocorrect. */
#if REMAPPR_BH_BUILT_GUILOCK
	bool     gui_locked;            /* &guilock: mask LGUI|RGUI from reports  */
#endif
#if REMAPPR_BH_BUILT_SECURE
	bool     secure_locked;         /* &secure: swallow key input until unlock */
#endif
#if REMAPPR_BH_BUILT_AUTOCORRECT || defined(CONFIG_REMAPPR_AUTOCORRECT)
	bool     autocorrect_enabled;   /* &autocorrect: on-device correction on   */
#endif
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	uint16_t tap_term_override_ms;  /* &tunetapterm: 0 => keymap default       */
#endif

#if REMAPPR_BH_BUILT_AUTOLAYER
	/* §5.2-B auto mouse-layer (&autolayer): the app reports pointer activity. */
	uint8_t  auto_layer;            /* configured layer index                  */
	bool     auto_layer_on;         /* feature enabled                         */
	bool     auto_layer_pushed;     /* layer currently pushed by activity      */
	uint32_t auto_layer_deadline_us;/* pops on tick once idle past this        */
#endif

#if REMAPPR_BEHAVIOR_HAS_MACROS
	/* §5.2-D dynamic macros (&recordmacro / &playmacro). */
	bool     rec_active;            /* a slot is being recorded                */
	uint8_t  rec_slot;              /* the slot currently recording            */
	uint8_t  dyn_len[REMAPPR_BEHAVIOR_DYNMACRO_SLOTS];
	struct remappr_macro_step
		 dyn_steps[REMAPPR_BEHAVIOR_DYNMACRO_SLOTS]
			  [REMAPPR_BEHAVIOR_DYNMACRO_STEPS];
	struct remappr_macro dyn_macro[REMAPPR_BEHAVIOR_DYNMACRO_SLOTS];
#endif

#if REMAPPR_BEHAVIOR_HAS_UNICODE
	// pattern-check: skip — three state fields on the existing engine struct
	/* §5.2-E Unicode: the per-OS sequence is built here and played through
	 * the macro player, so it must outlive the dispatch call (the player
	 * borrows the step list until playback ends). */
	uint8_t  unicode_mode;          /* enum remappr_unicode_mode           */
	struct remappr_macro_step uni_steps[REMAPPR_BEHAVIOR_UNICODE_STEPS];
	struct remappr_macro uni_macro;
#endif

#if defined(CONFIG_REMAPPR_AUTOCORRECT)
	// pattern-check: skip — three state fields on the existing engine struct
	/* §5.2-E autocorrect: the typed-character history + the correction the
	 * matcher fires, built here and played through the macro player, so both
	 * must outlive the dispatch call that started them. */
	struct remappr_autocorrect ac;
	struct remappr_macro_step ac_steps[REMAPPR_BEHAVIOR_AUTOCORRECT_STEPS];
	struct remappr_macro ac_macro;
#endif

#if REMAPPR_BEHAVIOR_HAS_CONDITIONALS
	/* Conditional layers (§44.3): bit i set => conditionals[i]'s then_layer
	 * is currently auto-pushed. Reconciled before each press resolves. */
	uint32_t cond_active;
#endif

	/* Toggle behaviors (persist across the toggling key's release). */
	uint32_t toggled_layers;   /* BH_TOGGLE_LAYER: layers currently on     */
	uint8_t  toggled_mods;     /* BH_KEY_TOGGLE: modifier usages locked on  */
	uint8_t  toggled_keys[REMAPPR_BEHAVIOR_MACRO_HELD]; /* keys locked on   */
	uint8_t  toggled_key_count;

	uint32_t now_us;           /* last injected time                       */
	/* §5.10 late slack: combo and tap-hold deadlines fire this long after
	 * they fall due, so an edge from another cluster member captured before
	 * the deadline but arriving after it still counts. 0 = none. */
	uint32_t late_us;
	uint32_t last_input_us;    /* last key press time (require_prior_idle) */
	bool     have_input;       /* last_input_us is valid                   */
	uint32_t press_seq;        /* monotonic press counter (retro_tap)      */
	uint32_t generation;       /* bumps on each keymap activation (§19)    */
	uint8_t  composite_depth;  /* live mod-morph nesting (recursion cap)   */

	/* The last report handed to report_cb: a settled state identical to it
	 * is not re-sent (every report costs a full host-link submit). */
	// pattern-check: skip one cached report field on the existing engine struct
	struct remappr_kbd_state sent;

	struct remappr_engine_stats stats;
#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
	struct remappr_engine_profile prof;
#endif
};

/* ---- API ---------------------------------------------------------------- */

/**
 * Give an engine its per-position storage, @p cap records sized for the
 * positions the image can see (at most REMAPPR_BEHAVIOR_POSITIONS_MAX, the
 * widest keymap the decoder accepts). Call it once, before the first
 * remappr_engine_init(), which keeps the storage and clears it. Set at run
 * time rather than by a static initializer so the engine stays in .bss. An
 * engine left without storage refuses every event.
 */
static inline void remappr_engine_set_positions(struct remappr_engine *e,
						struct remappr_pos_state *pos, uint16_t cap)
{
	e->pos = pos;
	e->pos_cap = (pos != NULL) ? cap : 0U;
}

/** Initialize the engine against a keymap and report sink. Keeps the
 *  per-position storage set by remappr_engine_set_positions and clears it. */
void remappr_engine_init(struct remappr_engine *e,
			 const struct remappr_keymap *km,
			 remappr_report_cb cb, void *user);

/**
 * Enqueue a raw key event. The queue is kept in capture order (ev->time_us,
 * wrap-safe; equal times in arrival order), so one remappr_engine_pump() replays
 * a late-arriving earlier edge (a mode-A follower's) before the later ones
 * already queued. An edge that arrives after a later one was already pumped is
 * processed late, as before. Normally does not process; but on overflow it applies
 * the never-drop-release queue policy (§24) — it first force-resolves any
 * pending decision (which runs the pipeline and may emit reports), then an
 * incoming press is dropped newest-first and an incoming release evicts the
 * newest queued press so a release is never lost. NOT ISR- or thread-safe
 * against remappr_engine_pump(): call both from the engine thread. An event
 * whose position is >= the engine's pos_cap is refused (counted in
 * stats.dropped_positions). Returns 0, or -1 if an event was dropped (see
 * stats).
 */
int remappr_engine_post(struct remappr_engine *e,
			const struct remappr_key_event *ev);

/**
 * Drain the input queue through the pipeline up to time @p now_us, then fire
 * any due deadlines (the "engine thread" side). Safe to call repeatedly.
 */
void remappr_engine_pump(struct remappr_engine *e, uint32_t now_us);

/** Advance time and fire due tap-hold / debounce deadlines. */
void remappr_engine_tick(struct remappr_engine *e, uint32_t now_us);

/** §5.10: delay combo and tap-hold decisions by @p late_us (0 = none), so a
 *  cluster member's edge that arrives up to that late is still ordered by its
 *  capture time. remappr_engine_init() clears it: set it after each init. */
void remappr_engine_set_late_us(struct remappr_engine *e, uint32_t late_us);

/**
 * The earliest time the engine next needs a remappr_engine_pump(): its nearest
 * armed deadline (combo, tap-hold, tap-dance, leader, macro wait, auto mouse
 * layer, caps-word, sticky, deferred release), or @p now_us when events are
 * still queued. False when nothing is armed: the engine has no work until the
 * next event, so its thread may sleep. A deadline already passed is returned
 * as is (it is due now).
 */
bool remappr_engine_next_deadline(const struct remappr_engine *e,
				  uint32_t now_us, uint32_t *deadline_us);

/**
 * Convenience for tests / simple callers: post one event and immediately pump
 * at its timestamp.
 */
void remappr_engine_key(struct remappr_engine *e, uint16_t position,
			bool pressed, uint32_t time_us);

/** Rotary-encoder detent / press direction (§4a; TBL_ENCODER). */
enum remappr_encoder_dir {
	REMAPPR_ENCODER_DIR_CW = 0,    /* clockwise detent          */
	REMAPPR_ENCODER_DIR_CCW = 1,   /* counter-clockwise detent  */
	REMAPPR_ENCODER_DIR_PRESS = 2, /* encoder-switch press      */
};

/**
 * Fire the binding for @p encoder_index in direction @p dir (§4a). Resolves the
 * TBL_ENCODER binding for the current active layer (falling back to an
 * any-layer binding) and runs its output behavior as one complete tap. A no-op
 * when the encoder/direction is unbound, the keymap has no encoder table, or the
 * matrix already claims every tracked position (no free tap slot). Call from the
 * engine thread like remappr_engine_key.
 *
 * @return true when an entry owns the encoder on the active layer, also when it
 *         binds nothing to @p dir; false leaves the detent to the caller.
 */
bool remappr_engine_encoder(struct remappr_engine *e, uint8_t encoder_index,
			    enum remappr_encoder_dir dir);

/** One slider move (slider part design §4b): which slider (its rank among the
 *  SLIDER parts) went from the position it was last handed at to a new one,
 *  both 0..255. The first report of a slider passes from == to. */
struct remappr_slider_move {
	uint8_t slider;
	uint8_t from;
	uint8_t to;
};

/** A LEVEL slider's output: set `target` (enum remappr_slider_target) to `value`. */
struct remappr_slider_level {
	uint8_t target;
	uint8_t value;
};

enum remappr_slider_result {
	REMAPPR_SLIDER_UNBOUND = 0, /* no TBL_SLIDER entry names this slider */
	REMAPPR_SLIDER_DONE = 1,    /* handled: steps fired, or nothing on this layer */
	REMAPPR_SLIDER_LEVEL = 2,   /* *level is the value to set (caller's thread) */
};

/**
 * Apply a slider move through the TBL_SLIDER binding for the current active
 * layer (an exact-layer entry wins over an any-layer one, as for encoders).
 * STEPS fires up / down as one complete tap per step boundary crossed between
 * `from` and `to`; LEVEL hands back the value for the caller to set, since the
 * device's own values (RGB) are not the engine's. UNBOUND when no entry names
 * the slider at all, so the caller may apply a fallback meaning. Call from the
 * engine thread like remappr_engine_key.
 */
enum remappr_slider_result remappr_engine_slider(struct remappr_engine *e,
						 const struct remappr_slider_move *mv,
						 struct remappr_slider_level *level);

/**
 * Resolve everything in flight (tap-holds, combos, macros, leaders, held
 * outputs) against the CURRENT keymap and send an all-keys-up report, without
 * swapping the keymap. Call it before decoding a new config into the pools the
 * current keymap points into: the flush reads the old behaviors and macro
 * steps, so it must run while they are still intact. remappr_engine_set_keymap()
 * runs it too; after a quiesce that second run finds nothing in flight.
 */
void remappr_engine_quiesce(struct remappr_engine *e);

/**
 * Atomically activate a new keymap (§19 config activation). Performs the
 * config-flush first — force-resolve any pending tap-hold/combo decision and
 * emit an all-keys-up report — so no behavior state straddles two configs,
 * then swaps the keymap and bumps the generation counter. Call between events
 * (the engine is single-threaded); the new keymap must outlive the engine.
 */
void remappr_engine_set_keymap(struct remappr_engine *e,
			       const struct remappr_keymap *km);

/**
 * Register the system-action sink for REMAPPR_BH_SYSTEM behaviors (reset /
 * bootloader / soft-off). Optional: until set, those behaviors are no-ops.
 */
void remappr_engine_set_system_cb(struct remappr_engine *e,
				  remappr_system_cb cb, void *user);

/**
 * Register the mouse sink for REMAPPR_BH_MOUSE behaviors. Optional: until set,
 * those behaviors are no-ops.
 */
void remappr_engine_set_mouse_cb(struct remappr_engine *e,
				 remappr_mouse_cb cb, void *user);

/** Register the output sink for REMAPPR_BH_OUTPUT behaviors. Optional. */
void remappr_engine_set_output_cb(struct remappr_engine *e,
				  remappr_output_cb cb, void *user);

/** Register the lighting sink for REMAPPR_BH_LIGHTING behaviors. Optional. */
void remappr_engine_set_lighting_cb(struct remappr_engine *e,
				    remappr_lighting_cb cb, void *user);

/** Register the base-layer persist sink for REMAPPR_BH_TO_SAVED behaviors.
 *  Optional: until set, &setbasesaved switches the base layer without persisting. */
void remappr_engine_set_base_persist_cb(struct remappr_engine *e,
					remappr_base_persist_cb cb, void *user);

/** Register the Unicode sink for REMAPPR_BH_UNICODE behaviors. Optional, and
 *  independent of the emitter below: the callback is an observer (logging, an
 *  app-specific input method), it does not replace the typed sequence. */
void remappr_engine_set_unicode_cb(struct remappr_engine *e,
				   remappr_unicode_cb cb, void *user);

/** Select the host input method the engine types a REMAPPR_BH_UNICODE codepoint
 *  with (a no-op in an image built without the Unicode family, where the mode
 *  reads REMAPPR_UNICODE_NONE). REMAPPR_UNICODE_NONE (the default) types nothing — the behavior then
 *  only reaches the sink callback, which is the pre-emitter behavior. The
 *  sequence plays through the ordinary macro player, so it occupies the single
 *  macro slot for its duration and follows the same inter-step timing. */
void remappr_engine_set_unicode_mode(struct remappr_engine *e,
				     enum remappr_unicode_mode mode);

/** The currently selected input method (REMAPPR_UNICODE_NONE when unset). */
enum remappr_unicode_mode remappr_engine_unicode_mode(const struct remappr_engine *e);

/** Register the autocorrect-state sink for REMAPPR_BH_AUTOCORRECT. Optional. */
void remappr_engine_set_autocorrect_cb(struct remappr_engine *e,
				       remappr_autocorrect_cb cb, void *user);

#if defined(CONFIG_REMAPPR_AUTOCORRECT)
/** Bind the §5.2-E autocorrect dictionary (config-blob bytes, used in place —
 *  it must outlive the engine). A dictionary that fails validation is REFUSED
 *  and leaves correction off: the matcher would stay bounds-safe, but a broken
 *  structure can only produce nonsense corrections, and silently correcting
 *  wrongly is worse than not correcting. Pass NULL/0 to unbind. */
void remappr_engine_set_autocorrect_dict(struct remappr_engine *e,
					 const uint8_t *dict, size_t len);

/** Set the autocorrect flag directly — the same state REMAPPR_BH_AUTOCORRECT
 *  toggles, for a config default or a host-side switch. Does NOT fire the sink
 *  callback: that reports the BEHAVIOR toggling, not an external set. */
void remappr_engine_set_autocorrect(struct remappr_engine *e, bool enabled);
#endif

/** Tell the engine the pointer is active (motion / scroll) for the auto
 *  mouse-layer (§5.2-B &autolayer). While the feature is enabled, the first call
 *  pushes the configured layer and arms an idle timeout; the layer pops via
 *  remappr_engine_tick once the pointer is idle past @p idle_ms (TBL_MOUSE
 *  auto_layer_timeout_ms; 0 = REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS). No-op until
 *  an &autolayer enables it. */
#if REMAPPR_BH_BUILT_AUTOLAYER
void remappr_engine_pointer_active(struct remappr_engine *e, uint32_t now_us,
				   uint16_t idle_ms);
#else
static inline void remappr_engine_pointer_active(struct remappr_engine *e, uint32_t now_us,
						 uint16_t idle_ms)
{
	(void)e;
	(void)now_us;
	(void)idle_ms;
}
#endif

/** Register the peripheral sink for REMAPPR_BH_PERIPHERAL behaviors. Optional. */
void remappr_engine_set_peripheral_cb(struct remappr_engine *e,
				      remappr_peripheral_cb cb, void *user);

#if defined(CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK)
/** Register the native-control sink (behavior-editing plan §1 button
 *  contract): a press whose cell is transparent down to the base layer calls
 *  @p cb with pressed = true, and that position's release (or a config flush)
 *  calls it with pressed = false, exactly once each. Set after every
 *  remappr_engine_init(), which clears it. */
void remappr_engine_set_native_cb(struct remappr_engine *e, remappr_native_cb cb, void *user);
#endif

#if REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL
/** Register the consumer-control sink for REMAPPR_BH_CONSUMER behaviors and
 *  §F Consumer bindings. Optional. */
void remappr_engine_set_consumer_cb(struct remappr_engine *e,
				    remappr_consumer_cb cb, void *user);

/** Hold @p usage (0 = release) for the §F action binding at @p position, merged
 *  with the keymap's held Consumer usages. Call on the engine's thread. */
void remappr_engine_binding_consumer(struct remappr_engine *e, uint16_t position,
				     uint16_t usage);
#else
static inline void remappr_engine_set_consumer_cb(struct remappr_engine *e,
						  remappr_consumer_cb cb, void *user)
{
	(void)e;
	(void)cb;
	(void)user;
}
#endif

#if REMAPPR_BH_BUILT_SYSCONTROL
/** Register the system-control sink for REMAPPR_BH_SYS_CTRL behaviors. Optional. */
void remappr_engine_set_sysctrl_cb(struct remappr_engine *e,
				   remappr_sysctrl_cb cb, void *user);
#else
static inline void remappr_engine_set_sysctrl_cb(struct remappr_engine *e,
						 remappr_sysctrl_cb cb, void *user)
{
	(void)e;
	(void)cb;
	(void)user;
}
#endif

/** Read diagnostic counters. */
static inline struct remappr_engine_stats
remappr_engine_get_stats(const struct remappr_engine *e)
{
	return e->stats;
}

#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
/** Read the hot-path cycle profile (CONFIG_REMAPPR_BEHAVIOR_PROFILE). */
static inline struct remappr_engine_profile
remappr_engine_get_profile(const struct remappr_engine *e)
{
	return e->prof;
}

/** Frequency (Hz) of the profile cycle counter, for cycles->ns conversion. */
uint32_t remappr_engine_profile_hz(void);
#endif

/** Keymap activation generation (starts at 0, bumps on each set_keymap). */
static inline uint32_t remappr_engine_generation(const struct remappr_engine *e)
{
	return e->generation;
}

/**
 * Switch the base layer at runtime (app-driven, the §18 SET_BASE_LAYER verb) —
 * the same effect as a REMAPPR_BH_TO. Rejects @p layer >= num_layers (and a
 * NULL keymap), returning false without changing state. Call between events.
 */
bool remappr_engine_set_base_layer(struct remappr_engine *e, uint8_t layer);

/** Current base layer (the layer used once the momentary stack is empty). */
static inline uint8_t remappr_engine_base_layer(const struct remappr_engine *e)
{
	return e->base_layer;
}

/**
 * Effective active layer: the top of the momentary layer stack, or the base
 * layer when nothing is pushed. Matches the engine's own keymap-lookup notion
 * (a one-shot sticky layer is not reflected here — it arms the next key only).
 */
static inline uint8_t remappr_engine_active_layer(const struct remappr_engine *e)
{
	return e->layer_depth > 0U ? e->layer_stack[e->layer_depth - 1]
				   : e->base_layer;
}

/** Number of layers in the active keymap (0 if no keymap is set). */
static inline uint8_t remappr_engine_num_layers(const struct remappr_engine *e)
{
	return e->km != NULL ? e->km->num_layers : 0U;
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BEHAVIOR_H_ */
