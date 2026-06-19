/*
 * Compile-time guard for the role manager's node-role mapping (§5/§29, Phase D).
 *
 * lib/role_mgr mirrors a few enum remappr_node_role bits as local #defines
 * because node_election.h (via node_proto.h) collides with capabilities.h on the
 * REMAPPR_CAP_* identifier space and so cannot share role_mgr's translation
 * unit. This file includes node_election.h ALONE (no capabilities.h / role_mgr.h)
 * and BUILD_ASSERTs that the authoritative bit values still match the literals
 * the resolver depends on — any drift breaks this build instead of silently
 * mis-seeding a role.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/node_election.h>
#include <zephyr/sys/util.h>

BUILD_ASSERT(REMAPPR_ROLE_IDLE == 0U,
	     "node-role IDLE drifted from role_mgr mirror");
BUILD_ASSERT(REMAPPR_ROLE_STANDALONE_MAIN == (1U << 0),
	     "node-role STANDALONE_MAIN drifted from role_mgr mirror");
BUILD_ASSERT(REMAPPR_ROLE_USB_OUTPUT == (1U << 4),
	     "node-role USB_OUTPUT drifted from role_mgr mirror");
BUILD_ASSERT(REMAPPR_ROLE_RADIO_OUTPUT == (1U << 5),
	     "node-role RADIO_OUTPUT drifted from role_mgr mirror");
