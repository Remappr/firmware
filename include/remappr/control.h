/*
 * Remappr control protocol — request/response dispatch (architecture plan §18).
 *
 * The control path (app <-> firmware config/debug/update) is separate from the
 * fast HID path. This is the transport-agnostic command core: it parses one
 * request frame and builds one response frame, driving the dual-slot config
 * store (§19) and, on commit, an activation callback that decodes the new blob
 * into the engine. Transports (vendor HID, BLE GATT, dongle bridge) just move
 * frames in and out — see subsys/remappr/control.
 *
 * Pure C, no Zephyr dependency, so the protocol logic is unit-tested on
 * native_sim end-to-end (push -> commit -> activate) with a RAM-backed store.
 *
 * Frame layout (little-endian):
 *   request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]
 *   response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_CONTROL_H_
#define REMAPPR_CONTROL_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/config_store.h>
#include <remappr/profile_slots.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_CONTROL_PROTO_MIN 1
#define REMAPPR_CONTROL_PROTO_MAX 1

#define REMAPPR_CONTROL_REQ_HDR_LEN  4
#define REMAPPR_CONTROL_RESP_HDR_LEN 6

/** Command set (§18, M3 minimal: device info + config read/write/commit). */
enum remappr_control_cmd {
	REMAPPR_CMD_GET_DEVICE_INFO    = 0x01,
	REMAPPR_CMD_GET_SCHEMA_VERSION = 0x02,
	REMAPPR_CMD_WRITE_CONFIG_BEGIN = 0x10,
	REMAPPR_CMD_WRITE_CONFIG_CHUNK = 0x11,
	REMAPPR_CMD_VALIDATE_CONFIG    = 0x12,
	REMAPPR_CMD_COMMIT_CONFIG      = 0x13,
	REMAPPR_CMD_ROLLBACK_CONFIG    = 0x14,
	REMAPPR_CMD_READ_CONFIG_CHUNK  = 0x15,

	/* BLE multi-host profile slots (§13, M6). Available only when a profile
	 * manager is wired via remappr_control_set_profiles(); otherwise these
	 * report REMAPPR_CTRL_ERR_CMD like any unknown command. */
	REMAPPR_CMD_GET_PROFILE_STATUS = 0x20,
	REMAPPR_CMD_SELECT_PROFILE     = 0x21, /* arg: u8 slot index */
	REMAPPR_CMD_CLEAR_PROFILE      = 0x22, /* arg: u8 slot index */

	/* RGB lighting (§7/§18, M10). Available only when an RGB handler is wired
	 * via remappr_control_set_rgb_handler(); otherwise reports ERR_CMD. The
	 * firmware owns the epoch clock, so the app sends only the effect state. */
	REMAPPR_CMD_SET_RGB            = 0x30, /* arg: effect,hue,sat,val,speed */
};

/** SET_RGB argument length: effect + hue + sat + val + speed. */
#define REMAPPR_CONTROL_SET_RGB_ARGLEN 5

enum remappr_control_status {
	REMAPPR_CTRL_OK           = 0,
	REMAPPR_CTRL_ERR_CMD      = 1, /* unknown command            */
	REMAPPR_CTRL_ERR_ARG      = 2, /* malformed args / length    */
	REMAPPR_CTRL_ERR_STATE    = 3, /* wrong staging state        */
	REMAPPR_CTRL_ERR_STORAGE  = 4, /* backend I/O failure        */
	REMAPPR_CTRL_ERR_INVALID  = 5, /* config failed validation   */
	REMAPPR_CTRL_ERR_VERSION  = 6, /* stale config_version       */
	REMAPPR_CTRL_ERR_ACTIVATE = 7, /* decode/activation failed   */
};

struct remappr_device_info {
	uint16_t schema_version;
	uint8_t  fw_major;
	uint8_t  fw_minor;
	uint8_t  fw_patch;
	uint16_t hw_rev;
};

/**
 * Called after a successful COMMIT to activate the new config: decode @p blob
 * and hand the keymap to the engine (remappr_engine_set_keymap). Returns 0 on
 * success; non-zero maps to REMAPPR_CTRL_ERR_ACTIVATE.
 */
typedef int (*remappr_control_activate_fn)(void *user, const uint8_t *blob,
					   size_t len);

/**
 * Called after a SELECT_PROFILE / CLEAR_PROFILE command with the action bitmask
 * (enum remappr_pslot_action) the profile manager emitted, so the BLE host glue
 * can apply it (stop/disconnect/advertise/unbond) against the active slot. May
 * be NULL — the command still updates manager state and replies OK.
 */
typedef void (*remappr_control_profile_action_fn)(void *user, uint32_t action);

/**
 * Called on a SET_RGB command with the decoded effect state (the firmware stamps
 * the epoch clock itself, so it is not on the wire). The glue applies it — e.g.
 * builds a remappr_rgb_sync and floods it via the §7 RGB service. @return 0 on
 * success; non-zero maps to REMAPPR_CTRL_ERR_INVALID (e.g. unknown effect).
 */
typedef int (*remappr_control_rgb_fn)(void *user, uint8_t effect, uint8_t hue,
				      uint8_t sat, uint8_t val, uint8_t speed);

struct remappr_control {
	struct remappr_device_info  info;
	struct remappr_config_store *store;
	remappr_control_activate_fn  activate;
	void                        *activate_user;

	/* Optional BLE profile-slot manager (§13). NULL until wired via
	 * remappr_control_set_profiles(); profile commands then report ERR_CMD. */
	struct remappr_profile_mgr        *profiles;
	remappr_control_profile_action_fn  profile_action;
	void                              *profile_action_user;

	/* Optional RGB handler (§7/§18). NULL until wired via
	 * remappr_control_set_rgb_handler(); SET_RGB then reports ERR_CMD. */
	remappr_control_rgb_fn  rgb;
	void                   *rgb_user;
};

void remappr_control_init(struct remappr_control *c,
			  const struct remappr_device_info *info,
			  struct remappr_config_store *store,
			  remappr_control_activate_fn activate,
			  void *activate_user);

/**
 * Wire a BLE profile-slot manager (§13) into the control core, enabling the
 * GET_PROFILE_STATUS / SELECT_PROFILE / CLEAR_PROFILE commands. @p action (may
 * be NULL) receives the action bitmask each select/clear emits so the glue can
 * drive the radio. Pass @p profiles = NULL to disable the commands again.
 */
void remappr_control_set_profiles(struct remappr_control *c,
				  struct remappr_profile_mgr *profiles,
				  remappr_control_profile_action_fn action,
				  void *action_user);

/**
 * Wire an RGB handler (§7/§18) into the control core, enabling the SET_RGB
 * command. @p fn receives the decoded effect state to apply. Pass @p fn = NULL
 * to disable the command again (SET_RGB then reports ERR_CMD).
 */
void remappr_control_set_rgb_handler(struct remappr_control *c,
				     remappr_control_rgb_fn fn, void *user);

/**
 * Dispatch one request frame and build one response frame into @p resp.
 *
 * @return response length (>= REMAPPR_CONTROL_RESP_HDR_LEN), or 0 if the
 *         request is too short to parse or @p resp_cap is too small for a
 *         header (nothing can be replied).
 */
size_t remappr_control_dispatch(struct remappr_control *c, const uint8_t *req,
				size_t req_len, uint8_t *resp, size_t resp_cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_H_ */
