// Pattern check: no GoF pattern (-) — rejected — plain ztest suite for the device config store gate over the flash simulator
/*
 * Tests for the device config service (subsys/remappr/device_config) on the
 * flash simulator: which configs the store gate keeps for an image, with and
 * without the accept-missing-personality flag, what a config made for another
 * node personality must fit, the boot-time open / load that
 * hands the active config to remappr_boot_run() before it is applied, a
 * recovery boot, and the seed a fresh store gets.
 *
 * The service keeps its state for the life of an image, so each test starts a
 * new "boot": it wipes or keeps the flash and opens the store with a fresh
 * descriptor.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/capabilities.h>
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/device_config.h>

#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */

static unsigned int applied_blob;     /* apply() calls with a config */
static unsigned int applied_defaults; /* apply() calls with NULL */
static uint32_t applied_version;

static int apply(const uint8_t *blob, size_t len)
{
	if (blob == NULL) {
		applied_defaults++;
		return 0;
	}
	zassert_true(len >= REMAPPR_BLOB_HEADER_LEN, "a whole blob");
	applied_blob++;
	applied_version = sys_get_le32(&blob[8]);
	return 0;
}

/* The seed hook: a config with no personality table (what the keyboard seeds),
 * at version 1, or nothing when seed_nothing is set. */
static unsigned int seeded;
static bool seed_nothing;

static void build(struct bb *b, uint32_t ver, enum remappr_personality personality);

static int seed(uint8_t *buf, size_t cap)
{
	static struct bb b;

	seeded++;
	if (seed_nothing) {
		memset(buf, 0xA5, cap); /* the hook may scribble on the buffer */
		return 0;
	}
	build(&b, 1, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_true(b.len <= cap, "fits");
	memcpy(buf, b.buf, b.len);
	return (int)b.len;
}

/* One descriptor per boot: the service takes a new pointer as a new image. */
static struct remappr_device_config_desc boots[48];
static unsigned int boot_count;

static struct remappr_device_config_desc *boot(bool accept_missing)
{
	zassert_true(boot_count < ARRAY_SIZE(boots), "add descriptors for more boots");

	struct remappr_device_config_desc *d = &boots[boot_count++];

	*d = (struct remappr_device_config_desc){
		.info = {.schema_version = 2, .fw_minor = 1,
			 .role = REMAPPR_ROLE_NODE,
			 .personality = REMAPPR_PERSONALITY_KEYBOARD_NODE},
		.personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
		.accept_missing_personality = accept_missing,
		.tables = BIT64(REMAPPR_TBL_PERSONALITY) | BIT64(REMAPPR_TBL_LAYER) |
			  BIT64(REMAPPR_TBL_CLUSTER) | BIT64(REMAPPR_TBL_MOUSE),
		.positions = 1U, /* build()'s keymap */
		.apply = apply,
	};
	applied_blob = 0;
	applied_defaults = 0;
	applied_version = 0;
	seeded = 0;
	seed_nothing = false;
	return d;
}

/* A boot of the keyboard: lenient, seeds a fresh store, maybe in recovery. */
static struct remappr_device_config_desc *boot_kb(bool recovery)
{
	struct remappr_device_config_desc *d = boot(true);

	d->seed = seed;
	d->recovery = recovery;
	return d;
}

static void wipe(void)
{
	const struct flash_area *fa;

	zassert_ok(flash_area_open(FIXED_PARTITION_ID(config_a_partition), &fa));
	zassert_ok(flash_area_erase(fa, 0, fa->fa_size));
	flash_area_close(fa);
	zassert_ok(flash_area_open(FIXED_PARTITION_ID(config_b_partition), &fa));
	zassert_ok(flash_area_erase(fa, 0, fa->fa_size));
	flash_area_close(fa);
}

/* A table that declares UNKNOWN (0), as a role-only TBL_PERSONALITY does. */
#define PERSONALITY_TABLE_UNKNOWN 0xFFU

/* A minimal config: one LAYER table, and TBL_PERSONALITY when @p personality
 * is not UNKNOWN (PERSONALITY_TABLE_UNKNOWN: a table that declares UNKNOWN).
 * Padded to the 16-byte blob alignment, as the host pads. */
static void build(struct bb *b, uint32_t ver, enum remappr_personality personality)
{
	bb_init(b);
	bb_layer(b, 1, 1, 200, 5);
	if (personality != REMAPPR_PERSONALITY_UNKNOWN) {
		bb_table_begin(b, REMAPPR_TBL_PERSONALITY, 1);
		bb_put8(b, ((unsigned int)personality == PERSONALITY_TABLE_UNKNOWN)
				   ? (uint8_t)REMAPPR_PERSONALITY_UNKNOWN
				   : (uint8_t)personality);
		bb_table_end(b);
	}
	bb_finalize(b, 1, 1, ver);
	while ((b->len % 16U) != 0U) {
		bb_put8(b, 0); /* after the body: the decoders stop at body_len */
	}
}

static uint8_t req(uint8_t cmd, const uint8_t *arg, uint16_t arg_len)
{
	static uint8_t buf[4 + BB_CAP];
	uint8_t resp[64];

	buf[0] = cmd;
	buf[1] = 0x42;
	buf[2] = (uint8_t)(arg_len & 0xFF);
	buf[3] = (uint8_t)(arg_len >> 8);
	if (arg_len != 0U) {
		memcpy(&buf[4], arg, arg_len);
	}
	zassert_true(remappr_device_config_dispatch(buf, 4U + arg_len, resp, sizeof(resp)) >=
			     REMAPPR_CONTROL_RESP_HDR_LEN, "a reply");
	return resp[2];
}

/* Push a config through the protocol. @return the VALIDATE status when it is
 * refused there, else the COMMIT status. */
static uint8_t push_blob(const struct bb *b)
{
	zassert_equal(req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0), REMAPPR_CTRL_OK, "begin");
	zassert_equal(req(REMAPPR_CMD_WRITE_CONFIG_CHUNK, b->buf, (uint16_t)b->len),
		      REMAPPR_CTRL_OK, "chunk");

	const uint8_t v = req(REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0);

	return (v != REMAPPR_CTRL_OK) ? v : req(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0);
}

static uint8_t push(uint32_t ver, enum remappr_personality personality)
{
	static struct bb b;

	build(&b, ver, personality);
	return push_blob(&b);
}

/* A thread below the caller's priority, as the node bus is below the main loop. */
static atomic_t beats;
static void beat_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	while (true) {
		(void)atomic_inc(&beats);
		k_msleep(1);
	}
}

K_THREAD_DEFINE(beat_tid, 1024, beat_fn, NULL, NULL, NULL, 6, 0, 0);

/* A push erases a whole slot; a coordinator must keep beaconing meanwhile. */
ZTEST(device_config, test_slot_erase_lets_lower_threads_run)
{
	const struct flash_area *fa;
	const uint8_t used[16] = {0};

	wipe();
	/* A push stages into config_b on an empty store. */
	zassert_ok(flash_area_open(FIXED_PARTITION_ID(config_b_partition), &fa));
	zassert_ok(flash_area_write(fa, 0, used, sizeof(used)));
	flash_area_close(fa);
	zassert_ok(remappr_device_config_init(boot(true)));

	const int prio = k_thread_priority_get(k_current_get());

	zassert_true(prio < 6, "the caller must outrank the beating thread");

	const atomic_val_t before = atomic_get(&beats);

	zassert_equal(req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0), REMAPPR_CTRL_OK, "begin");
	zassert_true(atomic_get(&beats) - before >= 5, "starved during the erase");
	zassert_equal(k_thread_priority_get(k_current_get()), prio, "priority restored");

	/* The slot is blank now: nothing to erase. */
	const int64_t t0 = k_uptime_get();

	zassert_equal(req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0), REMAPPR_CTRL_OK, "again");
	zassert_true(k_uptime_get() - t0 < CONFIG_FLASH_SIMULATOR_MIN_ERASE_TIME_US / 1000,
		     "erased blank pages");
}

ZTEST(device_config, test_empty_store_runs_on_defaults)
{
	const uint8_t *blob;
	size_t len;

	wipe();

	const struct remappr_device_config_desc *d = boot(false);

	zassert_ok(remappr_device_config_open(d), "an empty store opens");
	zassert_equal(remappr_device_config_load(&blob, &len), -ENOENT, "nothing to load");
	zassert_equal(applied_defaults, 0U, "opening applies nothing");

	zassert_ok(remappr_device_config_init(d));
	zassert_equal(applied_defaults, 1U, "init applies the defaults");
	zassert_equal(applied_blob, 0U, "and no config");
	zassert_false(remappr_device_config_active(NULL), "no active config");
}

/* Without the flag a config must name the image: one from before
 * TBL_PERSONALITY is refused, as on the mouse and the dongle today. */
ZTEST(device_config, test_missing_personality_refused_by_default)
{
	const uint8_t *blob;
	size_t len;

	wipe();
	zassert_ok(remappr_device_config_init(boot(false)));

	zassert_not_equal(push(3, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK,
			  "a config that names no device is refused");
	zassert_equal(applied_blob, 0U, "nothing applied");
	zassert_equal(remappr_device_config_load(&blob, &len), -ENOENT, "nothing active");

	zassert_not_equal(push(5, (enum remappr_personality)PERSONALITY_TABLE_UNKNOWN),
			  REMAPPR_CTRL_OK, "nor one whose table names no device");

	zassert_equal(push(4, REMAPPR_PERSONALITY_KEYBOARD_NODE), REMAPPR_CTRL_OK,
		      "a config that names this image is kept");
	zassert_equal(applied_version, 4U, "and applied");
	zassert_ok(remappr_device_config_load(&blob, &len),
		   "a config committed after an empty boot is the active one");
	zassert_equal(sys_get_le32(&blob[8]), 4U, "at its version");
}

/* With the flag (the keyboard: shipped devices hold configs without the
 * table) a config that names no device is this image's own. One of another
 * class is still refused. */
ZTEST(device_config, test_missing_personality_accepted_with_flag)
{
	uint32_t ver = 0;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));

	zassert_equal(push(5, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK,
		      "a config without the table is kept");
	zassert_equal(applied_blob, 1U, "applied once");
	zassert_equal(applied_version, 5U, "the pushed config");
	zassert_true(remappr_device_config_active(&ver), "active");
	zassert_equal(ver, 5U, "at its version");

	zassert_not_equal(push(6, REMAPPR_PERSONALITY_DONGLE), REMAPPR_CTRL_OK,
			  "a dongle config is not a node's, flag or not");
	zassert_not_equal(push(6, REMAPPR_PERSONALITY_RECOVERY), REMAPPR_CTRL_OK,
			  "nor may a config declare recovery");
	zassert_not_equal(push(6, (enum remappr_personality)15), REMAPPR_CTRL_OK,
			  "nor a personality this firmware does not know");
	zassert_true(remappr_device_config_active(&ver), "the old config stays active");
	zassert_equal(ver, 5U, "unchanged");

	zassert_equal(push(7, REMAPPR_PERSONALITY_KEYBOARD_NODE), REMAPPR_CTRL_OK,
		      "a config that names this image is kept too");
	zassert_equal(applied_version, 7U, "and applied");

	zassert_equal(push(8, (enum remappr_personality)PERSONALITY_TABLE_UNKNOWN),
		      REMAPPR_CTRL_OK, "a table that names no device is this image's too");
	zassert_equal(applied_version, 8U, "and applied");
}

/* The next boot: the store is opened and the active config handed to the boot
 * path BEFORE anything is applied; init then applies it without opening the
 * store a second time. */
ZTEST(device_config, test_boot_loads_before_it_applies)
{
	const uint8_t *blob;
	size_t len;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	zassert_equal(push(9, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK, "stored");

	const struct remappr_device_config_desc *d = boot(true); /* reboot */

	zassert_ok(remappr_device_config_open(d));
	zassert_ok(remappr_device_config_load(&blob, &len), "the boot path gets the config");
	zassert_equal(sys_get_le32(&blob[8]), 9U, "the stored one");
	zassert_ok(remappr_blob_validate(blob, len, NULL), "whole and valid");
	zassert_equal(applied_blob + applied_defaults, 0U, "nothing applied yet");

	zassert_ok(remappr_device_config_open(d), "opening again is a no-op");
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(applied_blob, 1U, "init applies the stored config");
	zassert_equal(applied_version, 9U, "the same one");
}

/* The flag is the image's, checked on every boot: a strict image does not
 * keep a config a lenient one stored. */
ZTEST(device_config, test_stored_config_regated_on_boot)
{
	const uint8_t *blob;
	size_t len;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	zassert_equal(push(11, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK, "stored");

	const struct remappr_device_config_desc *d = boot(false); /* strict image */

	zassert_ok(remappr_device_config_open(d));
	zassert_equal(remappr_device_config_load(&blob, &len), -ENOENT,
		      "a config that names no device is not this image's");
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(applied_defaults, 1U, "it runs on the defaults");
}

/* A fresh store gets the image's seed, stored but not applied (the image runs
 * the same settings as its defaults); the next boot runs it. */
ZTEST(device_config, test_fresh_store_is_seeded)
{
	const uint8_t *blob;
	size_t len;

	wipe();
	zassert_ok(remappr_device_config_init(boot_kb(false)));
	zassert_equal(seeded, 1U, "the seed hook ran");
	zassert_equal(applied_defaults, 1U, "on the defaults");
	zassert_equal(applied_blob, 0U, "the seed is not applied");
	zassert_ok(remappr_device_config_load(&blob, &len), "the seed is active");
	zassert_equal(sys_get_le32(&blob[8]), 1U, "as config v1");
	zassert_ok(remappr_blob_validate(blob, len, NULL), "whole and valid");

	zassert_ok(remappr_device_config_init(boot_kb(false))); /* reboot */
	zassert_equal(seeded, 0U, "a store with a config is not seeded");
	zassert_equal(applied_blob, 1U, "the seed is the stored config now");
	zassert_equal(applied_version, 1U, "v1");
}

/* A seed that stores nothing leaves the store as it was, though the hook wrote
 * into the store's buffer. */
ZTEST(device_config, test_empty_seed_stores_nothing)
{
	const uint8_t *blob;
	size_t len;

	wipe();

	struct remappr_device_config_desc *d = boot_kb(false);

	seed_nothing = true;
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(seeded, 1U, "asked");
	zassert_equal(remappr_device_config_load(&blob, &len), -ENOENT, "nothing stored");
	zassert_equal(push(2, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK,
		      "the store still takes a config");
}

/* A stored config the image refuses is never seeded over: it is most likely
 * the user's, from another firmware. */
ZTEST(device_config, test_refused_config_not_seeded_over)
{
	const uint8_t *blob;
	size_t len;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	zassert_equal(push(12, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK, "stored");

	/* A strict image with a seed: refuses the config, must not replace it. */
	struct remappr_device_config_desc *d = boot(false);

	d->seed = seed;
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(seeded, 0U, "no seed over a stored config");
	zassert_equal(applied_defaults, 1U, "on the defaults");

	zassert_ok(remappr_device_config_init(boot(true))); /* the lenient image again */
	zassert_ok(remappr_device_config_load(&blob, &len), "the config survived");
	zassert_equal(sys_get_le32(&blob[8]), 12U, "unchanged");
}

/* Recovery: the stored config is the suspect, so it is not applied and nothing
 * is seeded; the store still takes a new config, which COMMIT applies. */
ZTEST(device_config, test_recovery_skips_the_stored_config)
{
	wipe();
	zassert_ok(remappr_device_config_init(boot_kb(false)));
	zassert_equal(push(20, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK, "stored");

	zassert_ok(remappr_device_config_init(boot_kb(true))); /* reboot in recovery */
	zassert_equal(applied_blob, 0U, "the stored config does not run");
	zassert_equal(applied_defaults, 1U, "the defaults do");
	zassert_true(remappr_device_config_active(NULL), "it stays stored");

	zassert_equal(push(21, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK,
		      "a host can push a new one");
	zassert_equal(applied_version, 21U, "which COMMIT applies");

	wipe();
	zassert_ok(remappr_device_config_init(boot_kb(true)));
	zassert_equal(seeded, 0U, "recovery seeds nothing");
}

/* The image's push check: it lacks whatever a config from v20 on uses. */
static int refuse_from_v20(const uint8_t *blob, size_t len)
{
	ARG_UNUSED(len);
	return sys_get_le32(&blob[8]) >= 20U ? REMAPPR_CONFIG_ERR_CAPABILITY : 0;
}

ZTEST(device_config, test_push_check_refuses_a_host_push)
{
	wipe();

	struct remappr_device_config_desc *d = boot(true);

	d->check_push = refuse_from_v20;
	zassert_ok(remappr_device_config_init(d));
	zassert_not_equal(push(20, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK, "refused");
	zassert_equal(applied_blob, 0U);
	zassert_equal(push(11, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 11U);
}

/* A config stored by an earlier firmware loads even though this one would refuse
 * it as a new push (a behavior update: its missing keys do nothing). */
ZTEST(device_config, test_push_check_skips_a_stored_config)
{
	const uint8_t *blob;
	size_t len;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	zassert_equal(push(20, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK, "stored");

	struct remappr_device_config_desc *d = boot(true);

	d->check_push = refuse_from_v20;
	zassert_ok(remappr_device_config_open(d));
	zassert_ok(remappr_device_config_load(&blob, &len));
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(applied_blob, 1U);
	zassert_equal(applied_version, 20U);
}

/* A coordinator's config loads like a stored one. */
ZTEST(device_config, test_push_check_skips_a_synced_config)
{
	static struct bb b;

	wipe();

	struct remappr_device_config_desc *d = boot(true);

	d->check_push = refuse_from_v20;
	zassert_ok(remappr_device_config_init(d));
	build(&b, 21, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_ok(remappr_device_config_adopt(b.buf, b.len));
	zassert_equal(applied_version, 21U);
	/* The flag ends with the adopt: a host push is checked again. */
	zassert_not_equal(push(22, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 21U);
}

/* ---- a config made for another node personality (composable-node §3.6) ----- */

#define NO_TABLE 0xFFFFU

/* A keymap of @p positions, declared @p p's, plus an empty table @p extra. */
static const struct bb *other(uint32_t ver, enum remappr_personality p, uint16_t positions,
			      uint16_t extra)
{
	static struct bb b;

	bb_init(&b);
	bb_personality(&b, (uint8_t)p);
	if (positions != 0U) {
		bb_layer(&b, 1, positions, 200, 5);
	}
	if (extra != NO_TABLE) {
		bb_table_begin(&b, extra, 1);
		bb_put16(&b, 0);
		bb_table_end(&b);
	}
	bb_finalize(&b, 1, 1, ver);
	while ((b.len % 16U) != 0U) {
		bb_put8(&b, 0);
	}
	return &b;
}

ZTEST(device_config, test_other_personality_accepted_when_applicable)
{
	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));

	zassert_equal(push(5, REMAPPR_PERSONALITY_MOUSE_NODE), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 5U);
	zassert_equal(push(6, REMAPPR_PERSONALITY_JOYSTICK_NODE), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 6U);
	zassert_equal(push_blob(other(7, REMAPPR_PERSONALITY_MOUSE_NODE, 0, NO_TABLE)),
		      REMAPPR_CTRL_OK, "whether a keymap is needed is the image's check");

	zassert_ok(remappr_device_config_init(boot(true))); /* reboot */
	zassert_equal(applied_blob, 1U, "it loads as the stored config");
	zassert_equal(applied_version, 7U);
}

ZTEST(device_config, test_other_personality_refused_for_a_table_not_applied)
{
	const uint16_t lacking[] = {REMAPPR_TBL_JOYSTICK, REMAPPR_TBL_DONGLE,
				    63, 64, 64 + REMAPPR_TBL_LAYER, 0x8001};

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	for (size_t i = 0; i < ARRAY_SIZE(lacking); i++) {
		zassert_not_equal(push_blob(other(5, REMAPPR_PERSONALITY_MOUSE_NODE, 1,
						  lacking[i])),
				  REMAPPR_CTRL_OK, "table %u", lacking[i]);
	}
	zassert_equal(applied_blob, 0U);

	/* The image's own config is taken as before: the table does nothing. */
	zassert_equal(push_blob(other(5, REMAPPR_PERSONALITY_KEYBOARD_NODE, 1,
				      REMAPPR_TBL_JOYSTICK)), REMAPPR_CTRL_OK);
	zassert_equal(push_blob(other(6, REMAPPR_PERSONALITY_UNKNOWN, 1,
				      REMAPPR_TBL_JOYSTICK)), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 6U);
}

/* The image reads TBL_MOUSE, but a sensor resolution needs a sensor. */
ZTEST(device_config, test_other_personality_refused_for_missing_hardware)
{
	static struct bb b;

	for (int sensor = 0; sensor <= 1; sensor++) {
		struct remappr_device_config_desc *d = boot(true);

		wipe();
		d->info.hw_caps = (sensor != 0) ? REMAPPR_CAP_POINTER : 0U;
		zassert_ok(remappr_device_config_init(d));
		bb_init(&b);
		bb_personality(&b, REMAPPR_PERSONALITY_MOUSE_NODE);
		bb_mouse(&b, 1600, 0, 0, NULL, 0);
		bb_finalize(&b, 1, 1, 5);
		while ((b.len % 16U) != 0U) {
			bb_put8(&b, 0);
		}
		zassert_equal(push_blob(&b) == REMAPPR_CTRL_OK, sensor != 0);
	}
}

ZTEST(device_config, test_other_personality_refused_for_another_geometry)
{
	const struct remappr_cluster_side sides[] = {{.side = 0, .rows = 1, .cols = 1},
						     {.side = 1, .rows = 1, .cols = 2}};
	static struct bb b;
	struct remappr_device_config_desc *d;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	zassert_not_equal(push_blob(other(5, REMAPPR_PERSONALITY_MOUSE_NODE, 2, NO_TABLE)),
			  REMAPPR_CTRL_OK, "two keys on a node of one");
	/* The image's own: as before, a cluster keymap may be larger. */
	zassert_equal(push_blob(other(5, REMAPPR_PERSONALITY_KEYBOARD_NODE, 2, NO_TABLE)),
		      REMAPPR_CTRL_OK);

	/* A side map with a side of this node's size covers a larger keymap. */
	bb_init(&b);
	bb_personality(&b, REMAPPR_PERSONALITY_MOUSE_NODE);
	bb_layer(&b, 1, 3, 200, 5);
	bb_cluster_v2(&b, NULL, 0, sides, ARRAY_SIZE(sides));
	bb_finalize(&b, 1, 1, 6);
	while ((b.len % 16U) != 0U) {
		bb_put8(&b, 0);
	}
	zassert_equal(push_blob(&b), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 6U);

	/* A stored one is held to the geometry too: the node may have been
	 * another device before this firmware. */
	d = boot(true);
	d->positions = 9U;
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(applied_version, 5U, "the other slot's, which is the image's own");
}

/* A table the image no longer applies does not cost it a stored or synced config. */
ZTEST(device_config, test_other_personality_stored_and_synced_configs_load)
{
	struct remappr_device_config_desc *d;
	const struct bb *b;

	wipe();
	zassert_ok(remappr_device_config_init(boot(true)));
	zassert_equal(push(5, REMAPPR_PERSONALITY_MOUSE_NODE), REMAPPR_CTRL_OK);

	d = boot(true);
	d->tables = 0U;
	zassert_ok(remappr_device_config_init(d));
	zassert_equal(applied_version, 5U, "stored");
	b = other(6, REMAPPR_PERSONALITY_MOUSE_NODE, 1, REMAPPR_TBL_JOYSTICK);
	zassert_ok(remappr_device_config_adopt(b->buf, b->len));
	zassert_equal(applied_version, 6U, "synced");
	b = other(7, REMAPPR_PERSONALITY_DONGLE, 1, NO_TABLE);
	zassert_equal(remappr_device_config_adopt(b->buf, b->len), -ENODEV, "a dongle's");
	zassert_not_equal(push(8, REMAPPR_PERSONALITY_MOUSE_NODE), REMAPPR_CTRL_OK,
			  "a push is held to the tables again");
}

ZTEST(device_config, test_dongle_takes_only_its_own)
{
	struct remappr_device_config_desc *d = boot(false);

	wipe();
	d->personality = REMAPPR_PERSONALITY_DONGLE;
	zassert_ok(remappr_device_config_init(d));
	zassert_not_equal(push(5, REMAPPR_PERSONALITY_KEYBOARD_NODE), REMAPPR_CTRL_OK);
	zassert_not_equal(push(5, REMAPPR_PERSONALITY_MOUSE_NODE), REMAPPR_CTRL_OK);
	zassert_not_equal(push(5, REMAPPR_PERSONALITY_JOYSTICK_NODE), REMAPPR_CTRL_OK);
	zassert_not_equal(push(5, REMAPPR_PERSONALITY_RECOVERY), REMAPPR_CTRL_OK);
	zassert_not_equal(push(5, REMAPPR_PERSONALITY_UNKNOWN), REMAPPR_CTRL_OK);
	zassert_equal(push(5, REMAPPR_PERSONALITY_DONGLE), REMAPPR_CTRL_OK);
	zassert_equal(applied_version, 5U);
}

/* ---- a cluster coordinator's config on a module of 17 keys (§5.5) --------- */

#define MODULE_KEYS 17U

/* A keyboard config: @p layers of @p positions keys, all the same behavior. */
static void build_kb(struct bb *b, uint32_t ver, uint16_t layers, uint16_t positions)
{
	uint16_t idx[256] = {0};

	zassert_true((uint32_t)layers * positions <= ARRAY_SIZE(idx), "fits");
	bb_init(b);
	bb_layer(b, layers, positions, 200, 5);
	(void)bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, 4, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, idx, (uint32_t)layers * positions);
	bb_finalize(b, 1, 1, ver);
	while ((b->len % 16U) != 0U) {
		bb_put8(b, 0);
	}
}

/* The keyboard's apply: its decode may still refuse what the gate passed. */
static struct remappr_behavior mod_behaviors[4];
static struct remappr_behavior mod_cells[4U * MODULE_KEYS];
static struct remappr_keymap mod_km;

static int module_apply(const uint8_t *blob, size_t len)
{
	const struct remappr_config_pools pools = {
		.behaviors = mod_behaviors, .behaviors_cap = ARRAY_SIZE(mod_behaviors),
		.cells = mod_cells, .cells_cap = ARRAY_SIZE(mod_cells),
	};

	if (blob != NULL &&
	    remappr_config_decode_keymap(blob, len, &pools, &mod_km) != REMAPPR_CONFIG_OK) {
		return -EINVAL;
	}
	return apply(blob, len);
}

static bool syncing; /* the config offered is the coordinator's */

static int module_check(const uint8_t *blob, size_t len)
{
	const int rc = remappr_config_check_keyboard(blob, len);

	/* The keyboard asks this of a coordinator's config only (kb_config.c). */
	return (rc != 0 || !syncing) ? rc
				     : remappr_config_check_geometry(blob, len, MODULE_KEYS, 80U);
}

static int sync_config(const struct bb *b)
{
	syncing = true;
	const int rc = remappr_device_config_adopt(b->buf, b->len);

	syncing = false;
	return rc;
}

/* A module running its own 17-key config, v5. */
static void module_boot(void)
{
	static struct bb b;
	struct remappr_device_config_desc *d;

	wipe();
	d = boot(true);
	d->check = module_check;
	d->apply = module_apply;
	zassert_ok(remappr_device_config_init(d));
	build_kb(&b, 5, 1, MODULE_KEYS);
	zassert_ok(remappr_device_config_adopt(b.buf, b.len));
	zassert_equal(applied_version, 5U);
}

static void expect_own_config(void)
{
	uint32_t ver = 0;

	zassert_true(remappr_device_config_active(&ver), "a config is stored");
	zassert_equal(ver, 5U, "its own is still the stored one (v%u is)", ver);
	zassert_equal(applied_version, 5U, "and the one it runs");
	zassert_equal(mod_km.num_positions, MODULE_KEYS, "with its own keys");
}

ZTEST(device_config, test_module_refuses_a_config_of_another_geometry)
{
	static struct bb b;

	module_boot();
	build_kb(&b, 9, 1, 80);
	zassert_equal(sync_config(&b), -EBADMSG);
	expect_own_config();
	/* One its pools could hold is still not its own. */
	build_kb(&b, 10, 1, 40);
	zassert_equal(sync_config(&b), -EBADMSG);
	expect_own_config();
	/* Its own geometry syncs as before. */
	build_kb(&b, 11, 2, MODULE_KEYS);
	zassert_ok(sync_config(&b));
	zassert_equal(applied_version, 11U);
}

/* Its key count, but more layers than its pools hold: only the decode sees it,
 * after the commit, which must then not cost the module its own config. */
ZTEST(device_config, test_adopt_that_fails_to_apply_keeps_the_old_config)
{
	static struct bb b;

	module_boot();
	build_kb(&b, 9, 5, MODULE_KEYS);
	zassert_equal(sync_config(&b), -EBADMSG);
	expect_own_config();
}

ZTEST_SUITE(device_config, NULL, NULL, NULL, NULL, NULL);
