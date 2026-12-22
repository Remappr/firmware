/*
 * Zephyr flash_map backend for the dual-slot config store (§19). Slot 0 maps to
 * the config_a partition, slot 1 to config_b (frozen flash map, §22). The pure
 * selection/staging logic lives in lib/config_store; this only moves bytes.
 *
 * Write contract: the store writes sequentially in ascending offset, and the
 * control layer sizes chunks to the flash write-block (§18), so flash_area
 * writes stay aligned. Reads and erases have no such constraint.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_store.h>

#include <zephyr/kernel.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_cfgstore, CONFIG_REMAPPR_CONFIG_STORE_LOG_LEVEL);

#define SLOT_A_ID FIXED_PARTITION_ID(config_a_partition)
#define SLOT_B_ID FIXED_PARTITION_ID(config_b_partition)
#define SLOT_SIZE FIXED_PARTITION_SIZE(config_a_partition)

BUILD_ASSERT(FIXED_PARTITION_SIZE(config_a_partition) ==
		     FIXED_PARTITION_SIZE(config_b_partition),
	     "config slots must be equal size");

static uint8_t slot_id(uint8_t slot)
{
	return slot == 0U ? SLOT_A_ID : SLOT_B_ID;
}

static int be_read(void *ctx, uint8_t slot, uint32_t off, void *dst, size_t len)
{
	const struct flash_area *fa;
	int rc;

	ARG_UNUSED(ctx);
	rc = flash_area_open(slot_id(slot), &fa);
	if (rc != 0) {
		return rc;
	}
	rc = flash_area_read(fa, off, dst, len);
	flash_area_close(fa);
	return rc;
}

static int be_erase(void *ctx, uint8_t slot)
{
	const struct flash_area *fa;
	int rc;

	ARG_UNUSED(ctx);
	rc = flash_area_open(slot_id(slot), &fa);
	if (rc != 0) {
		return rc;
	}

	/* A slot erase busy-waits in the driver (nRF52 without a radio sync: ~0.5 s
	 * for 16 KB). At the caller's priority that starves the node bus: a
	 * coordinator's beacons stop and its members elect another one. Erase below
	 * every working thread. */
	const k_tid_t me = k_current_get();
	const int prio = k_thread_priority_get(me);

	k_thread_priority_set(me, K_LOWEST_APPLICATION_THREAD_PRIO);
	rc = flash_area_erase(fa, 0, fa->fa_size);
	k_thread_priority_set(me, prio);
	flash_area_close(fa);
	return rc;
}

static int be_write(void *ctx, uint8_t slot, uint32_t off, const void *src,
		    size_t len)
{
	const struct flash_area *fa;
	int rc;

	ARG_UNUSED(ctx);
	rc = flash_area_open(slot_id(slot), &fa);
	if (rc != 0) {
		return rc;
	}
	rc = flash_area_write(fa, off, src, len);
	flash_area_close(fa);
	return rc;
}

static const struct remappr_flash_backend flash_backend = {
	.ctx = NULL,
	.slot_size = SLOT_SIZE,
	.read = be_read,
	.erase = be_erase,
	.write = be_write,
};

const struct remappr_flash_backend *remappr_config_store_flash_backend(void)
{
	return &flash_backend;
}
