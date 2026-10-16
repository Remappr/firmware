/*
 * Remappr config blob — SENSOR table decoder (sensor-settings plan §4): the
 * settings a config gives the device's sensors, as (sensor, registry id,
 * value) entries. Decodes the optional TBL_SENSOR (layout documented in
 * include/remappr/config_blob.h). Pure C, bounds-checked, unit-tested on
 * native_sim. Whether each entry fits a sensor present is checked by the
 * sensor subsystem against the adapters' descriptors.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — table decoder mirroring decode_joystick.c; guard clauses, one caller (the sensor subsystem)

#include <remappr/byte_order.h>
#include <remappr/config_blob.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_sensor(const uint8_t *buf, size_t len,
				 struct remappr_sensor_entry *out, uint16_t cap,
				 uint16_t *count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*count = 0U;
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_SENSOR, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent keeps the defaults */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_SENSOR_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint8_t n = data[0];

	if ((uint32_t)n * REMAPPR_SENSOR_TBL_ENTRY_LEN > dlen - REMAPPR_SENSOR_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (n > cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	for (uint8_t i = 0; i < n; i++) {
		const uint8_t *e = &data[REMAPPR_SENSOR_TBL_HDR_LEN + i * REMAPPR_SENSOR_TBL_ENTRY_LEN];

		out[i] = (struct remappr_sensor_entry){
			.sensor = e[0],
			.id = e[1],
			.value = (int32_t)rd_u32(&e[4]),
		};
	}
	*count = n;
	return REMAPPR_CONFIG_OK;
}
