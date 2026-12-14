/*
 * Radio coprocessor SPI-host transport backend — portable Zephyr SPIS (default).
 *
 * Selected when REMAPPR_COPROC_SPIS_ALWAYS_ARMED=n. Drives the SPI peripheral
 * with Zephyr's generic `spi_transceive` in SPI_OP_MODE_SLAVE: one blocking
 * transceive per master transaction, NOP-padded, no length pre-exchange (the
 * §16 bring-up transport contract). Because it uses only the portable Zephyr
 * SPI-slave API, this backend runs on ANY coprocessor MCU that has a SPI-slave
 * driver — it is the portability path (see spi_host_backend.h).
 *
 * Re-arm discipline: the SPIS is deaf between a completed transceive and the
 * next arm. The arm loop therefore does the bare minimum — stage tx, transceive,
 * hand the raw RX bytes to the core — and the core defers all radio-core work to
 * its own dispatch thread, keeping this loop's re-arm gap in the microseconds. A
 * residual one-transceive-per-transaction gap remains under rapid-read stress;
 * the nrfx always-armed backend closes it on nRF at a possible power cost.
 *
 * The arm thread sits BELOW the radio link thread (COOP 4): raising it above the
 * radio to tighten SPIS re-arm was tried on HW and did not reduce dropped
 * SEND_CTRL fragments while it did perturb the radio, so the radio keeps
 * priority. The deaf window is narrowed instead by the core deferring frame
 * dispatch off this thread.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "spi_host_backend.h"

#include <remappr/spi_link.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/spi.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_coproc_spis_zephyr, CONFIG_REMAPPR_COPROC_LOG_LEVEL);

#define SPIS_NODE DT_NODELABEL(coproc_spis)

static const struct device *const spis = DEVICE_DT_GET(SPIS_NODE);

static const struct spi_config spis_cfg = {
	.frequency = 0, /* ignored for a peripheral — the master drives the clock */
	.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_SLAVE,
};

static const struct coproc_spis_core *g_core;

/* Arm thread: keep the SPIS armed as tightly as possible. Everything here is
 * bounded and non-blocking apart from the transceive itself, so the deaf window
 * between transactions stays in the microseconds. The core's next_tx/deliver_rx
 * do only queue + decode + copy; all radio-core work runs on the core's thread. */
static void spis_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	uint8_t rx_buf[REMAPPR_SPI_LINK_FRAME_MAX];
	uint8_t tx_buf[REMAPPR_SPI_LINK_FRAME_MAX];

	while (true) {
		/* Stage the next outbound frame (or NOP) + manage DATA_READY. */
		(void)g_core->next_tx(tx_buf, sizeof(tx_buf));

		const struct spi_buf tx = {.buf = tx_buf, .len = sizeof(tx_buf)};
		const struct spi_buf rx = {.buf = rx_buf, .len = sizeof(rx_buf)};
		const struct spi_buf_set tx_set = {.buffers = &tx, .count = 1};
		const struct spi_buf_set rx_set = {.buffers = &rx, .count = 1};

		/* Blocks until the main MCU clocks a transaction. */
		int ret = spi_transceive(spis, &spis_cfg, &tx_set, &rx_set);

		if (ret < 0) {
			LOG_WRN("SPIS transceive failed (%d)", ret);
			continue;
		}

		/* Hand the raw bytes off and re-arm immediately. */
		g_core->deliver_rx(rx_buf, sizeof(rx_buf));
	}
}

K_THREAD_STACK_DEFINE(spis_stack, CONFIG_REMAPPR_COPROC_SPIS_ARM_STACK_SIZE);
static struct k_thread spis_thread;

static int zephyr_start(const struct coproc_spis_core *core)
{
	if (!device_is_ready(spis)) {
		LOG_ERR("SPIS device not ready");
		return -ENODEV;
	}
	g_core = core;

	k_thread_create(&spis_thread, spis_stack,
			K_THREAD_STACK_SIZEOF(spis_stack), spis_thread_fn,
			NULL, NULL, NULL, K_PRIO_COOP(5), 0, K_NO_WAIT);
	k_thread_name_set(&spis_thread, "coproc_spis");
	return 0;
}

static const struct coproc_spis_backend zephyr_backend = {
	.name = "zephyr-blocking",
	.start = zephyr_start,
	.tx_notify = NULL, /* the arm loop re-reads the outbound queue every iteration */
};

const struct coproc_spis_backend *coproc_spis_backend(void)
{
	return &zephyr_backend;
}
