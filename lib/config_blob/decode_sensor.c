/*
 * Remappr config blob — PART table decoder (docs/protocols/part-wire-v1.md §2): the
 * settings a config gives the device's parts, as (part, registry id, channel,
 * value) entries. Decodes the optional TBL_PART (layout documented in
 * lib/config_blob/include/remappr/config_blob.h). Pure C, bounds-checked, unit-tested on
 * native_sim. Whether each entry fits a sensor present is checked by the
 * sensor subsystem against the adapters' descriptors.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — table decoder mirroring decode_joystick.c; guard clauses, one caller (the sensor subsystem)

#include <remappr/byte_order.h>
#include <remappr/config_blob.h>

#define TBL_VERSION_MIN 1U /* channel byte reserved (0)  */
#define TBL_VERSION_MAX 2U /* channel byte names a channel */

int remappr_config_decode_sensor(const uint8_t *buf, size_t len,
				 struct remappr_part_entry *out, uint16_t cap,
				 uint16_t *count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*count = 0U;
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_SENSOR, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent keeps the defaults */
	}
	if (ver < TBL_VERSION_MIN || ver > TBL_VERSION_MAX) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_SENSOR_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint16_t n = rd_u16(data);

	if ((uint32_t)n * REMAPPR_SENSOR_TBL_ENTRY_LEN > dlen - REMAPPR_SENSOR_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (n > cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	for (uint16_t i = 0; i < n; i++) {
		const uint8_t *e = &data[REMAPPR_SENSOR_TBL_HDR_LEN + i * REMAPPR_SENSOR_TBL_ENTRY_LEN];

		if (ver == TBL_VERSION_MIN && e[2] != 0U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME; /* v1 has no channels */
		}
		out[i] = (struct remappr_part_entry){
			.sensor = e[0],
			.id = e[1],
			.ch = e[2],
			.value = (int32_t)rd_u32(&e[4]),
		};
	}
	*count = n;
	return REMAPPR_CONFIG_OK;
}
