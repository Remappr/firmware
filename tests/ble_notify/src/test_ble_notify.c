/*
 * BLE HOGP glue (subsys/remappr/ble/ble.c) and the host's per-report
 * subscriptions, native_sim. There is no controller here: every Bluetooth host
 * call the glue makes is linked to a __wrap_ stub below (CMakeLists.txt), so
 * the glue runs unmodified. The stubs record the HIDS init parameters (to reach
 * each input report's CCCD handler, as the HIDS service would) and every input
 * report the glue tries to notify.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include <bluetooth/services/hids.h>

#include <remappr/ble.h>
#include <remappr/hid_report.h>
#include <remappr/radio_proto.h>

/* The report IDs the glue puts on the map (subsys/remappr/ble/ble.c). */
#define ID_KEYS     0x01U
#define ID_CONSUMER 0x02U
#define ID_SYSCTRL  0x03U
#define ID_MOUSE    0x04U

/* ---- Bluetooth host stubs ------------------------------------------------- */

static struct bt_hids_inp_rep inp_reps[CONFIG_BT_HIDS_INPUT_REP_MAX];
static uint8_t inp_rep_cnt;
static uint8_t fake_conn_mem[16] __aligned(8);
#define FAKE_CONN ((struct bt_conn *)fake_conn_mem)

/* Input reports the glue handed to HIDS, by report index. */
static uint32_t sent[CONFIG_BT_HIDS_INPUT_REP_MAX];

int __wrap_bt_enable(bt_ready_cb_t cb)
{
	ARG_UNUSED(cb);
	return 0;
}

void __wrap_bt_id_get(bt_addr_le_t *addrs, size_t *count)
{
	ARG_UNUSED(addrs);
	*count = CONFIG_BT_ID_MAX;
}

int __wrap_bt_id_create(bt_addr_le_t *addr, uint8_t *irk)
{
	ARG_UNUSED(addr);
	ARG_UNUSED(irk);
	return 0;
}

int __wrap_bt_conn_auth_info_cb_register(struct bt_conn_auth_info_cb *cb)
{
	ARG_UNUSED(cb);
	return 0;
}

int __wrap_bt_hids_init(struct bt_hids *hids_obj, const struct bt_hids_init_param *init)
{
	ARG_UNUSED(hids_obj);
	inp_rep_cnt = init->inp_rep_group_init.cnt;
	memcpy(inp_reps, init->inp_rep_group_init.reports, sizeof(inp_reps));
	return 0;
}

int __wrap_bt_hids_connected(struct bt_hids *hids_obj, struct bt_conn *conn)
{
	ARG_UNUSED(hids_obj);
	ARG_UNUSED(conn);
	return 0;
}

int __wrap_bt_hids_disconnected(struct bt_hids *hids_obj, struct bt_conn *conn)
{
	ARG_UNUSED(hids_obj);
	ARG_UNUSED(conn);
	return 0;
}

int __wrap_bt_hids_inp_rep_send_userdata(struct bt_hids *hids_obj, struct bt_conn *conn,
					 uint8_t rep_index, uint8_t const *rep, uint8_t len,
					 bt_gatt_complete_func_t cb, void *userdata)
{
	ARG_UNUSED(hids_obj);
	ARG_UNUSED(rep);
	ARG_UNUSED(len);
	ARG_UNUSED(cb);
	ARG_UNUSED(userdata);
	zassert_equal(conn, FAKE_CONN, "sent on the active link only");
	zassert_true(rep_index < ARRAY_SIZE(sent));
	sent[rep_index]++;
	return 0;
}

int __wrap_bt_bas_set_battery_level(uint8_t level)
{
	ARG_UNUSED(level);
	return 0;
}

int __wrap_bt_le_adv_start(const struct bt_le_adv_param *param, const struct bt_data *ad,
			   size_t ad_len, const struct bt_data *sd, size_t sd_len)
{
	ARG_UNUSED(param);
	ARG_UNUSED(ad);
	ARG_UNUSED(ad_len);
	ARG_UNUSED(sd);
	ARG_UNUSED(sd_len);
	return 0;
}

int __wrap_bt_le_adv_stop(void)
{
	return 0;
}

int __wrap_bt_le_filter_accept_list_clear(void)
{
	return 0;
}

int __wrap_bt_le_filter_accept_list_add(const bt_addr_le_t *addr)
{
	ARG_UNUSED(addr);
	return 0;
}

void __wrap_bt_foreach_bond(uint8_t id,
			    void (*func)(const struct bt_bond_info *info, void *user_data),
			    void *user_data)
{
	ARG_UNUSED(id);
	ARG_UNUSED(func);
	ARG_UNUSED(user_data); /* no bonds */
}

int __wrap_bt_conn_get_info(const struct bt_conn *conn, struct bt_conn_info *info)
{
	ARG_UNUSED(conn);
	memset(info, 0, sizeof(*info));
	info->type = BT_CONN_TYPE_LE;
	info->role = BT_CONN_ROLE_PERIPHERAL;
	info->id = 0U; /* slot 0, the active one */
	info->state = BT_CONN_STATE_CONNECTED;
	return 0;
}

struct bt_conn *__wrap_bt_conn_ref(struct bt_conn *conn)
{
	return conn;
}

void __wrap_bt_conn_unref(struct bt_conn *conn)
{
	ARG_UNUSED(conn);
}

int __wrap_bt_conn_set_security(struct bt_conn *conn, bt_security_t sec)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(sec);
	return 0;
}

void __wrap_bt_conn_foreach(enum bt_conn_type type,
			    void (*func)(struct bt_conn *conn, void *data), void *data)
{
	ARG_UNUSED(type);
	ARG_UNUSED(func);
	ARG_UNUSED(data);
}

int __wrap_bt_conn_disconnect(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);
	return 0;
}

int __wrap_bt_unpair(uint8_t id, const bt_addr_le_t *addr)
{
	ARG_UNUSED(id);
	ARG_UNUSED(addr);
	return 0;
}

int __wrap_settings_subsys_init(void)
{
	return 0;
}

int __wrap_settings_load(void)
{
	return 0;
}

/* ---- helpers -------------------------------------------------------------- */

/* The host writes the CCCD of the input report with @p id, as HIDS reports it. */
static void cccd(uint8_t id, bool enable)
{
	const enum bt_hids_notify_evt evt =
		enable ? BT_HIDS_CCCD_EVT_NOTIFY_ENABLED : BT_HIDS_CCCD_EVT_NOTIFY_DISABLED;

	for (uint8_t i = 0; i < inp_rep_cnt; i++) {
		if (inp_reps[i].id != id) {
			continue;
		}
		if (inp_reps[i].handler_ext != NULL) {
			inp_reps[i].handler_ext(id, evt);
		} else {
			zassert_not_null(inp_reps[i].handler);
			inp_reps[i].handler(evt);
		}
		return;
	}
	ztest_test_fail();
}

/* The report index of the input report with @p id. */
static uint8_t idx_of(uint8_t id)
{
	for (uint8_t i = 0; i < inp_rep_cnt; i++) {
		if (inp_reps[i].id == id) {
			return i;
		}
	}
	ztest_test_fail();
	return 0U;
}

static void conn_event(bool up)
{
	STRUCT_SECTION_FOREACH(bt_conn_cb, cb) {
		if (up && cb->connected != NULL) {
			cb->connected(FAKE_CONN, 0U);
		} else if (!up && cb->disconnected != NULL) {
			cb->disconnected(FAKE_CONN, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		}
	}
}

static const struct remappr_radio_mouse nudge = {.dx = 1};

/* ---- fixture -------------------------------------------------------------- */

static void *setup(void)
{
	zassert_equal(remappr_ble_init(), 0);
	zassert_equal(inp_rep_cnt, 4U, "keys, consumer, system control, mouse");
	return NULL;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(sent, 0, sizeof(sent));
	conn_event(true);
	k_msleep(1); /* let the profile actions run */
}

static void after(void *f)
{
	ARG_UNUSED(f);
	conn_event(false);
	k_msleep(1);
}

/* Baseline: a host that subscribes to everything gets every report. */
ZTEST(ble_notify, test_all_subscribed_all_delivered)
{
	cccd(ID_KEYS, true);
	cccd(ID_CONSUMER, true);
	cccd(ID_SYSCTRL, true);
	cccd(ID_MOUSE, true);

	zassert_true(remappr_ble_ready());
	zassert_equal(remappr_ble_submit(), 0);
	zassert_equal(remappr_ble_consumer(0x00E9U), 0);
	zassert_equal(remappr_ble_sysctrl(0x0082U), 0);
	zassert_equal(remappr_ble_mouse(&nudge), 0);
	zassert_equal(sent[idx_of(ID_KEYS)], 1U);
	zassert_equal(sent[idx_of(ID_CONSUMER)], 1U);
	zassert_equal(sent[idx_of(ID_SYSCTRL)], 1U);
	zassert_equal(sent[idx_of(ID_MOUSE)], 1U);
}

/* Audit 2026-11 #64, "gets none": the host unsubscribes one report (here the
 * consumer report) and keeps the others. Keyboard and mouse must keep flowing. */
ZTEST(ble_notify, test_unsubscribing_one_report_keeps_the_others)
{
	cccd(ID_KEYS, true);
	cccd(ID_CONSUMER, true);
	cccd(ID_MOUSE, true);
	cccd(ID_CONSUMER, false);

	zassert_true(remappr_ble_ready(), "the link still carries subscribed reports");
	zassert_equal(remappr_ble_submit(), 0, "keyboard is still subscribed");
	zassert_equal(remappr_ble_mouse(&nudge), 0, "mouse is still subscribed");
	zassert_equal(sent[idx_of(ID_KEYS)], 1U);
	zassert_equal(sent[idx_of(ID_MOUSE)], 1U);

	zassert_not_equal(remappr_ble_consumer(0x00E9U), 0, "consumer unsubscribed");
	zassert_equal(sent[idx_of(ID_CONSUMER)], 0U, "nothing sent on it");
}

/* Audit 2026-11 #64, "gets reports on the others": a host that subscribes to
 * one report only (here the consumer report) is not sent the keyboard report. */
ZTEST(ble_notify, test_one_subscription_does_not_open_the_others)
{
	cccd(ID_CONSUMER, true);

	zassert_equal(remappr_ble_consumer(0x00E9U), 0);
	zassert_equal(sent[idx_of(ID_CONSUMER)], 1U);

	zassert_not_equal(remappr_ble_submit(), 0, "keyboard never subscribed");
	zassert_not_equal(remappr_ble_mouse(&nudge), 0, "mouse never subscribed");
	zassert_equal(sent[idx_of(ID_KEYS)], 0U, "no keyboard report sent");
	zassert_equal(sent[idx_of(ID_MOUSE)], 0U, "no mouse report sent");
}

/* A new link starts with nothing subscribed, whatever the last one had. */
ZTEST(ble_notify, test_new_link_starts_unsubscribed)
{
	cccd(ID_KEYS, true);
	conn_event(false);
	conn_event(true);

	zassert_false(remappr_ble_ready());
	zassert_not_equal(remappr_ble_submit(), 0);
	zassert_equal(sent[idx_of(ID_KEYS)], 0U);
}

ZTEST_SUITE(ble_notify, NULL, setup, before, after, NULL);
