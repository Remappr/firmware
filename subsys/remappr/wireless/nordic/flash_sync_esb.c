/*
 * The nRF flash driver's radio synchronization on an ESB image
 * (zephyr/drivers/flash/soc_flash_nrf.h, "sync backend API").
 *
 * The CPU halts while the NVMC erases, radio ISRs included. Unsynchronized, the
 * driver runs the slices of a partial erase back to back: a 16 KB config slot
 * keeps the radio deaf for ~0.5 s, the ESB peer link drops and the members elect
 * another coordinator. Here every slice is followed by a sleep, in which the
 * radio answers and the other threads run.
 *
 * The radio is parked during the slice itself. A listening ESB radio starts its
 * ACK by a hardware short and counts on the ISR to swap the packet pointer in
 * time; with the CPU halted it would acknowledge the peer's frame with that very
 * frame, and the peer would take a lost frame for a delivered one.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/kernel.h>

#include <esb.h>
#include <soc_flash_nrf.h>

/* As long as the slice, so a frame lost to one finds the radio on a retry. */
#define GAP           K_MSEC(CONFIG_SOC_FLASH_NRF_PARTIAL_ERASE_MS)
/* Below one erase slice, so each ends the turn; a write gets this long. */
#define TURN_US       (CONFIG_SOC_FLASH_NRF_PARTIAL_ERASE_MS * USEC_PER_MSEC / 2U)
/* A frame with all its retries is on air for under 5 ms (phy_esb_dev.c). */
#define TX_WAIT_STEP  K_USEC(500)
#define TX_WAIT_STEPS 10

static uint32_t turn_start; /* the driver's lock admits one operation at a time */

int nrf_flash_sync_init(void)
{
	return 0;
}

void nrf_flash_sync_set_context(uint32_t duration)
{
	ARG_UNUSED(duration); /* fixed turns */
}

bool nrf_flash_sync_is_required(void)
{
	return !k_is_in_isr() && !k_is_pre_kernel(); /* else it cannot sleep */
}

void nrf_flash_sync_get_timestamp_begin(void)
{
	turn_start = k_cycle_get_32();
}

bool nrf_flash_sync_check_time_limit(uint32_t iteration)
{
	ARG_UNUSED(iteration);
	return k_cyc_to_us_floor32(k_cycle_get_32() - turn_start) >= TURN_US;
}

/* One turn with the radio parked. The scheduler lock keeps the radio's own
 * thread from starting it again. */
static int parked_turn(struct flash_op_desc *op_desc)
{
	k_sched_lock();
	int stopped = esb_stop_rx();

	/* Transmitting (-EPERM): let the frame and its retries finish. */
	for (int i = 0; stopped == -EPERM && !esb_is_idle() && i < TX_WAIT_STEPS; i++) {
		k_sched_unlock();
		k_sleep(TX_WAIT_STEP);
		k_sched_lock();
		stopped = esb_stop_rx();
	}
	int rc = op_desc->handler(op_desc->context);

	if (stopped == 0) {
		(void)esb_start_rx();
	}
	k_sched_unlock();
	return rc;
}

int nrf_flash_sync_exe(struct flash_op_desc *op_desc)
{
	int rc;

	while ((rc = parked_turn(op_desc)) == FLASH_OP_ONGOING) {
		k_sleep(GAP);
	}
	return rc;
}
