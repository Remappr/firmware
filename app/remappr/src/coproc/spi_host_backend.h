/*
 * Radio coprocessor SPI-host transport backend interface (§14, M7.5c).
 *
 * The SPI-host bridge is split into a portable CORE (spi_host.c — the outbound
 * queue, the inbound dispatch/radio glue, DATA_READY, the status thread and the
 * control-frame forward hook) and a swappable TRANSPORT BACKEND that drives the
 * SPI peripheral. The core is MCU-agnostic; each backend owns exactly one
 * vendor's SPIS hardware and its re-arm discipline.
 *
 * Two backends ship today, selected at build time by Kconfig
 * (REMAPPR_COPROC_SPIS_ALWAYS_ARMED, see app/remappr/src/coproc/Kconfig):
 *
 *   spi_host_zephyr.c    default. Zephyr `spi_transceive` in SPI_OP_MODE_SLAVE:
 *                        one blocking transceive per master transaction. Runs on
 *                        ANY Zephyr target with a SPI-slave driver — this is the
 *                        portable path for a non-Nordic coprocessor.
 *   spi_host_nrfx_spis.c opt-in, nRF only. nrfx_spis kept always armed with a
 *                        double buffer, re-armed in the completion ISR, to close
 *                        the last rapid-stress relayed-read re-arm gap. May cost
 *                        power on a duty-cycled node — hence opt-in.
 *
 * PORTING TO ANOTHER COPROCESSOR MCU: the portable Zephyr backend already works
 * anywhere. Only add a new backend TU if that MCU has an always-armed SPIS
 * primitive worth the power/complexity — implement this interface, expose it
 * from coproc_spis_backend(), and gate its TU in CMakeLists.txt on a new Kconfig
 * option. No core change is needed.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_COPROC_SPI_HOST_BACKEND_H_
#define REMAPPR_COPROC_SPI_HOST_BACKEND_H_

#include <stddef.h>
#include <stdint.h>

/**
 * Hooks the shared SPI-host core exposes to a transport backend. The backend
 * drives the SPIS hardware and calls these to move frame bytes across the seam;
 * everything protocol-level (queueing, decode, dispatch, DATA_READY) stays in
 * the core.
 */
struct coproc_spis_core {
	/**
	 * Stage the next outbound frame into @p tx (capacity @p cap must be at
	 * least REMAPPR_SPI_LINK_FRAME_MAX). Encodes the queued frame and returns
	 * its byte length, or NOP-pads @p tx and returns 0 when the outbound queue
	 * is idle. Also drives DATA_READY (asserted while a real frame is staged).
	 * ISR-safe: the outbound queue is read with K_NO_WAIT and the GPIO write is
	 * IRQ-safe, so the nrfx backend calls it from its completion ISR and the
	 * Zephyr backend from its arm thread. Each call DEQUEUES the frame it
	 * stages — a backend must not call it again while that frame is unsent.
	 */
	size_t (*next_tx)(uint8_t *tx, size_t cap);

	/**
	 * Deliver one completed transaction's raw RX bytes (@p len = the SPIS
	 * transfer length). ISR-SAFE: the core only filters NOP/garbage and copies
	 * the frame into its dispatch queue; the radio-core work runs later on the
	 * core's own thread.
	 */
	void (*deliver_rx)(const uint8_t *rx, size_t len);
};

/**
 * A SPIS transport strategy. Exactly one backend translation unit is linked
 * into the coprocessor image (chosen in CMakeLists.txt from Kconfig), so its
 * coproc_spis_backend() is the one the core resolves at bring-up.
 */
struct coproc_spis_backend {
	/** Human-readable name, surfaced in the bring-up log. */
	const char *name;

	/**
	 * Bring up the SPIS hardware and begin servicing master transactions,
	 * using @p core to exchange frame bytes. Returns 0 or a negative errno.
	 */
	int (*start)(const struct coproc_spis_core *core);

	/**
	 * Optional. The core calls this after it queues an outbound frame, so an
	 * always-armed backend can wake its tx-staging path to swap the armed
	 * buffer promptly. A backend that re-reads the queue every loop (the
	 * blocking Zephyr backend) leaves this NULL.
	 */
	void (*tx_notify)(void);
};

/**
 * Resolve the transport backend linked into this image. Implemented by exactly
 * one backend TU.
 */
const struct coproc_spis_backend *coproc_spis_backend(void);

#endif /* REMAPPR_COPROC_SPI_HOST_BACKEND_H_ */
