/*
 * esb_phy_caps.h — the single source of truth for the ESB backend's caps,
 * shared by the device backend (phy_esb_dev.c) and the dongle hub backend
 * (phy_esb_hub.c, both in this folder) so the two ESB caps instances cannot
 * drift.
 *
 * Pure data describing what the existing ESB code already does on air; nothing
 * here changes a register or a timing. The numeric facts are exposed as plain
 * macros (integer constant expressions) so they can feed both the runtime
 * struct initializer AND the compile-time REMAPPR_PHY_ASSERT_CAPS() guard
 * (which cannot read struct members — see radio_phy.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#ifndef REMAPPR_SUBSYS_RADIO_LINK_ESB_PHY_CAPS_H_
#define REMAPPR_SUBSYS_RADIO_LINK_ESB_PHY_CAPS_H_

#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>

#ifndef CONFIG_ESB_MAX_PAYLOAD_LENGTH
#define CONFIG_ESB_MAX_PAYLOAD_LENGTH 82
#endif

/*
 * ESB facts, published verbatim from what ESB already does:
 *   max_payload  = CONFIG_ESB_MAX_PAYLOAD_LENGTH (82, == REMAPPR_RADIO_PKT_MAX)
 *   num_pipes    = 8  (pairing pipe 0 + bonded 1..REMAPPR_RADIO_MAX_DEVICES)
 *   num_channels = REMAPPR_RADIO_CHANNEL_MAX + 1 (101: 0..100)
 *   rate_bps     = 2000000  (ESB_BITRATE_2MBPS, DPL)
 *   hw_crc/hw_ack= true  (hardware CRC; selective_auto_ack on bonded pipes)
 *   addr_model   = base + per-pipe prefix
 */
#define REMAPPR_ESB_CAPS_MAX_PAYLOAD  CONFIG_ESB_MAX_PAYLOAD_LENGTH
#define REMAPPR_ESB_CAPS_NUM_PIPES    (REMAPPR_RADIO_MAX_DEVICES + 1U)
#define REMAPPR_ESB_CAPS_NUM_CHANNELS (REMAPPR_RADIO_CHANNEL_MAX + 1U)
#define REMAPPR_ESB_CAPS_RATE_BPS     2000000U

#define REMAPPR_ESB_PHY_CAPS_INIT(role_name)                                  \
	{                                                                     \
		.name = (role_name),                                          \
		.max_payload = REMAPPR_ESB_CAPS_MAX_PAYLOAD,                  \
		.num_pipes = REMAPPR_ESB_CAPS_NUM_PIPES,                      \
		.num_channels = REMAPPR_ESB_CAPS_NUM_CHANNELS,               \
		.rate_bps = REMAPPR_ESB_CAPS_RATE_BPS,                        \
		.hw_crc = true,                                              \
		.hw_ack = true,                                              \
		.addr_model = REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX,             \
	}

/* Invoke in the ESB TU after the caps instance (constant-expression operands). */
#define REMAPPR_ESB_PHY_ASSERT_CAPS()                                         \
	REMAPPR_PHY_ASSERT_CAPS(REMAPPR_ESB_CAPS_MAX_PAYLOAD,                  \
				REMAPPR_ESB_CAPS_NUM_PIPES,                   \
				REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX, 1)

#endif /* REMAPPR_SUBSYS_RADIO_LINK_ESB_PHY_CAPS_H_ */
