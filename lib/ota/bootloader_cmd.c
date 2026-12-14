/*
 * Remappr BOOTLOADER_COMMAND wire codec (architecture plan §12/§22, M11): the
 * 5-byte body of the downstream BOOTLOADER_COMMAND control frame (node-bus pkt
 * 0x0C). See lib/ota/include/remappr/ota.h. Pure C, little-endian, fully bounds-checked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/ota.h>

#include <errno.h>

int remappr_bootloader_command_encode(const struct remappr_bootloader_command *c,
				      uint8_t out[REMAPPR_BOOTLOADER_COMMAND_LEN])
{
	if (c == NULL || out == NULL) {
		return -EINVAL;
	}
	out[0] = c->command;
	out[1] = c->flags;
	out[2] = c->image;
	out[3] = (uint8_t)(c->delay_ms & 0xFFU);
	out[4] = (uint8_t)((c->delay_ms >> 8) & 0xFFU);
	return (int)REMAPPR_BOOTLOADER_COMMAND_LEN;
}

int remappr_bootloader_command_decode(const uint8_t in[REMAPPR_BOOTLOADER_COMMAND_LEN],
				      struct remappr_bootloader_command *c)
{
	if (in == NULL || c == NULL) {
		return -EINVAL;
	}
	if (in[0] >= REMAPPR_BL_COMMAND_COUNT) {
		return -EINVAL; /* unknown command — no silent misbehavior (§36) */
	}
	c->command = in[0];
	c->flags = in[1];
	c->image = in[2];
	c->delay_ms = (uint16_t)((uint16_t)in[3] | ((uint16_t)in[4] << 8));
	return 0;
}
