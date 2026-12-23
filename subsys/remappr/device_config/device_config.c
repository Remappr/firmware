/*
 * Remappr device config service (see remappr/device_config.h): the flash config
 * store, gated on what the image can apply, plus a control core whose COMMIT
 * applies the new config through the image's apply().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
#include <remappr/config_consumer.h>
#endif
#include <remappr/byte_order.h>
#include <remappr/capabilities.h>
#include <remappr/config_blob.h>
#include <remappr/config_store.h>
#include <remappr/control_contributor.h>
#include <remappr/device_config.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
#include <remappr/diagnostics_svc.h>
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h>
#endif
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h> /* identity Feature report (usb-ids-plan §8.2) */
#include <remappr/device_runtime.h> /* identity link-busy flag */
#endif

LOG_MODULE_REGISTER(remappr_devcfg, CONFIG_REMAPPR_DEVICE_CONFIG_LOG_LEVEL);

/* Largest legacy (flat) reply: one 64-byte control report. */
#define LEGACY_REPLY_CAP 64U

/* The store reads a whole blob into this buffer, so it caps the config size and
 * is what GET_LIMITS reports as max_config_bytes. */
static uint8_t scratch[CONFIG_REMAPPR_DEVICE_CONFIG_MAX_BYTES] __aligned(4);

/* The buffer fits one config slot: the slots are sized to it, not to the chip
 * (memory sweep 2026-11 #10). A buffer as large as the slot takes the slot less
 * the store's trailer (remappr_config_store_capacity()). */
BUILD_ASSERT(CONFIG_REMAPPR_DEVICE_CONFIG_MAX_BYTES <= FIXED_PARTITION_SIZE(config_a_partition),
	     "CONFIG_REMAPPR_DEVICE_CONFIG_MAX_BYTES is larger than a config slot");
static struct remappr_config_store store;
static struct remappr_control control;
static const struct remappr_device_config_desc *desc;
/* The active config is the one the image runs on (false: on the defaults). */
static bool config_applied;
/* What opening the store returned (REMAPPR_STORE_*); valid once desc is set. */
static int store_rc;
/* The control core is initialized (remappr_device_config_init() ran). */
static bool control_ready;

static void apply_defaults(void)
{
	config_applied = false;
	(void)desc->apply(NULL, 0);
#if defined(CONFIG_REMAPPR_PART)
	(void)remappr_part_config_apply(NULL, 0);
#endif
#if defined(CONFIG_REMAPPR_POWER)
	remappr_power_svc_config_apply(NULL, 0);
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
	remappr_config_consumers_apply(NULL, 0);
#endif
}

/* A config's tables: the image's own, then the ones every image shares (the
 * sensors' TBL_SENSOR, sensor-settings plan §4; TBL_POWER). */
static int check_all(const uint8_t *blob, size_t len)
{
	int rc = (desc->check != NULL) ? desc->check(blob, len) : 0;

#if defined(CONFIG_REMAPPR_PART)
	rc = (rc != 0) ? rc : remappr_part_config_check(blob, len);
#endif
#if defined(CONFIG_REMAPPR_POWER)
	rc = (rc != 0) ? rc : remappr_power_svc_config_check(blob, len);
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
	rc = (rc != 0) ? rc : remappr_config_consumers_check(blob, len);
#endif
	return rc;
}

static int apply_all(const uint8_t *blob, size_t len)
{
	int rc = desc->apply(blob, len);

#if defined(CONFIG_REMAPPR_PART)
	rc = (rc != 0) ? rc : remappr_part_config_apply(blob, len);
#endif
#if defined(CONFIG_REMAPPR_POWER)
	if (rc == 0) {
		remappr_power_svc_config_apply(blob, len);
	}
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
	if (rc == 0) {
		remappr_config_consumers_apply(blob, len);
	}
#endif
	return rc;
}

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
/* GET_DIAGNOSTICS source (§20): the config from the store, the stack of the
 * thread that dispatches control frames, uptime and reset cause from the kernel,
 * role and personality from the image's identity, and the link if it has one. */
static int diag_fill(void *user, struct remappr_diagnostics *out)
{
	ARG_UNUSED(user);

	uint8_t link = REMAPPR_DIAG_LINK_DOWN;
	struct remappr_diag_sources src = {
		.store = &store,
		.watch_thread = k_current_get(),
	};

	if (desc->link_up != NULL) {
		link = desc->link_up() ? REMAPPR_DIAG_LINK_UP : REMAPPR_DIAG_LINK_DOWN;
		src.link_state = &link;
	}
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	src.safe = remappr_safe_mode_retained_backend();
#endif
	remappr_diagnostics_collect(&src, out);
	out->safe_mode = desc->recovery;
	out->role = desc->info.role;
	out->personality = desc->info.personality;
	out->config_present = remappr_config_store_has_active(&store);
	out->config_valid = config_applied;
	return 0;
}
#endif

/* The class guard: the config declares this image's personality, none
 * (accept_missing_personality), or on a node another node's: @p other, for
 * check_other(). */
static int check_device(const uint8_t *blob, size_t len, bool *other)
{
	enum remappr_personality p;
	int rc = remappr_config_decode_personality(blob, len, &p); /* absent: UNKNOWN */

	*other = false;
	if (rc != REMAPPR_CONFIG_OK || p == desc->personality) {
		return rc;
	}
	if (p == REMAPPR_PERSONALITY_UNKNOWN) {
		return desc->accept_missing_personality ? REMAPPR_CONFIG_OK
							: REMAPPR_CONFIG_ERR_MISSING;
	}
	/* DONGLE is not a known one: it is no node's. */
	*other = IS_ENABLED(CONFIG_REMAPPR_DEVICE_CONFIG_PUSH_CHECK) &&
		 remappr_personality_is_known(p) && p != REMAPPR_PERSONALITY_RECOVERY &&
		 desc->personality != REMAPPR_PERSONALITY_DONGLE;
	return *other ? REMAPPR_CONFIG_OK : REMAPPR_CONFIG_ERR_DEVICE;
}

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG_PUSH_CHECK)
/* A cluster coordinator's config is being adopted: it loads like a stored one. */
static bool adopting;

/* A config made for another node personality: its keymap must be for this node's
 * keys, and a host's new one may hold only what this image applies. (In one of
 * its own, a table the image lacks does nothing.) */
static int check_other(const uint8_t *blob, size_t len, bool staged)
{
	/* Bindings are the image's own check's: a coordinator binds its members'. */
	const struct remappr_capabilities caps = {
		.bits = desc->info.hw_caps | REMAPPR_CAP_ENCODERS | REMAPPR_CAP_SLIDERS,
	};
	struct remappr_blob_iter it;
	const uint8_t *data;
	uint32_t dlen;
	uint16_t id;
	uint16_t ver;

	const int rc = remappr_config_check_geometry(blob, len, desc->positions, 0U);

	/* No keymap: the image's own check says whether it needs one. */
	if ((rc != REMAPPR_CONFIG_OK && rc != REMAPPR_CONFIG_ERR_MISSING) || !staged) {
		return (rc == REMAPPR_CONFIG_ERR_MISSING) ? REMAPPR_CONFIG_OK : rc;
	}
	remappr_blob_iter_init(&it, blob, len);
	while (remappr_blob_iter_next(&it, &id, &ver, &data, &dlen)) {
		if (id >= 64U || (desc->tables & BIT64(id)) == 0U) {
			return REMAPPR_CONFIG_ERR_CAPABILITY;
		}
	}
	return remappr_caps_validate_blob(blob, len, &caps, NULL);
}

/* What a config must pass beyond its class and tables. A coordinator's config
 * passes: the image's check judged its geometry, with the parent's. */
static int check_fit(const uint8_t *blob, size_t len, bool other, bool staged)
{
	if (adopting) {
		return 0;
	}
	const int rc = other ? check_other(blob, len, staged) : REMAPPR_CONFIG_OK;

	return (rc != 0 || !staged || desc->check_push == NULL) ? rc
								 : desc->check_push(blob, len);
}
#define SET_ADOPTING(on) (adopting = (on))
#else
static inline int check_fit(const uint8_t *blob, size_t len, bool other, bool staged)
{
	ARG_UNUSED(other);
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	ARG_UNUSED(staged);
	return 0;
}
#define SET_ADOPTING(on) ((void)0)
#endif

/* Store gate: keep only a config of this image's class whose tables the image
 * can apply (a host's new config: and its push check). */
static int accept_for_this_device(void *user, const uint8_t *blob, size_t len, bool staged)
{
	ARG_UNUSED(user);

	bool other;
	int rc = check_device(blob, len, &other);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Config v%u refused: not for this device (%d)",
			rd_u32(&blob[8]), rc);
		return rc;
	}
	rc = check_all(blob, len);
	rc = (rc != 0) ? rc : check_fit(blob, len, other, staged);
	if (rc != 0) {
		LOG_WRN("Config v%u refused: bad table (%d)", rd_u32(&blob[8]), rc);
	}
	return rc;
}

/* COMMIT hook: the store already holds the new config as active, and the gate
 * passed it. If applying still fails, run on the defaults — what the next boot
 * would do with this config — rather than on a mix of old and new. */
static int activate(void *user, const uint8_t *blob, size_t len)
{
	ARG_UNUSED(user);

	int rc = apply_all(blob, len);

	if (rc != 0) {
		LOG_WRN("Config v%u not applied (%d); using defaults",
			rd_u32(&blob[8]), rc);
		apply_defaults();
		return rc;
	}
	config_applied = true;
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* A freshly committed config is presumed good: clear any boot-counter trip,
	 * so a host re-flash exits recovery on the next boot. If this one is bad
	 * too, the counter simply re-trips. */
	(void)remappr_safe_mode_mark_good(remappr_safe_mode_retained_backend(),
					  rd_u32(&blob[8]));
#endif
	LOG_INF("Config v%u applied", rd_u32(&blob[8]));
	return 0;
}

/* Scan the slots and pick the newest config the gate keeps. */
static int store_scan(void)
{
	return remappr_config_store_init_ex(&store, remappr_config_store_flash_backend(),
					    scratch, sizeof(scratch),
					    accept_for_this_device, NULL);
}

/* A store that holds no config at all gets the image's first one (desc->seed),
 * stored but not applied: the image already runs the same settings as its
 * defaults. A stored config the image refuses is kept, never overwritten: it is
 * most likely the user's, from another firmware version, and re-flashing that
 * firmware is the way back to it. */
static void seed_store(void)
{
	if (desc->seed == NULL) {
		return;
	}
	if (remappr_config_store_has_stored_blob(&store)) {
		LOG_WRN("Stored config not usable by this firmware; running the defaults "
			"and keeping the stored config");
		return;
	}
	/* The scratch holds no config here, so the seed is encoded in place:
	 * staging streams it to flash and the commit loads it back. */
	int n = desc->seed(scratch, sizeof(scratch));

	if (n <= 0) {
		(void)store_scan(); /* the seed may have written over the scratch */
		return;
	}
	/* Padded to the blob alignment the host pads to (the flash block size on
	 * some chips); the decoders stop at body_len. */
	size_t padded = ROUND_UP((size_t)n, REMAPPR_CONTROL_BLOB_ALIGN);

	if (padded > sizeof(scratch)) {
		LOG_WRN("Seed config too large (%zu B); store left empty", padded);
		(void)store_scan();
		return;
	}
	memset(&scratch[n], 0, padded - (size_t)n);

	int rc = remappr_config_store_stage_begin(&store);

	rc = (rc != REMAPPR_STORE_OK) ? rc
				      : remappr_config_store_stage_write(&store, scratch, padded);
	rc = (rc != REMAPPR_STORE_OK) ? rc : remappr_config_store_commit(&store);
	if (rc != REMAPPR_STORE_OK) {
		LOG_WRN("Seed config not stored (%d)", rc);
		(void)store_scan();
		return;
	}
	LOG_INF("Seeded config v%u (%d bytes)", store.active_version, n);
}

int remappr_device_config_open(const struct remappr_device_config_desc *d)
{
	if (desc == d) {
		return (store_rc == REMAPPR_STORE_OK || store_rc == REMAPPR_STORE_ERR_NO_ACTIVE)
			       ? 0 : -EIO; /* already open */
	}
	desc = d;
#if defined(CONFIG_REMAPPR_PART)
	/* Before the store gate checks a config against the sensors, and before
	 * one is applied, so the sensors' defaults are the hardware's and the
	 * board's, not a config's. */
	(void)remappr_part_start();
#endif
	store_rc = store_scan();
	return (store_rc == REMAPPR_STORE_OK || store_rc == REMAPPR_STORE_ERR_NO_ACTIVE) ? 0
											   : -EIO;
}

int remappr_device_config_load(const uint8_t **blob, size_t *len)
{
	/* The store's state now, not at open: a COMMIT or a seed may have made a
	 * config active since. */
	if (desc == NULL || remappr_config_store_active(&store, blob, len) != REMAPPR_STORE_OK) {
		return -ENOENT;
	}
	return 0;
}

int remappr_device_config_adopt(const uint8_t *blob, size_t len)
{
	if (desc == NULL || !control_ready) {
		return -EIO;
	}
	/* Stored padded to the blob alignment, as a host pads its push: the
	 * flash takes whole write blocks; the decoders stop at body_len. */
	const size_t padded = ROUND_UP(len, REMAPPR_CONTROL_BLOB_ALIGN);

	if (padded > remappr_config_store_capacity(&store)) {
		return -EFBIG;
	}
	bool other;

	if (check_device(blob, len, &other) != REMAPPR_CONFIG_OK) {
		return -ENODEV;
	}
	if (check_all(blob, len) != 0) {
		return -EBADMSG;
	}
	/* shortcut: a host mid WRITE_CONFIG_CHUNK loses its staging to this and
	 * its COMMIT fails; the host retries. Lock the staging slot if that bites. */
	const size_t whole = ROUND_DOWN(len, REMAPPR_CONTROL_BLOB_ALIGN);
	uint8_t tail[REMAPPR_CONTROL_BLOB_ALIGN] = {0};
	int rc = remappr_config_store_stage_begin(&store);

	SET_ADOPTING(true);
	memcpy(tail, &blob[whole], len - whole);
	rc = (rc != REMAPPR_STORE_OK || whole == 0U)
		     ? rc : remappr_config_store_stage_write(&store, blob, whole);
	rc = (rc != REMAPPR_STORE_OK || padded == whole)
		     ? rc : remappr_config_store_stage_write(&store, tail, padded - whole);
	rc = (rc != REMAPPR_STORE_OK) ? rc : remappr_config_store_commit(&store);
	SET_ADOPTING(false);
	if (rc != REMAPPR_STORE_OK) {
		(void)remappr_config_store_rollback(&store);
		LOG_WRN("Config v%u not stored (%d)", rd_u32(&blob[8]), rc);
		return -EIO;
	}

	const uint8_t *buf;
	size_t n;

	if (remappr_config_store_active(&store, &buf, &n) != REMAPPR_STORE_OK) {
		return -EIO;
	}
	if (activate(NULL, buf, n) == 0) {
		return 0;
	}
	/* As the control core does for a failed COMMIT: back to the config that
	 * worked, in the store and running. */
	(void)remappr_config_store_revert_commit(&store);
	if (remappr_config_store_active(&store, &buf, &n) == REMAPPR_STORE_OK) {
		(void)activate(NULL, buf, n);
	}
	return -EBADMSG;
}

#if defined(CONFIG_REMAPPR_CONTROL_USB)
/* The USB control interface's identity Feature report, from this image's core. */
static int usb_identity(uint8_t *out, size_t cap)
{
	return remappr_control_identity(&control, out, cap,
					remappr_device_runtime_link_busy(REMAPPR_DEVICE_RUNTIME_USB));
}
#endif

int remappr_device_config_init(const struct remappr_device_config_desc *d)
{
	const uint8_t *buf;
	size_t len;

	(void)remappr_device_config_open(d);

	int rc = store_rc;

	remappr_control_init(&control, &d->info, &store, activate, NULL);
	control_ready = true;
#if defined(CONFIG_REMAPPR_CONTROL_USB)
	remappr_control_usb_set_identity(usb_identity);
#endif
	/* Every service this image builds wires its own verbs: the parts, the
	 * host values, the radio link (error counters, unpair), the lights. */
	remappr_control_contributors_wire(&control);
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
	remappr_control_set_diag_source(&control, diag_fill, NULL);
#endif

	if (d->recovery) {
		remappr_control_set_identity_flags(&control, 1U << REMAPPR_WIRE_IDF_SAFE_MODE);
		LOG_WRN("Recovery: stored config not applied; using defaults");
		apply_defaults();
		return (rc == REMAPPR_STORE_OK || rc == REMAPPR_STORE_ERR_NO_ACTIVE) ? 0 : -EIO;
	}
	if (rc == REMAPPR_STORE_ERR_NO_ACTIVE) {
		LOG_INF("No stored config; using defaults");
		apply_defaults();
		seed_store();
		return 0;
	}
	if (rc != REMAPPR_STORE_OK ||
	    remappr_config_store_active(&store, &buf, &len) != REMAPPR_STORE_OK) {
		LOG_ERR("Config store unreadable (%d); using defaults", rc);
		apply_defaults();
		seed_store();
		return -EIO;
	}
	if (apply_all(buf, len) != 0) {
		LOG_WRN("Stored config v%u not applied; using defaults",
			rd_u32(&buf[8]));
		apply_defaults();
		seed_store(); /* keeps it: a stored config is never overwritten */
		return 0;
	}
	config_applied = true;
	LOG_INF("Stored config v%u applied", rd_u32(&buf[8]));
	return 0;
}

size_t remappr_device_config_dispatch(const uint8_t *req, size_t len,
				      uint8_t *resp, size_t resp_cap)
{
	if (!control_ready || len == 0U) {
		return 0; /* not initialized: the caller answers ERR_CMD itself */
	}
	if (req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		return remappr_control_dispatch_universal(&control, req, len, resp,
							  resp_cap);
	}
	/* A legacy reply is one frame: the host never reassembles one. */
	return remappr_control_dispatch(&control, req, len, resp,
					MIN(resp_cap, LEGACY_REPLY_CAP));
}

size_t remappr_device_config_dispatch_relayed(const uint8_t *req, size_t len,
					      uint8_t *resp, size_t resp_cap)
{
	if (!control_ready || len == 0U || req[0] != REMAPPR_CONTROL_UNIVERSAL_TAG) {
		return 0; /* the relay only carries universal frames */
	}
	return remappr_control_dispatch_universal_relayed(&control, req, len, resp,
							  resp_cap);
}

struct remappr_control *remappr_device_config_control(void)
{
	return control_ready ? &control : NULL;
}

bool remappr_device_config_active(uint32_t *version_out)
{
	const uint8_t *buf;
	size_t len;

	if (!remappr_config_store_has_active(&store) ||
	    remappr_config_store_active(&store, &buf, &len) != REMAPPR_STORE_OK) {
		return false;
	}
	if (version_out != NULL) {
		*version_out = rd_u32(&buf[8]);
	}
	return true;
}

size_t remappr_device_config_capacity(void)
{
	return remappr_config_store_capacity(&store);
}

struct remappr_config_store *remappr_device_config_store(void)
{
	return &store;
}
