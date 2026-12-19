/*
 * Remappr BLE HOGP keyboard glue (architecture plan §13, M6.2).
 *
 * Drives the pure profile-slot manager (lib/profile_slots) against the NCS
 * Bluetooth host. Each profile slot is a distinct bt_id identity holding at most
 * one bond; exactly one slot is active and we advertise/connect as it. The
 * manager emits an action bitmask (stop adv / disconnect / advertise directed /
 * advertise pairable / unbond); apply_action() performs those against the stack.
 *
 * "Directed" reconnect is implemented as undirected-connectable advertising on
 * the bonded identity with the filter-accept-list restricting connections to the
 * bonded peer — broadly host-compatible and, because no un-bonded central can
 * connect, equivalent to "not pairable". An empty slot advertises connectable +
 * general-discoverable (open pairing). Keyboard input rides HID-over-GATT as the
 * shared 8-byte boot report (hid_report codec), identical to the USB path.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/ble.h>
#if defined(CONFIG_REMAPPR_BATTERY_SVC)
#include <remappr/battery_svc.h>
#endif
#include <remappr/hid_report.h>
#include <remappr/radio_proto.h> /* struct remappr_radio_mouse + its codec (mouse report) */
#include <remappr/profile_slots.h>
#if defined(CONFIG_REMAPPR_CLUSTER_BLE_PEER)
#include <remappr/peer_ble.h>
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
#include <remappr/ble_control.h>
#endif

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h> /* sys_put_le16 (consumer report, §N1.5) */

#include <bluetooth/services/hids.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_ble, CONFIG_REMAPPR_BLE_LOG_LEVEL);

/* A central always connects as identity 0, so on a BLE peer image (§8.5)
 * identity 0 is the peer link and host profile slot i is identity i + 1. */
#define SLOT_ID0 (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_BLE_PEER) ? 1U : 0U)
#define SLOT_ID(slot) ((uint8_t)((slot) + SLOT_ID0))

BUILD_ASSERT(CONFIG_BT_ID_MAX >= CONFIG_REMAPPR_PROFILE_SLOT_COUNT + SLOT_ID0,
	     "one identity per host profile slot, plus the BLE peer's");
BUILD_ASSERT(CONFIG_BT_MAX_PAIRED >= CONFIG_REMAPPR_PROFILE_SLOT_COUNT + SLOT_ID0,
	     "one bond per host profile slot, plus the BLE peer's");
#if defined(CONFIG_REMAPPR_CLUSTER_BLE_PEER)
BUILD_ASSERT(CONFIG_BT_MAX_CONN > CONFIG_BT_HIDS_MAX_CLIENT_COUNT,
	     "room for the host links and the BLE peer link");
#endif

/* Keyboard input report (boot 6KRO, 8 B) + LED output report. With
 * CONFIG_REMAPPR_BLE_CONSUMER a second 2-byte Consumer Control input report is
 * added (§N1.5), which forces HID report IDs (keyboard = 1, consumer = 2) on the
 * report-protocol map; without it the map has no report IDs, exactly as before. */
#define INPUT_REPORT_KEYS_MAX_LEN  REMAPPR_KBD_BOOT_LEN /* mod + reserved + 6 */
#define OUTPUT_REPORT_MAX_LEN      1U                   /* LED bitfield */
#define INPUT_REP_KEYS_IDX         0
#define OUTPUT_REP_KEYS_IDX        0

/* HID 1.11; appearance 0x03C1 = HID Keyboard. */
#define BASE_USB_HID_SPEC_VERSION  0x0101

/* Optional extra input reports (§N1.5 consumer, §5.2 system control). Adding
 * either forces HID report IDs onto the report-protocol map — mandatory once a
 * second report shares it — so the map is assembled from fragments rather than
 * spelled out once per combination. */
#if defined(CONFIG_REMAPPR_BLE_CONSUMER) || defined(CONFIG_REMAPPR_BLE_SYSCTRL) ||           \
	defined(CONFIG_REMAPPR_BLE_MOUSE)
#define REMAPPR_BLE_REPORT_IDS 1
#define HID_REPORT_ID_KEYS            0x01U
#define HID_REPORT_ID_CONSUMER        0x02U
#define HID_REPORT_ID_SYSCTRL         0x03U
#define HID_REPORT_ID_MOUSE           0x04U
#endif

#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
#define INPUT_REPORT_CONSUMER_MAX_LEN 2U   /* one 16-bit Consumer usage */
#define INPUT_REP_CONSUMER_IDX        1
#endif

#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
#define INPUT_REPORT_SYSCTRL_MAX_LEN  2U   /* one 16-bit GD System Control usage */
/* Sits after the consumer report when both are built, so the indices stay
 * dense — bt_hids walks the group by index, not by report ID. */
#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
#define INPUT_REP_SYSCTRL_IDX         2
#else
#define INPUT_REP_SYSCTRL_IDX         1
#endif
#endif

#if defined(CONFIG_REMAPPR_BLE_MOUSE)
/* buttons u8 | X i16 | Y i16 | wheel i8 | AC Pan i8: the 2.4 GHz mouse payload,
 * which doubles as the USB mouse report, so all three transports carry the same
 * bytes. Last in the group, after whichever of consumer / system control. */
#define INPUT_REPORT_MOUSE_MAX_LEN    REMAPPR_RADIO_MOUSE_PAYLOAD
#define INPUT_REP_MOUSE_IDX                                                                        \
	(1 + IS_ENABLED(CONFIG_REMAPPR_BLE_CONSUMER) + IS_ENABLED(CONFIG_REMAPPR_BLE_SYSCTRL))
#endif

/* The report sizes, keyboard first, each optional one with its leading comma,
 * expanded through REMAPPR_BLE_HIDS_DEF so BT_HIDS_DEF sees one argument per
 * enabled report (one definition instead of one per combination). */
#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
#define BLE_REP_SZ_CONSUMER , INPUT_REPORT_CONSUMER_MAX_LEN
#else
#define BLE_REP_SZ_CONSUMER
#endif
#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
#define BLE_REP_SZ_SYSCTRL , INPUT_REPORT_SYSCTRL_MAX_LEN
#else
#define BLE_REP_SZ_SYSCTRL
#endif
#if defined(CONFIG_REMAPPR_BLE_MOUSE)
#define BLE_REP_SZ_MOUSE , INPUT_REPORT_MOUSE_MAX_LEN
#else
#define BLE_REP_SZ_MOUSE
#endif
#define REMAPPR_BLE_HIDS_DEF(...) BT_HIDS_DEF(hids_obj, OUTPUT_REPORT_MAX_LEN, __VA_ARGS__)
REMAPPR_BLE_HIDS_DEF(INPUT_REPORT_KEYS_MAX_LEN BLE_REP_SZ_CONSUMER BLE_REP_SZ_SYSCTRL
		     BLE_REP_SZ_MOUSE);

/* ---- report map fragments ------------------------------------------------
 *
 * Standard boot keyboard: 8 modifier bits, 1 reserved byte, 6 key array bytes
 * (input); 5 LED bits + 3 padding (output). Matches the bytes the hid_report
 * boot codec produces, so USB and BLE reports are interchangeable. The Report ID
 * line appears only when another report shares the map — without it the map is
 * byte-identical to the pre-N1.5 one, and so are existing bonds. Boot protocol
 * is unaffected either way (its own fixed characteristic).
 */
#if defined(REMAPPR_BLE_REPORT_IDS)
#define REMAPPR_BLE_KBD_REPORT_ID_BYTES 0x85, HID_REPORT_ID_KEYS,
#else
#define REMAPPR_BLE_KBD_REPORT_ID_BYTES
#endif

#define REMAPPR_BLE_KBD_COLLECTION                                             \
	0x05, 0x01,       /* Usage Page (Generic Desktop) */                   \
	0x09, 0x06,       /* Usage (Keyboard) */                               \
	0xA1, 0x01,       /* Collection (Application) */                       \
	REMAPPR_BLE_KBD_REPORT_ID_BYTES                                        \
	/* Modifier bits */                                                    \
	0x05, 0x07,       /* Usage Page (Key Codes) */                         \
	0x19, 0xE0,       /* Usage Minimum (224) */                            \
	0x29, 0xE7,       /* Usage Maximum (231) */                            \
	0x15, 0x00,       /* Logical Minimum (0) */                            \
	0x25, 0x01,       /* Logical Maximum (1) */                            \
	0x75, 0x01,       /* Report Size (1) */                                \
	0x95, 0x08,       /* Report Count (8) */                               \
	0x81, 0x02,       /* Input (Data, Var, Abs) */                         \
	/* Reserved byte */                                                    \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x75, 0x08,       /* Report Size (8) */                                \
	0x81, 0x01,       /* Input (Const) */                                  \
	/* Key array (6 bytes) */                                              \
	0x95, 0x06,       /* Report Count (6) */                               \
	0x75, 0x08,       /* Report Size (8) */                                \
	0x15, 0x00,       /* Logical Minimum (0) */                            \
	0x26, 0xA7, 0x00, /* Logical Maximum (0xA7, 16-bit: 8-bit is signed) */ \
	0x05, 0x07,       /* Usage Page (Key Codes) */                         \
	0x19, 0x00,       /* Usage Minimum (0) */                              \
	0x29, 0xA7,       /* Usage Maximum (0xA7: International, LANG keys) */ \
	0x81, 0x00,       /* Input (Data, Array) */                            \
	/* LED output */                                                       \
	0x95, 0x05,       /* Report Count (5) */                               \
	0x75, 0x01,       /* Report Size (1) */                                \
	0x05, 0x08,       /* Usage Page (LEDs) */                              \
	0x19, 0x01,       /* Usage Minimum (1) */                              \
	0x29, 0x05,       /* Usage Maximum (5) */                              \
	0x91, 0x02,       /* Output (Data, Var, Abs) */                        \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x75, 0x03,       /* Report Size (3) */                                \
	0x91, 0x01,       /* Output (Const) padding */                         \
	0xC0              /* End Collection (keyboard) */

/* Consumer Control (media keys): one 16-bit usage array. */
#define REMAPPR_BLE_CONSUMER_COLLECTION                                        \
	0x05, 0x0C,       /* Usage Page (Consumer) */                          \
	0x09, 0x01,       /* Usage (Consumer Control) */                       \
	0xA1, 0x01,       /* Collection (Application) */                       \
	0x85, HID_REPORT_ID_CONSUMER,                                          \
	0x15, 0x00,       /* Logical Minimum (0) */                            \
	0x26, 0xFF, 0x0F, /* Logical Maximum (0x0FFF) */                       \
	0x19, 0x00,       /* Usage Minimum (0) */                              \
	0x2A, 0xFF, 0x0F, /* Usage Maximum (0x0FFF) */                         \
	0x75, 0x10,       /* Report Size (16) */                               \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x81, 0x00,       /* Input (Data, Array, Abs) */                       \
	0xC0              /* End Collection (consumer) */

/* GD System Control (power/sleep/wake): one 16-bit usage array. The usage range
 * matches the USB system-control descriptor (REMAPPR_HID_SYSTEM_REPORT_DESC,
 * 0x81..0x8F — no axes / System D-Pad, so no phantom joystick), so the same
 * usage rides either transport unchanged. */
#define REMAPPR_BLE_SYSCTRL_COLLECTION                                         \
	0x05, 0x01,       /* Usage Page (Generic Desktop) */                   \
	0x09, 0x80,       /* Usage (System Control) */                         \
	0xA1, 0x01,       /* Collection (Application) */                       \
	0x85, HID_REPORT_ID_SYSCTRL,                                           \
	0x16, 0x81, 0x00, /* Logical Minimum (0x81) */                         \
	0x26, 0x8F, 0x00, /* Logical Maximum (0x8F) */                         \
	0x19, 0x81,       /* Usage Minimum (0x81, System Power Down) */        \
	0x29, 0x8F,       /* Usage Maximum (0x8F, System Warm Restart) */      \
	0x75, 0x10,       /* Report Size (16) */                               \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x81, 0x00,       /* Input (Data, Array, Abs) */                       \
	0xC0              /* End Collection (system control) */

/* Mouse: 8 buttons, X/Y 16-bit relative, wheel and AC Pan 8-bit relative, the
 * same fields as the USB mouse interface (REMAPPR_HID_MOUSE_REPORT_DESC), plus
 * the report ID BLE needs to share the map. */
#define REMAPPR_BLE_MOUSE_COLLECTION                                           \
	0x05, 0x01,       /* Usage Page (Generic Desktop) */                   \
	0x09, 0x02,       /* Usage (Mouse) */                                  \
	0xA1, 0x01,       /* Collection (Application) */                       \
	0x85, HID_REPORT_ID_MOUSE,                                             \
	0x09, 0x01,       /* Usage (Pointer) */                                \
	0xA1, 0x00,       /* Collection (Physical) */                          \
	0x05, 0x09,       /* Usage Page (Button) */                            \
	0x19, 0x01,       /* Usage Minimum (1) */                              \
	0x29, 0x08,       /* Usage Maximum (8) */                              \
	0x15, 0x00,       /* Logical Minimum (0) */                            \
	0x25, 0x01,       /* Logical Maximum (1) */                            \
	0x75, 0x01,       /* Report Size (1) */                                \
	0x95, 0x08,       /* Report Count (8) */                               \
	0x81, 0x02,       /* Input (Data, Var, Abs) */                         \
	0x05, 0x01,       /* Usage Page (Generic Desktop) */                   \
	0x09, 0x30,       /* Usage (X) */                                      \
	0x09, 0x31,       /* Usage (Y) */                                      \
	0x16, 0x01, 0x80, /* Logical Minimum (-32767) */                       \
	0x26, 0xFF, 0x7F, /* Logical Maximum (32767) */                        \
	0x75, 0x10,       /* Report Size (16) */                               \
	0x95, 0x02,       /* Report Count (2) */                               \
	0x81, 0x06,       /* Input (Data, Var, Rel) */                         \
	0x09, 0x38,       /* Usage (Wheel) */                                  \
	0x15, 0x81,       /* Logical Minimum (-127) */                         \
	0x25, 0x7F,       /* Logical Maximum (127) */                          \
	0x75, 0x08,       /* Report Size (8) */                                \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x81, 0x06,       /* Input (Data, Var, Rel) */                         \
	0x05, 0x0C,       /* Usage Page (Consumer) */                          \
	0x0A, 0x38, 0x02, /* Usage (AC Pan) */                                 \
	0x75, 0x08,       /* Report Size (8) */                                \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x81, 0x06,       /* Input (Data, Var, Rel) */                         \
	0xC0,             /* End Collection (physical) */                      \
	0xC0              /* End Collection (mouse) */

static const uint8_t kbd_report_map[] = {
	REMAPPR_BLE_KBD_COLLECTION,
#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
	REMAPPR_BLE_CONSUMER_COLLECTION,
#endif
#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
	REMAPPR_BLE_SYSCTRL_COLLECTION,
#endif
#if defined(CONFIG_REMAPPR_BLE_MOUSE)
	REMAPPR_BLE_MOUSE_COLLECTION,
#endif
};

/* Advertising payload: keyboard appearance, LE-only flags, HIDS + BAS UUIDs.
 * The name rides the scan response. */
static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_GAP_APPEARANCE,
		      (CONFIG_BT_DEVICE_APPEARANCE >> 0) & 0xff,
		      (CONFIG_BT_DEVICE_APPEARANCE >> 8) & 0xff),
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID16_ALL,
		      BT_UUID_16_ENCODE(BT_UUID_HIDS_VAL),
		      BT_UUID_16_ENCODE(BT_UUID_BAS_VAL)),
};

/* A legacy scan response holds 31 bytes: the name's AD header takes 2. */
BUILD_ASSERT(sizeof(CONFIG_BT_DEVICE_NAME) - 1 <= 29,
	     "CONFIG_BT_DEVICE_NAME is longer than a scan response holds (29 bytes)");

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

/* Glue state. Single-peer at a time (the active slot's link).
 *
 * Threading: the BT RX thread (connection / pairing callbacks) and the engine
 * thread (profile switch / clear, the report path) share profile_mgr and
 * active_conn. ble_lock guards both for every access made in this file and is
 * held only around pure bookkeeping — never across a Bluetooth host call — so
 * no thread can block while holding it. The host calls a profile action needs
 * run on one work item instead (act_work, below). The control core's profile
 * verbs (control.c, via remappr_ble_profiles()) step the manager on the engine
 * thread without this lock; every field they share with the callbacks is a
 * single byte, and act_work re-reads the manager when it executes, so a callback
 * landing in between can only change which slot the queued action applies to. */
static struct remappr_profile_mgr profile_mgr;
static struct remappr_kbd_state kbd_state;
/* The active slot's link. Written from the BT RX thread (connected /
 * disconnected); read from the engine thread, which must work on a reffed
 * snapshot (active_conn_ref) — a bare read could see the pointer cleared or
 * unreffed between its NULL check and the send, and bt_hids_inp_rep_send() with
 * a NULL conn notifies EVERY subscribed peer. */
static struct bt_conn *active_conn;
static struct k_spinlock ble_lock;
/* Bit i: the host on the active link subscribed to input report index i. Each
 * report has its own CCCD and a host may enable some only, so one flag that
 * followed the last CCCD write sent reports nobody subscribed to and stopped
 * them all when the host turned one off (audit 2026-11 #64). */
static atomic_t notif_mask;
static bool initialised;
/* Host link mode (link speed plan S6): 1 = fast. */
static atomic_t host_fast;

/* A fresh reference to the active link, or NULL. Caller must bt_conn_unref(). */
static struct bt_conn *active_conn_ref(void)
{
	k_spinlock_key_t key = k_spin_lock(&ble_lock);
	struct bt_conn *c = (active_conn != NULL) ? bt_conn_ref(active_conn) : NULL;

	k_spin_unlock(&ble_lock, key);
	return c;
}

/* The active slot index, read under the lock. */
static uint8_t active_slot(void)
{
	k_spinlock_key_t key = k_spin_lock(&ble_lock);
	uint8_t id = remappr_profile_active(&profile_mgr);

	k_spin_unlock(&ble_lock, key);
	return id;
}

#if defined(CONFIG_REMAPPR_BLE_CONTROL)
/* Proactively raise the ATT MTU on connect so a 64-byte control frame / event
 * rides a single PDU, rather than trusting the host to negotiate it (a host that
 * leaves the default 23-byte MTU would otherwise have every control reply
 * refused by the stack). */
static struct bt_gatt_exchange_params mtu_params;

static void mtu_exchanged(struct bt_conn *conn, uint8_t err,
			  struct bt_gatt_exchange_params *params)
{
	ARG_UNUSED(params);
	LOG_DBG("ATT MTU exchange %s (%u)", err ? "failed" : "ok",
		bt_gatt_get_mtu(conn));
}
#endif

/* ---- advertising --------------------------------------------------------- */

static void fal_add_cb(const struct bt_bond_info *info, void *user)
{
	ARG_UNUSED(user);
	(void)bt_le_filter_accept_list_add(&info->addr);
}

/* Start advertising for the active slot. When it is bonded, restrict connections
 * to the slot's bonded peer (reconnect only, no new pairing); otherwise open
 * connectable + general-discoverable pairing. The mode is read from the manager
 * HERE, at execution time, rather than taken from the requesting action: two
 * requests merged by act_work (a switch to a bonded slot, then on to an empty
 * one) must advertise for the slot that is active now. */
static void start_adv(void)
{
	k_spinlock_key_t key = k_spin_lock(&ble_lock);
	uint8_t id = remappr_profile_active(&profile_mgr);
	const struct remappr_pslot *s = remappr_profile_slot(&profile_mgr, id);
	bool bonded = s != NULL && s->bonded;

	k_spin_unlock(&ble_lock, key);

	struct bt_le_adv_param param = {
		.id = SLOT_ID(id),
		.sid = 0,
		.secondary_max_skip = 0,
		.options = BT_LE_ADV_OPT_CONN,
		.interval_min = BT_GAP_ADV_FAST_INT_MIN_2,
		.interval_max = BT_GAP_ADV_FAST_INT_MAX_2,
		.peer = NULL,
	};
	int err;

	if (id == REMAPPR_PSLOT_NONE) {
		return;
	}

	if (bonded) {
		(void)bt_le_filter_accept_list_clear();
		bt_foreach_bond(SLOT_ID(id), fal_add_cb, NULL);
		param.options |= BT_LE_ADV_OPT_FILTER_CONN;
	} else {
		(void)bt_le_filter_accept_list_clear();
	}

	err = bt_le_adv_start(&param, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	if (err == -EALREADY) {
		return;
	}
	if (err) {
		LOG_ERR("adv start (slot %u, %s) failed (%d)", id,
			bonded ? "directed" : "pairable", err);
		return;
	}
	LOG_INF("advertising: slot %u (%s)", id,
		bonded ? "reconnect" : "pairable");
}

/* ---- bond reconciliation ------------------------------------------------- */

static void bond_exists_cb(const struct bt_bond_info *info, void *user)
{
	ARG_UNUSED(info);
	*(bool *)user = true;
}

static bool bond_exists(uint8_t slot)
{
	bool found = false;

	bt_foreach_bond(SLOT_ID(slot), bond_exists_cb, &found);
	return found;
}

/* Delete any bond whose slot the manager no longer considers bonded. The action
 * bitmask carries only UNBOND, not which slot, so we reconcile every slot's
 * stored bond against the manager's view — this covers clearing the active or a
 * background slot alike. */
static void reconcile_bonds(void)
{
	uint32_t unbonded = 0U; /* bit i: the manager holds no bond for slot i */
	k_spinlock_key_t key = k_spin_lock(&ble_lock);
	uint8_t count = profile_mgr.count;

	for (uint8_t i = 0; i < count; i++) {
		const struct remappr_pslot *s = remappr_profile_slot(&profile_mgr, i);

		if (s != NULL && !s->bonded) {
			unbonded |= BIT(i);
		}
	}
	k_spin_unlock(&ble_lock, key);

	for (uint8_t i = 0; i < count; i++) {
		if ((unbonded & BIT(i)) != 0U && bond_exists(i)) {
			(void)bt_unpair(SLOT_ID(i), BT_ADDR_LE_ANY);
			LOG_INF("unbonded slot %u", i);
		}
	}
}

/* ---- action application -------------------------------------------------- */

/* Glue-private action bit (above the manager's enum remappr_pslot_action):
 * disconnect every peripheral link whose identity is not the active slot's — a
 * host that finished connecting to the slot we just switched away from. */
#define BLE_ACT_DROP_STRAY BIT(31)
BUILD_ASSERT((REMAPPR_PSLOT_ACT_UNBOND << 1) <= BLE_ACT_DROP_STRAY,
	     "glue-private action bit collides with the manager's actions");

/* Every Bluetooth host call a profile action needs — advertising, the filter
 * accept list, disconnect, unpair — runs here, on the system workqueue, and
 * nowhere else. Actions are requested from the engine thread (a profile switch,
 * the control verbs) and from the BT RX thread (re-advertise after a drop);
 * executing them from both let two FAL-clear/add/adv-start sequences interleave.
 * Pending requests merge into one bitmask; each step re-reads the manager at
 * execution time, so a merged mask still acts on the slot that is active NOW.
 * No lock is held across a host call, so this cannot deadlock against the RX
 * path an HCI round-trip needs. */
static atomic_t pending_act;

/* act_work blocks on HCI command round-trips; with BT RX on the system workqueue
 * those completions would queue behind act_work itself. */
BUILD_ASSERT(!IS_ENABLED(CONFIG_BT_RECV_WORKQ_SYS),
	     "BLE profile actions run on the system workqueue: needs a separate BT RX thread");

static void drop_stray_cb(struct bt_conn *conn, void *user)
{
	uint8_t active = *(const uint8_t *)user;
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) == 0 &&
	    info.state == BT_CONN_STATE_CONNECTED &&
	    info.role == BT_CONN_ROLE_PERIPHERAL && info.id >= SLOT_ID0 &&
	    info.id != SLOT_ID(active)) {
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		LOG_INF("dropped a link on inactive slot %u", info.id - SLOT_ID0);
	}
}

static void act_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	uint32_t action = (uint32_t)atomic_clear(&pending_act);

	/* Tear down the old link before bringing up the new one. */
	if (action & REMAPPR_PSLOT_ACT_STOP_ADV) {
		(void)bt_le_adv_stop();
	}
	if (action & REMAPPR_PSLOT_ACT_DISCONNECT) {
		struct bt_conn *c = active_conn_ref();

		if (c != NULL) {
			(void)bt_conn_disconnect(c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			bt_conn_unref(c);
		}
	}
	if (action & BLE_ACT_DROP_STRAY) {
		uint8_t active = active_slot();

		bt_conn_foreach(BT_CONN_TYPE_LE, drop_stray_cb, &active);
	}
	if (action & REMAPPR_PSLOT_ACT_UNBOND) {
		reconcile_bonds();
	}
	if (action & (REMAPPR_PSLOT_ACT_ADV_DIRECTED | REMAPPR_PSLOT_ACT_ADV_PAIRABLE)) {
		start_adv(); /* directed vs pairable from the slot active now */
	}
}

static K_WORK_DEFINE(act_work, act_work_fn);

void remappr_ble_apply_action(void *user, uint32_t action)
{
	ARG_UNUSED(user);

	if (!initialised || action == REMAPPR_PSLOT_ACT_NONE) {
		return;
	}
	(void)atomic_or(&pending_act, (atomic_val_t)action);
	(void)k_work_submit(&act_work);
}

/* ---- connection / pairing callbacks -------------------------------------- */

/* The BLE peer link (§8.5) is no host slot: the host callbacks leave it to
 * the peer glue. */
static bool peer_conn(struct bt_conn *conn)
{
	struct bt_conn_info info;

	return SLOT_ID0 != 0U && bt_conn_get_info(conn, &info) == 0 && info.id < SLOT_ID0;
}

/* The slot a connection belongs to: slot i advertises as SLOT_ID(i). */
static uint8_t conn_slot(struct bt_conn *conn)
{
	struct bt_conn_info info;
	k_spinlock_key_t key = k_spin_lock(&ble_lock);
	uint8_t count = profile_mgr.count;
	uint8_t active = remappr_profile_active(&profile_mgr);

	k_spin_unlock(&ble_lock, key);
	if (bt_conn_get_info(conn, &info) == 0 && info.id >= SLOT_ID0 &&
	    info.id - SLOT_ID0 < count) {
		return info.id - SLOT_ID0;
	}
	return active;
}

/* The input reports @p conn is subscribed to, as notif_mask bits. A bonded
 * host's CCCs are restored before connected() runs, so their CCCD events are
 * already spent when a link is adopted (D6 BLE HIL 2026-12-09). */
static atomic_val_t subscribed_mask(struct bt_conn *conn)
{
	atomic_val_t m = 0;

	for (uint8_t i = 0; i < hids_obj.inp_rep_group.cnt; i++) {
		const struct bt_hids_inp_rep *r = &hids_obj.inp_rep_group.reports[i];

		if (bt_gatt_is_subscribed(conn, &hids_obj.gp.svc.attrs[r->att_ind],
					  BT_GATT_CCC_NOTIFY)) {
			m |= BIT(r->idx);
		}
	}
	return m;
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (peer_conn(conn)) {
		return;
	}

	uint8_t slot = conn_slot(conn);

	if (err) {
		LOG_WRN("connection failed (slot %u, err %u)", slot, err);
		/* Re-advertise the active slot (start_adv picks the mode). */
		remappr_ble_apply_action(NULL, REMAPPR_PSLOT_ACT_ADV_PAIRABLE);
		return;
	}

	/* Adopt a link on the ACTIVE slot — also while the previous slot's link is
	 * still tearing down: a profile switch disconnects the old link
	 * asynchronously and advertises the new slot at once, so the new host can
	 * connect before the old disconnected() runs, and keeping the old pointer
	 * would leave BLE output dead once it is cleared. A link on any OTHER slot is
	 * a host that finished connecting to the slot we just switched away from:
	 * never adopt it (it would receive the keystrokes meant for the new host);
	 * drop it. */
	struct bt_conn *replaced = NULL;
	bool adopted = false;
	bool stray;
	k_spinlock_key_t key = k_spin_lock(&ble_lock);

	stray = slot != remappr_profile_active(&profile_mgr);
	if (!stray && active_conn != conn) {
		replaced = active_conn;
		active_conn = bt_conn_ref(conn);
		adopted = true;
	}
	(void)remappr_profile_on_connected(&profile_mgr, slot);
	k_spin_unlock(&ble_lock, key);
	if (replaced != NULL) {
		bt_conn_unref(replaced);
	}
	if (adopted) {
		atomic_set(&notif_mask, subscribed_mask(conn));
	}
	if (stray) {
		remappr_ble_apply_action(NULL, BLE_ACT_DROP_STRAY);
	}

	/* Require an encrypted (bonded) link: the control GATT attributes demand
	 * encryption, and the HID reports already do. */
	(void)bt_conn_set_security(conn, BT_SECURITY_L2);
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	mtu_params.func = mtu_exchanged;
	(void)bt_gatt_exchange_mtu(conn, &mtu_params);
#endif

	if (bt_hids_connected(&hids_obj, conn) != 0) {
		LOG_ERR("bt_hids_connected failed");
	}
	LOG_INF("connected (slot %u%s)", slot, stray ? ", inactive: dropping" : "");
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	if (peer_conn(conn)) {
		return;
	}

	uint8_t slot = conn_slot(conn);

#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	/* Release the control channel + queue a session reset if this was the
	 * control owner (a no-op for any other connection). */
	remappr_ble_control_on_disconnect(conn);
#endif

	(void)bt_hids_disconnected(&hids_obj, conn);

	uint32_t a = REMAPPR_PSLOT_ACT_NONE;
	k_spinlock_key_t key = k_spin_lock(&ble_lock);
	bool was_active = (conn == active_conn);

	if (was_active) {
		active_conn = NULL;
	}
	/* Report the drop for the active link (on_disconnected re-advertises the
	 * active slot so the link auto-recovers) and for a link on an inactive slot
	 * (a replaced or stray link: it only clears that slot's connected flag). A
	 * superseded link on the ACTIVE slot is skipped — its replacement is the one
	 * connected there now. */
	if (was_active || slot != remappr_profile_active(&profile_mgr)) {
		a = remappr_profile_on_disconnected(&profile_mgr, slot);
	}
	k_spin_unlock(&ble_lock, key);

	if (was_active) {
		bt_conn_unref(conn);
		atomic_set(&notif_mask, 0);
	}
	remappr_ble_apply_action(NULL, a);
	LOG_INF("disconnected (slot %u, reason %u)", slot, reason);
}

/* Ask the host for the mode's connection parameters. The glue owns this
 * request (CONFIG_BT_GAP_AUTO_UPDATE_CONN_PARAMS is off): the stack's own
 * request 5 s after connecting would put a fast link back on battery. */
static void request_conn_params(struct bt_conn *conn)
{
	static const struct bt_le_conn_param battery = BT_LE_CONN_PARAM_INIT(
		CONFIG_BT_PERIPHERAL_PREF_MIN_INT, CONFIG_BT_PERIPHERAL_PREF_MAX_INT,
		CONFIG_BT_PERIPHERAL_PREF_LATENCY, CONFIG_BT_PERIPHERAL_PREF_TIMEOUT);
	static const struct bt_le_conn_param fast = BT_LE_CONN_PARAM_INIT(
		6, 6, 0, CONFIG_BT_PERIPHERAL_PREF_TIMEOUT); /* 7.5 ms, latency 0 */
	const bool f = atomic_get(&host_fast) != 0;
	int err = bt_conn_le_param_update(conn, f ? &fast : &battery);

	if (err) {
		LOG_WRN("conn param request (%s) failed (%d)", f ? "fast" : "battery", err);
	}
}

static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	if (err) {
		LOG_WRN("security failed (level %u, err %d)", level, err);
		return;
	}
	LOG_DBG("security level %u", level);
	if (!peer_conn(conn)) {
		request_conn_params(conn);
	}
}

static void le_param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency,
			     uint16_t timeout)
{
	if (!peer_conn(conn)) {
		LOG_INF("host link: interval %u x 1.25 ms, latency %u, timeout %u x 10 ms",
			interval, latency, timeout);
	}
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
	.le_param_updated = le_param_updated,
};

void remappr_ble_set_host_fast(bool fast)
{
	if (atomic_set(&host_fast, fast ? 1 : 0) == (fast ? 1 : 0)) {
		return; /* unchanged: the live link already asked for it */
	}

	struct bt_conn *c = active_conn_ref();

	if (c != NULL) {
		if (bt_conn_get_security(c) >= BT_SECURITY_L2) {
			request_conn_params(c); /* else security_changed asks */
		}
		bt_conn_unref(c);
	}
	LOG_INF("host link mode: %s", fast ? "fast" : "battery");
}

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	uint8_t slot = conn_slot(conn);

	if (bonded && !peer_conn(conn)) {
		k_spinlock_key_t key = k_spin_lock(&ble_lock);

		(void)remappr_profile_on_bonded(&profile_mgr, slot);
		k_spin_unlock(&ble_lock, key);
		LOG_INF("bonded (slot %u)", slot);
	}
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	ARG_UNUSED(conn);
	LOG_WRN("pairing failed (reason %d)", reason);
}

static struct bt_conn_auth_info_cb auth_info_callbacks = {
	.pairing_complete = pairing_complete,
	.pairing_failed = pairing_failed,
};

/* ---- HID-over-GATT report path ------------------------------------------- */

/* The host wrote the CCCD of input report @p rep_idx. */
static void inp_rep_notif(uint8_t rep_idx, enum bt_hids_notify_evt evt)
{
	if (evt == BT_HIDS_CCCD_EVT_NOTIFY_ENABLED) {
		atomic_set_bit(&notif_mask, rep_idx);
	} else {
		atomic_clear_bit(&notif_mask, rep_idx);
	}
}

/* One CCCD handler per input report: HIDS does not say which report a plain
 * handler's event is for. */
#define INP_REP_NOTIF_HANDLER(_name, _idx)                                                         \
	static void _name(enum bt_hids_notify_evt evt)                                             \
	{                                                                                          \
		inp_rep_notif(_idx, evt);                                                          \
	}

INP_REP_NOTIF_HANDLER(keys_notif_handler, INPUT_REP_KEYS_IDX)
#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
INP_REP_NOTIF_HANDLER(consumer_notif_handler, INPUT_REP_CONSUMER_IDX)
#endif
#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
INP_REP_NOTIF_HANDLER(sysctrl_notif_handler, INPUT_REP_SYSCTRL_IDX)
#endif
#if defined(CONFIG_REMAPPR_BLE_MOUSE)
INP_REP_NOTIF_HANDLER(mouse_notif_handler, INPUT_REP_MOUSE_IDX)
#endif

static void led_outp_rep_handler(struct bt_hids_rep *rep, struct bt_conn *conn,
				 bool write)
{
	ARG_UNUSED(conn);

	/* Host LED state (NumLock/CapsLock/...). Logged for now; the
	 * host->node LED path (§7) lands with the downstream pipeline. */
	if (write && rep->size >= 1) {
		LOG_DBG("host LED state 0x%02x", rep->data[0]);
	}
}

static int hids_init(void)
{
	struct bt_hids_init_param init = {0};
	struct bt_hids_inp_rep *inp;
	struct bt_hids_outp_feat_rep *outp;

	init.rep_map.data = kbd_report_map;
	init.rep_map.size = sizeof(kbd_report_map);

	init.info.bcd_hid = BASE_USB_HID_SPEC_VERSION;
	init.info.b_country_code = 0x00;
	init.info.flags = BT_HIDS_REMOTE_WAKE | BT_HIDS_NORMALLY_CONNECTABLE;

	inp = &init.inp_rep_group_init.reports[INPUT_REP_KEYS_IDX];
	inp->size = INPUT_REPORT_KEYS_MAX_LEN;
#if defined(REMAPPR_BLE_REPORT_IDS)
	inp->id = HID_REPORT_ID_KEYS; /* report IDs are on once another report shares the map */
#else
	inp->id = 0;
#endif
	inp->handler = keys_notif_handler;
	init.inp_rep_group_init.cnt++;

#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
	inp = &init.inp_rep_group_init.reports[INPUT_REP_CONSUMER_IDX];
	inp->size = INPUT_REPORT_CONSUMER_MAX_LEN;
	inp->id = HID_REPORT_ID_CONSUMER;
	inp->handler = consumer_notif_handler;
	init.inp_rep_group_init.cnt++;
#endif

#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
	inp = &init.inp_rep_group_init.reports[INPUT_REP_SYSCTRL_IDX];
	inp->size = INPUT_REPORT_SYSCTRL_MAX_LEN;
	inp->id = HID_REPORT_ID_SYSCTRL;
	inp->handler = sysctrl_notif_handler;
	init.inp_rep_group_init.cnt++;
#endif

#if defined(CONFIG_REMAPPR_BLE_MOUSE)
	inp = &init.inp_rep_group_init.reports[INPUT_REP_MOUSE_IDX];
	inp->size = INPUT_REPORT_MOUSE_MAX_LEN;
	inp->id = HID_REPORT_ID_MOUSE;
	inp->handler = mouse_notif_handler;
	init.inp_rep_group_init.cnt++;
#endif

	outp = &init.outp_rep_group_init.reports[OUTPUT_REP_KEYS_IDX];
	outp->size = OUTPUT_REPORT_MAX_LEN;
#if defined(REMAPPR_BLE_REPORT_IDS)
	outp->id = HID_REPORT_ID_KEYS; /* LED output lives inside the keyboard collection */
#else
	outp->id = 0;
#endif
	outp->handler = led_outp_rep_handler;
	init.outp_rep_group_init.cnt++;

	init.is_kb = true;

	return bt_hids_init(&hids_obj, &init);
}

/* The link is up when the host subscribed to any input report; each report
 * then goes out only if the host subscribed to that one (send_input_report). */
bool remappr_ble_ready(void)
{
	return active_conn != NULL && atomic_get(&notif_mask) != 0;
}

/* Send one input report on the active link only, if the host subscribed to it.
 * Re-checks readiness on a reffed snapshot: the link can drop between a caller's
 * ready() check and the send. */
static int send_input_report(uint8_t rep_idx, const uint8_t *report, size_t len)
{
	if (!atomic_test_bit(&notif_mask, rep_idx)) {
		return -EAGAIN;
	}

	struct bt_conn *c = active_conn_ref();

	if (c == NULL) {
		return -EAGAIN;
	}

	int rc = bt_hids_inp_rep_send(&hids_obj, c, rep_idx, report, len, NULL);

	bt_conn_unref(c);
	return rc;
}

void remappr_ble_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_ble_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

void remappr_ble_set_state(const struct remappr_kbd_state *state)
{
	kbd_state = *state;
}

int remappr_ble_submit(void)
{
	uint8_t report[REMAPPR_KBD_BOOT_LEN];
	size_t len;

	if (!remappr_ble_ready()) {
		return -EAGAIN;
	}

	len = remappr_kbd_build_boot(&kbd_state, report);
	return send_input_report(INPUT_REP_KEYS_IDX, report, len);
}

#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
int remappr_ble_consumer(uint16_t usage)
{
	uint8_t report[INPUT_REPORT_CONSUMER_MAX_LEN];

	if (!remappr_ble_ready()) {
		return -EAGAIN;
	}
	/* Full-state 16-bit Consumer usage (0 = release), same layout as the USB /
	 * 2.4 GHz consumer reports, so the host-link arbiter routes it unchanged. */
	sys_put_le16(usage, report);
	return send_input_report(INPUT_REP_CONSUMER_IDX, report, sizeof(report));
}
#endif /* CONFIG_REMAPPR_BLE_CONSUMER */

#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
int remappr_ble_sysctrl(uint16_t usage)
{
	uint8_t report[INPUT_REPORT_SYSCTRL_MAX_LEN];

	if (!remappr_ble_ready()) {
		return -EAGAIN;
	}
	/* Full-state 16-bit GD System Control usage (0 = release), same layout as
	 * the USB system-control report, so the arbiter routes it unchanged and
	 * releases it on a link switch like every other held usage. */
	sys_put_le16(usage, report);
	return send_input_report(INPUT_REP_SYSCTRL_IDX, report, sizeof(report));
}
#endif /* CONFIG_REMAPPR_BLE_SYSCTRL */

#if defined(CONFIG_REMAPPR_BLE_MOUSE)
int remappr_ble_mouse(const struct remappr_radio_mouse *m)
{
	uint8_t report[INPUT_REPORT_MOUSE_MAX_LEN];

	if (m == NULL) {
		return -EINVAL;
	}
	if (!remappr_ble_ready()) {
		return -EAGAIN;
	}
	if (remappr_radio_mouse_encode(m, report) != REMAPPR_RP_OK) {
		return -EINVAL;
	}
	return send_input_report(INPUT_REP_MOUSE_IDX, report, sizeof(report));
}
#endif /* CONFIG_REMAPPR_BLE_MOUSE */

/* ---- profile control ----------------------------------------------------- */

struct remappr_profile_mgr *remappr_ble_profiles(void)
{
	return initialised ? &profile_mgr : NULL;
}

enum profile_op { PROFILE_SELECT, PROFILE_NEXT, PROFILE_PREV, PROFILE_CLEAR };

/* Run one manager transition under the lock (it races the BT RX callbacks),
 * then queue the resulting action — host calls run on act_work, not here. */
static int profile_op(enum profile_op op, uint8_t idx)
{
	if (!initialised) {
		return -EINVAL;
	}

	uint32_t a;
	k_spinlock_key_t key = k_spin_lock(&ble_lock);

	switch (op) {
	case PROFILE_SELECT:
		a = remappr_profile_select(&profile_mgr, idx);
		break;
	case PROFILE_NEXT:
		a = remappr_profile_next(&profile_mgr);
		break;
	case PROFILE_PREV:
		a = remappr_profile_prev(&profile_mgr);
		break;
	default:
		a = remappr_profile_clear(&profile_mgr, idx);
		break;
	}
	k_spin_unlock(&ble_lock, key);

	remappr_ble_apply_action(NULL, a);
	return 0;
}

int remappr_ble_select_profile(uint8_t idx)
{
	return profile_op(PROFILE_SELECT, idx);
}

int remappr_ble_next_profile(void)
{
	return profile_op(PROFILE_NEXT, 0U);
}

int remappr_ble_prev_profile(void)
{
	return profile_op(PROFILE_PREV, 0U);
}

int remappr_ble_clear_profile(uint8_t idx)
{
	return profile_op(PROFILE_CLEAR, idx);
}

/* ---- init ---------------------------------------------------------------- */

/* Create the identities up to the last slot's (SLOT_ID(count - 1)), beyond the
 * default (id 0), so each slot bonds on its own; on a BLE peer image id 0 is
 * the peer's. */
static int create_identities(uint8_t count)
{
	size_t have = CONFIG_BT_ID_MAX;

	bt_id_get(NULL, &have); /* number of existing identities */
	for (size_t i = have; i < count; i++) {
		int id = bt_id_create(NULL, NULL);

		if (id < 0) {
			LOG_ERR("bt_id_create failed (%d) at slot %zu", id, i);
			return id;
		}
	}
	return 0;
}

int remappr_ble_init(void)
{
	uint8_t count;
	int err;

	err = bt_enable(NULL);
	if (err) {
		LOG_ERR("bt_enable failed (%d)", err);
		return err;
	}

	if (IS_ENABLED(CONFIG_SETTINGS)) {
		/* settings_load() needs a registered backend; settings_subsys_init()
		 * registers it (idempotent if bt_enable already did). Calling it here
		 * removes the hidden reliance on bt_enable's CONFIG_BT_SETTINGS path. */
		(void)settings_subsys_init();
		(void)settings_load();
	}

	count = CONFIG_REMAPPR_PROFILE_SLOT_COUNT;
	if (count > REMAPPR_PSLOT_MAX) {
		count = REMAPPR_PSLOT_MAX;
	}

	err = create_identities(SLOT_ID(count));
	if (err) {
		return err;
	}

	(void)bt_conn_auth_info_cb_register(&auth_info_callbacks);

	err = hids_init();
	if (err) {
		LOG_ERR("HIDS init failed (%d)", err);
		return err;
	}

	count = remappr_profile_init(&profile_mgr, count);

	/* Seed the manager's per-slot bonded flags from persisted bonds so a slot
	 * that already has a stored pairing advertises for reconnect, not open
	 * pairing, after a reboot. */
	for (uint8_t i = 0; i < count; i++) {
		if (bond_exists(i)) {
			(void)remappr_profile_on_bonded(&profile_mgr, i);
		}
	}

	(void)bt_bas_set_battery_level(100);

	initialised = true;

	/* Bring advertising up for the active slot. */
	remappr_ble_apply_action(NULL, remappr_profile_start(&profile_mgr));

	LOG_INF("Remappr BLE HOGP up (%u profile slots)", count);
#if defined(CONFIG_REMAPPR_CLUSTER_BLE_PEER)
	remappr_peer_ble_start(); /* the stack and its settings are up (§8.5) */
#endif
	return 0;
}

int remappr_ble_set_battery(uint8_t soc_percent)
{
	if (!initialised) {
		return -EAGAIN;
	}
	/* BAS levels are 0..100; an unknown reading (0xFF) leaves the last value
	 * in place rather than reporting a bogus charge. */
	if (soc_percent > 100U) {
		return -EINVAL;
	}
	return bt_bas_set_battery_level(soc_percent);
}

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
/* P2: keep the BLE Battery Service current from the battery service, a direct
 * BLE host's only source of the charge. BAS notifies only on a change, so an
 * unchanged reading costs nothing on air; an unknown one is refused above. */
static void ble_battery_reading(const struct remappr_battery_reading *r)
{
	(void)remappr_ble_set_battery(r->soc_percent);
}

REMAPPR_BATTERY_LISTENER_DEFINE(ble_battery, .reading = ble_battery_reading);
#endif
