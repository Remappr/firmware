# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# Zephyr Bluetooth host: use after free of an ATT channel (sdk-nrf v3.3.0).
#
# A connection that drops with ATT data still queued frees its channel first and
# completes the queued buffers later, on the system work queue. That completion
# (att_on_sent_cb) reads the freed channel: its first word is now the slab's
# free-list link, so the "still attached?" check passes on garbage once two more
# channels are free (CONFIG_BT_MAX_CONN >= 3, as in a BLE peer image) and the CPU
# faults. Seen on hardware 2026-12-21: the coordinator crashed each time its BLE
# half lost power.
#
# The fix makes the queued buffers forget the channel before it is freed, as
# upstream Zephyr does since dfdea9bad8d9 (zephyrproject-rtos/zephyr#110416,
# 2026-06-05), which our sdk-nrf release predates. It is compiled from a corrected copy in the build directory, so the Zephyr checkout
# stays as west left it and every build (local, CI, user builds) gets it.
#
# Once the SDK has the upstream fix this does nothing and says so: delete the
# file and its include in the module CMakeLists.txt.

set(att_c ${ZEPHYR_BASE}/subsys/bluetooth/host/att.c)
set(att_fixed ${CMAKE_BINARY_DIR}/remappr_compat/att.c)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${att_c})
file(READ ${att_c} att_src)

string(FIND "${att_src}" "tx_meta_data_storage[i].att_chan == chan" att_upstream)
if(NOT att_upstream EQUAL -1)
  message(STATUS "Remappr: Zephyr has the ATT fix; compat/zephyr_att_released.cmake can go.")
  return()
endif()

set(att_anchor "	k_mem_slab_free(&chan_slab, (void *)chan);\n")
string(FIND "${att_src}" "${att_anchor}" att_first)
string(FIND "${att_src}" "${att_anchor}" att_last REVERSE)
string(FIND "${att_src}" "tx_meta_data_storage[CONFIG_BT_ATT_TX_COUNT];" att_storage)
if(att_first EQUAL -1 OR NOT att_first EQUAL att_last OR att_storage EQUAL -1)
  message(FATAL_ERROR
    "Remappr: Zephyr's att.c changed, so the fix for its use after free no longer "
    "fits. A BLE image without it can crash when a connection drops. See "
    "compat/zephyr_att_released.cmake.")
endif()
string(REPLACE "${att_anchor}"
"	/* Remappr: buffers still queued complete after this; they must not look here. */
	for (size_t i = 0; i < ARRAY_SIZE(tx_meta_data_storage); i++) {
		if (tx_meta_data_storage[i].att_chan == chan) {
			tx_meta_data_storage[i].att_chan = NULL;
		}
	}
${att_anchor}" att_src "${att_src}")
file(CONFIGURE OUTPUT ${att_fixed} CONTENT "${att_src}" @ONLY)

get_target_property(att_sources subsys__bluetooth__host SOURCES)
set(att_swapped ${att_sources})
list(TRANSFORM att_swapped REPLACE "^(.*/)?att\\.c$" "${att_fixed}")
if(att_swapped STREQUAL att_sources)
  message(FATAL_ERROR "Remappr: att.c is not in Zephyr's Bluetooth host library any more; "
    "see compat/zephyr_att_released.cmake.")
endif()
set_property(TARGET subsys__bluetooth__host PROPERTY SOURCES ${att_swapped})
target_include_directories(subsys__bluetooth__host PRIVATE ${ZEPHYR_BASE}/subsys/bluetooth/host)
