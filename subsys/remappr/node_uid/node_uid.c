// pattern-check: skip — one cached accessor over hwinfo.
/*
 * Stable node UID (subsys/remappr/node_uid/include/remappr/node_uid.h, §9.4).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/byteorder.h>

#include <remappr/node_uid.h>

/* Hwinfo ids are at most 16 bytes on every supported chip. */
#define DEVID_MAX 16

int remappr_node_uid(uint8_t out[REMAPPR_NODE_UID_LEN])
{
	static uint8_t uid[REMAPPR_NODE_UID_LEN];
	static int rc = 1; /* 1 = not read yet */

	if (rc == 1) {
		uint8_t devid[DEVID_MAX];
		ssize_t got = hwinfo_get_device_id(devid, sizeof(devid));

		if (got > 0) {
			sys_put_le64(remappr_uid_hash(devid, (size_t)got), uid);
			rc = 0;
		} else {
			rc = (got < 0) ? (int)got : -ENODATA;
		}
	}
	memcpy(out, uid, sizeof(uid));
	return rc;
}
