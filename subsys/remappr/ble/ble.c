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
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/ble.h>
#include <remappr/hid_report.h>
#include <remappr/profile_slots.h>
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
#if defined(CONFIG_REMAPPR_BLE_CONSUMER) || defined(CONFIG_REMAPPR_BLE_SYSCTRL)
#define REMAPPR_BLE_REPORT_IDS 1
#define HID_REPORT_ID_KEYS            0x01U
#define HID_REPORT_ID_CONSUMER        0x02U
#define HID_REPORT_ID_SYSCTRL         0x03U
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

#if defined(CONFIG_REMAPPR_BLE_CONSUMER) && defined(CONFIG_REMAPPR_BLE_SYSCTRL)
BT_HIDS_DEF(hids_obj, OUTPUT_REPORT_MAX_LEN, INPUT_REPORT_KEYS_MAX_LEN,
	    INPUT_REPORT_CONSUMER_MAX_LEN, INPUT_REPORT_SYSCTRL_MAX_LEN);
#elif defined(CONFIG_REMAPPR_BLE_CONSUMER)
BT_HIDS_DEF(hids_obj, OUTPUT_REPORT_MAX_LEN, INPUT_REPORT_KEYS_MAX_LEN,
	    INPUT_REPORT_CONSUMER_MAX_LEN);
#elif defined(CONFIG_REMAPPR_BLE_SYSCTRL)
BT_HIDS_DEF(hids_obj, OUTPUT_REPORT_MAX_LEN, INPUT_REPORT_KEYS_MAX_LEN,
	    INPUT_REPORT_SYSCTRL_MAX_LEN);
#else
BT_HIDS_DEF(hids_obj, OUTPUT_REPORT_MAX_LEN, INPUT_REPORT_KEYS_MAX_LEN);
#endif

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
	0x25, 0x65,       /* Logical Maximum (101) */                          \
	0x05, 0x07,       /* Usage Page (Key Codes) */                         \
	0x19, 0x00,       /* Usage Minimum (0) */                              \
	0x29, 0x65,       /* Usage Maximum (101) */                            \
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
 * matches the USB system-control descriptor (REMAPPR_HID_SYSTEM_REPORT_DESC), so
 * the same usage rides either transport unchanged. */
#define REMAPPR_BLE_SYSCTRL_COLLECTION                                         \
	0x05, 0x01,       /* Usage Page (Generic Desktop) */                   \
	0x09, 0x80,       /* Usage (System Control) */                         \
	0xA1, 0x01,       /* Collection (Application) */                       \
	0x85, HID_REPORT_ID_SYSCTRL,                                           \
	0x15, 0x00,       /* Logical Minimum (0) */                            \
	0x26, 0xB7, 0x00, /* Logical Maximum (0xB7) */                         \
	0x19, 0x00,       /* Usage Minimum (0) */                              \
	0x2A, 0xB7, 0x00, /* Usage Maximum (0xB7) */                           \
	0x75, 0x10,       /* Report Size (16) */                               \
	0x95, 0x01,       /* Report Count (1) */                               \
	0x81, 0x00,       /* Input (Data, Array, Abs) */                       \
	0xC0              /* End Collection (system control) */

static const uint8_t kbd_report_map[] = {
	REMAPPR_BLE_KBD_COLLECTION,
#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
	REMAPPR_BLE_CONSUMER_COLLECTION,
#endif
#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
	REMAPPR_BLE_SYSCTRL_COLLECTION,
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

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

/* Glue state. Single-peer at a time (the active slot's link). */
static struct remappr_profile_mgr profile_mgr;
static struct remappr_kbd_state kbd_state;
static struct bt_conn *active_conn;
static atomic_t notif_enabled;
static bool initialised;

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

/* Start advertising for the active slot. When @p bonded, restrict connections
 * to the slot's bonded peer (reconnect only, no new pairing); otherwise open
 * connectable + general-discoverable pairing. */
static void start_adv(bool bonded)
{
	uint8_t id = remappr_profile_active(&profile_mgr);
	struct bt_le_adv_param param = {
		.id = id,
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
		bt_foreach_bond(id, fal_add_cb, NULL);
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

static bool bond_exists(uint8_t id)
{
	bool found = false;

	bt_foreach_bond(id, bond_exists_cb, &found);
	return found;
}

/* Delete any bond whose slot the manager no longer considers bonded. The action
 * bitmask carries only UNBOND, not which slot, so we reconcile every slot's
 * stored bond against the manager's view — this covers clearing the active or a
 * background slot alike. */
static void reconcile_bonds(void)
{
	for (uint8_t i = 0; i < profile_mgr.count; i++) {
		const struct remappr_pslot *s = remappr_profile_slot(&profile_mgr, i);

		if (s != NULL && !s->bonded && bond_exists(i)) {
			(void)bt_unpair(i, BT_ADDR_LE_ANY);
			LOG_INF("unbonded slot %u", i);
		}
	}
}

/* ---- action application -------------------------------------------------- */

void remappr_ble_apply_action(void *user, uint32_t action)
{
	ARG_UNUSED(user);

	if (!initialised || action == REMAPPR_PSLOT_ACT_NONE) {
		return;
	}

	/* Tear down the old link before bringing up the new one. */
	if (action & REMAPPR_PSLOT_ACT_STOP_ADV) {
		(void)bt_le_adv_stop();
	}
	if ((action & REMAPPR_PSLOT_ACT_DISCONNECT) && active_conn != NULL) {
		(void)bt_conn_disconnect(active_conn,
					 BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
	if (action & REMAPPR_PSLOT_ACT_UNBOND) {
		reconcile_bonds();
	}
	if (action & REMAPPR_PSLOT_ACT_ADV_DIRECTED) {
		start_adv(true);
	}
	if (action & REMAPPR_PSLOT_ACT_ADV_PAIRABLE) {
		start_adv(false);
	}
}

/* ---- connection / pairing callbacks -------------------------------------- */

/* Slot a connection belongs to == its bt_id, since slot i advertises as id i. */
static uint8_t conn_slot(struct bt_conn *conn)
{
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) == 0 && info.id < profile_mgr.count) {
		return info.id;
	}
	return remappr_profile_active(&profile_mgr);
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	uint8_t slot = conn_slot(conn);

	if (err) {
		LOG_WRN("connection failed (slot %u, err %u)", slot, err);
		start_adv(bond_exists(remappr_profile_active(&profile_mgr)));
		return;
	}

	if (active_conn == NULL) {
		active_conn = bt_conn_ref(conn);
	}
	atomic_set(&notif_enabled, 0);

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
	(void)remappr_profile_on_connected(&profile_mgr, slot);
	LOG_INF("connected (slot %u)", slot);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	uint8_t slot = conn_slot(conn);

#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	/* Release the control channel + queue a session reset if this was the
	 * control owner (a no-op for any other connection). */
	remappr_ble_control_on_disconnect(conn);
#endif

	(void)bt_hids_disconnected(&hids_obj, conn);

	if (conn == active_conn) {
		bt_conn_unref(active_conn);
		active_conn = NULL;
		atomic_set(&notif_enabled, 0);

		/* on_disconnected re-advertises the active slot so the link
		 * auto-recovers (directed if still bonded, else pairable). */
		uint32_t a = remappr_profile_on_disconnected(&profile_mgr, slot);

		remappr_ble_apply_action(NULL, a);
	}
	LOG_INF("disconnected (slot %u, reason %u)", slot, reason);
}

static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	if (err) {
		LOG_WRN("security failed (level %u, err %d)", level, err);
	} else {
		LOG_DBG("security level %u", level);
	}
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	uint8_t slot = conn_slot(conn);

	if (bonded) {
		(void)remappr_profile_on_bonded(&profile_mgr, slot);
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

static void inp_rep_notif_handler(enum bt_hids_notify_evt evt)
{
	atomic_set(&notif_enabled,
		   evt == BT_HIDS_CCCD_EVT_NOTIFY_ENABLED ? 1 : 0);
}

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
	inp->handler = inp_rep_notif_handler;
	init.inp_rep_group_init.cnt++;

#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
	inp = &init.inp_rep_group_init.reports[INPUT_REP_CONSUMER_IDX];
	inp->size = INPUT_REPORT_CONSUMER_MAX_LEN;
	inp->id = HID_REPORT_ID_CONSUMER;
	inp->handler = inp_rep_notif_handler; /* same subscribe-tracking handler */
	init.inp_rep_group_init.cnt++;
#endif

#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
	inp = &init.inp_rep_group_init.reports[INPUT_REP_SYSCTRL_IDX];
	inp->size = INPUT_REPORT_SYSCTRL_MAX_LEN;
	inp->id = HID_REPORT_ID_SYSCTRL;
	inp->handler = inp_rep_notif_handler;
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

bool remappr_ble_ready(void)
{
	return active_conn != NULL && atomic_get(&notif_enabled) != 0;
}

void remappr_ble_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_ble_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

int remappr_ble_submit(void)
{
	uint8_t report[REMAPPR_KBD_BOOT_LEN];
	size_t len;

	if (!remappr_ble_ready()) {
		return -EAGAIN;
	}

	len = remappr_kbd_build_boot(&kbd_state, report);
	return bt_hids_inp_rep_send(&hids_obj, active_conn, INPUT_REP_KEYS_IDX,
				    report, len, NULL);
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
	return bt_hids_inp_rep_send(&hids_obj, active_conn, INPUT_REP_CONSUMER_IDX,
				    report, sizeof(report), NULL);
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
	return bt_hids_inp_rep_send(&hids_obj, active_conn, INPUT_REP_SYSCTRL_IDX,
				    report, sizeof(report), NULL);
}
#endif /* CONFIG_REMAPPR_BLE_SYSCTRL */

/* ---- profile control ----------------------------------------------------- */

struct remappr_profile_mgr *remappr_ble_profiles(void)
{
	return initialised ? &profile_mgr : NULL;
}

int remappr_ble_select_profile(uint8_t idx)
{
	if (!initialised) {
		return -EINVAL;
	}
	remappr_ble_apply_action(NULL, remappr_profile_select(&profile_mgr, idx));
	return 0;
}

int remappr_ble_next_profile(void)
{
	if (!initialised) {
		return -EINVAL;
	}
	remappr_ble_apply_action(NULL, remappr_profile_next(&profile_mgr));
	return 0;
}

int remappr_ble_prev_profile(void)
{
	if (!initialised) {
		return -EINVAL;
	}
	remappr_ble_apply_action(NULL, remappr_profile_prev(&profile_mgr));
	return 0;
}

int remappr_ble_clear_profile(uint8_t idx)
{
	if (!initialised) {
		return -EINVAL;
	}
	remappr_ble_apply_action(NULL, remappr_profile_clear(&profile_mgr, idx));
	return 0;
}

/* ---- init ---------------------------------------------------------------- */

/* Create one bt_id identity per profile slot beyond the default (id 0), so each
 * slot bonds independently. Requires CONFIG_BT_ID_MAX >= slot count. */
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

	err = create_identities(count);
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
