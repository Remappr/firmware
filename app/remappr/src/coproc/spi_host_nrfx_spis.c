/*
 * Radio coprocessor SPI-host transport backend — nRF always-armed nrfx_spis.
 *
 * Selected when REMAPPR_COPROC_SPIS_ALWAYS_ARMED=y (nRF only). Drives the SPIS
 * peripheral with the raw nrfx driver instead of Zephyr's blocking spi_transceive
 * so the peripheral can be kept ALWAYS ARMED: the completion ISR re-arms the next
 * transfer before it processes the received one, using a ping-pong pair of RX
 * buffers. That collapses the deaf window between transactions from a thread
 * scheduling delay (the blocking backend) down to ISR latency, closing the last
 * rapid-identical-read relayed-read frag-drop (see spi_host_backend.h).
 *
 * Trade-off (why this is opt-in): keeping the SPIS armed keeps the peripheral
 * clocked, which may raise average current on a duty-cycled battery node.
 * MEASURE the coprocessor current delta vs the default backend before shipping
 * this on battery hardware.
 *
 * Peripheral ownership: the DT node `coproc_spis` stays enabled (this backend
 * needs its pinctrl, IRQ line and register address via DT), but Kconfig forces
 * Zephyr's own nrfx_spis driver off that instance (SPI_NRFX_SPIS=n when
 * ALWAYS_ARMED=y) so the two do not both IRQ_CONNECT / initialise it. The setup
 * below mirrors Zephyr's spi_nrfx_spis.c (pinctrl owns the pads; skip_gpio_cfg /
 * skip_psel_cfg; no nRF52 anomaly-109 GPIOTE hook — Zephyr's driver runs without
 * it on this instance too), the only difference being the ISR re-arm.
 *
 * BENCH BRING-UP (HW-gated — this file is compile-verified only): confirm on the
 * coprocessor DK that (a) transactions raise XFER_DONE and the ISR re-arms
 * (rapid single-shot get-layout retries=0 -> 0 truncations, vs ~3% on the
 * blocking backend), and (b) the SEMSTAT/ACQUIRE window (a master transaction
 * landing between buffers_set calls) stays negligible — it is self-healing (an
 * unarmed transaction clocks the over-read char and still raises XFER_DONE) but
 * measure it. Also measure the current delta for the Kconfig power note.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "spi_host_backend.h"

#include <remappr/spi_link.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/irq.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_coproc_spis_nrfx, CONFIG_REMAPPR_COPROC_LOG_LEVEL);

#include <nrfx_spis.h>

#define SPIS_NODE DT_NODELABEL(coproc_spis)

BUILD_ASSERT(DT_NODE_HAS_STATUS(SPIS_NODE, okay),
	     "coproc_spis must stay enabled for the nrfx always-armed backend");

PINCTRL_DT_DEFINE(SPIS_NODE);
static const struct pinctrl_dev_config *spis_pcfg =
	PINCTRL_DT_DEV_CONFIG_GET(SPIS_NODE);

/* Instance is resolved from the DT register address, so this file is board
 * agnostic across nRF SoCs (nRF52840 spi2, nRF54L15 spi21, ...). */
static nrfx_spis_t spis = NRFX_SPIS_INSTANCE(DT_REG_ADDR(SPIS_NODE));

#define FRAME_MAX REMAPPR_SPI_LINK_FRAME_MAX

/* Ping-pong RX buffers: one is armed for the next transaction while the other
 * (just filled) is copied out by the core. TX is a single buffer — safe to
 * re-stage in the XFER_DONE handler because the completed transaction's EasyDMA
 * has already finished reading it. */
static uint8_t rx_bufs[2][FRAME_MAX];
static uint8_t tx_buf[FRAME_MAX];
static volatile uint8_t rx_idx;
/* tx_buf holds a frame next_tx() already dequeued from the outbound queue but
 * no transaction has clocked yet: the arm that should have presented it failed,
 * so the next XFER_DONE was an unarmed (DEF/over-read) transfer. Re-present the
 * same frame instead of re-staging over it — which lost it for good. ISR-owned. */
static bool tx_unsent;

static const struct coproc_spis_core *g_core;

/* Re-arm the SPIS with the freshly staged tx and the given rx buffer. In the
 * XFER_DONE handler the HW semaphore is CPU-owned, so this normally acquires
 * immediately. If the master has already begun the next transaction the set is
 * deferred; that transaction clocks the over-read char and still raises
 * XFER_DONE, where we re-arm again — so the link self-heals, never wedges.
 * @return true when the buffers were accepted. */
static bool arm(uint8_t *rx)
{
	/* nrfx 4.0 drivers return an int errno; 0 == success. */
	int err = nrfx_spis_buffers_set(&spis, tx_buf, FRAME_MAX, rx, FRAME_MAX);

	if (err != 0) {
		LOG_DBG("buffers_set busy (%d) — re-arm on next XFER_DONE", err);
		return false;
	}
	return true;
}

static void spis_handler(nrfx_spis_event_t const *ev, void *ctx)
{
	ARG_UNUSED(ctx);

	if (ev->evt_type != NRFX_SPIS_XFER_DONE) {
		return; /* BUFFERS_SET_DONE — the arm we requested is now live */
	}

	/* Flip to the other RX buffer and re-arm IMMEDIATELY (before touching the
	 * received frame) so the SPIS is never deaf between transactions. */
	uint8_t *received = (uint8_t *)ev->p_rx_buf;
	size_t rx_amount = ev->rx_amount;

	rx_idx ^= 1U;
	if (!tx_unsent) {
		/* stage next tx + DATA_READY (a frame still unsent stays put) */
		(void)g_core->next_tx(tx_buf, sizeof(tx_buf));
	}
	tx_unsent = !arm(rx_bufs[rx_idx]);

	/* Hand the completed frame up (the core copies it out of `received`). */
	g_core->deliver_rx(received, rx_amount);
}

/* IRQ_CONNECT shim: the vector wants void(*)(const void *); nrfx wants the
 * instance pointer. */
static void spis_isr(const void *arg)
{
	nrfx_spis_irq_handler((nrfx_spis_t *)arg);
}

static int nrfx_start(const struct coproc_spis_core *core)
{
	g_core = core;

	int perr = pinctrl_apply_state(spis_pcfg, PINCTRL_STATE_DEFAULT);

	if (perr < 0) {
		LOG_ERR("pinctrl apply failed (%d)", perr);
		return perr;
	}

	static const nrfx_spis_config_t cfg = {
		.mode          = NRF_SPIS_MODE_0,
		.bit_order     = NRF_SPIS_BIT_ORDER_MSB_FIRST,
		.csn_pullup    = NRF_GPIO_PIN_NOPULL,
		.miso_drive    = NRF_GPIO_PIN_S0S1,
		.def           = REMAPPR_SPI_LINK_NOP,
		.orc           = REMAPPR_SPI_LINK_NOP,
		.irq_priority  = DT_IRQ(SPIS_NODE, priority),
		.skip_gpio_cfg = true, /* pinctrl owns the pads */
		.skip_psel_cfg = true, /* pinctrl owns the PSELs */
	};

	IRQ_CONNECT(DT_IRQN(SPIS_NODE), DT_IRQ(SPIS_NODE, priority), spis_isr,
		    &spis, 0);

	int err = nrfx_spis_init(&spis, &cfg, spis_handler, NULL);

	if (err != 0) {
		LOG_ERR("nrfx_spis_init failed (%d)", err);
		return -EIO;
	}

	/* Stage the first tx (NOP unless the status thread already queued a frame)
	 * and arm the first RX buffer. Every subsequent arm happens in the ISR. */
	(void)g_core->next_tx(tx_buf, sizeof(tx_buf));
	tx_unsent = !arm(rx_bufs[rx_idx]);

	LOG_INF("nrfx SPIS armed (always-armed backend)");
	return 0;
}

static const struct coproc_spis_backend nrfx_backend = {
	.name = "nrfx-always-armed",
	.start = nrfx_start,
	.tx_notify = NULL, /* a newly queued frame is picked up at the next ISR re-arm */
};

const struct coproc_spis_backend *coproc_spis_backend(void)
{
	return &nrfx_backend;
}
