# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_ble_notify_test)

target_sources(app PRIVATE src/test_ble_notify.c)

# The real BLE glue (subsys/remappr/ble/ble.c) runs against stubs: native_sim
# has no controller, so every host call it makes is redirected to a __wrap_
# function in the test (src/test_ble_notify.c).
foreach(fn
	bt_enable bt_id_get bt_id_create bt_conn_auth_info_cb_register
	bt_hids_init bt_hids_connected bt_hids_disconnected bt_hids_inp_rep_send_userdata
	bt_bas_set_battery_level bt_le_adv_start bt_le_adv_stop
	bt_le_filter_accept_list_clear bt_le_filter_accept_list_add bt_foreach_bond
	bt_conn_get_info bt_conn_ref bt_conn_unref bt_conn_set_security
	bt_conn_foreach bt_conn_disconnect bt_unpair
	settings_subsys_init settings_load)
	zephyr_link_libraries(-Wl,--wrap=${fn})
endforeach()

# The BLE peer variant (§8.5): identity 0 is the peer link's and the host slots
# move up one. CONFIG_REMAPPR_CLUSTER_BLE_PEER needs a whole cluster image, so
# the scenario defines it for the glue directly.
if(BLE_PEER)
	zephyr_compile_definitions(CONFIG_REMAPPR_CLUSTER_BLE_PEER=1)
endif()
