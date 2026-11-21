/*
 * Remappr node-bus — the SPI cluster-link transport (device model §8.3).
 *
 * Every transfer is NB_SPI_XFER bytes both ways: a header byte (the count of
 * stream bytes that follow, 0..NB_SPI_PAYLOAD) and that many bytes of the
 * COBS-framed node-bus stream, so everything above the link is unchanged; a
 * longer frame spans several transfers.
 *
 * The left half drives the clock (or the port's spi-role says which). An STM32
 * target cannot re-arm a blocking DMA transfer early, so it runs its own thread
 * that arms one transfer at a time, and the attention line is a level:
 *
 *   high = the target is armed with bytes to send, or has a new frame and
 *          needs one exchange to re-arm with it (its armed buffer predates it).
 *
 * The controller clocks while the line is high or it has bytes of its own,
 * leaving CONFIG_REMAPPR_NODE_BUS_SPI_GAP_US after each transfer so the target
 * is armed again before the next one. A side that is not known yet keeps the
 * port down (no transfers) until a strap or the app sets it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#endif

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#define NB_SPI_PAYLOAD  (NB_SPI_XFER - 1U)
#define NB_SPI_BURST    16 /* transfers per service pass before yielding */

#define NB_SPI_OP (SPI_WORD_SET(8) | SPI_TRANSFER_MSB) /* mode 0 */

/* ---- framing (both roles) -------------------------------------------------- */

/* Fill the outgoing transfer from the frame in flight; returns the bytes it
 * carries. */
static uint8_t nb_spi_pack(struct nb_port *p)
{
	uint8_t n = 0;

	K_SPINLOCK(&p->tx_lock) {
		uint16_t left = p->spi.tx_len - p->spi.tx_off;

		n = (uint8_t)MIN(left, NB_SPI_PAYLOAD);
		memcpy(&p->spi.xtx[1], &p->tx_active[p->spi.tx_off], n);
	}
	p->spi.xtx[0] = n;
	memset(&p->spi.xtx[1 + n], 0, NB_SPI_PAYLOAD - n);
	return n;
}

/* Take a finished transfer: the peer's bytes go to the ring, and the @p sent
 * bytes of ours are done; the frame in flight completes with its last one. */
static void nb_spi_unpack(struct nb_port *p, uint8_t sent)
{
	uint8_t n = MIN(p->spi.xrx[0], (uint8_t)NB_SPI_PAYLOAD);

	if (n != 0U) {
		uint32_t put = ring_buf_put(&p->rx_rb, &p->spi.xrx[1], n);

		p->rx_drops += (uint32_t)n - put;
	}
	K_SPINLOCK(&p->tx_lock) {
		p->spi.tx_off += sent;
		if (p->spi.tx_len != 0U && p->spi.tx_off >= p->spi.tx_len) {
			p->spi.tx_len = 0U;
			p->spi.tx_off = 0U;
			p->tx_busy = false;
		}
	}
	if (n != 0U || sent != 0U) {
		k_sem_give(&nb_wake);
	}
}

static bool nb_spi_tx_pending(struct nb_port *p)
{
	bool pending;

	K_SPINLOCK(&p->tx_lock) {
		pending = p->spi.tx_off < p->spi.tx_len;
	}
	return pending;
}

static int nb_spi_transfer(struct nb_port *p, const struct spi_config *cfg)
{
	const struct spi_buf tb = {.buf = p->spi.xtx, .len = NB_SPI_XFER};
	const struct spi_buf rb = {.buf = p->spi.xrx, .len = NB_SPI_XFER};
	const struct spi_buf_set txs = {.buffers = &tb, .count = 1};
	const struct spi_buf_set rxs = {.buffers = &rb, .count = 1};

	return spi_transceive(p->bus, cfg, &txs, &rxs);
}

/* ---- role ------------------------------------------------------------------ */

/* The devicetree role, or the side's: left drives the clock (ruling 3). */
static uint8_t nb_spi_role_now(const struct nb_port *p)
{
	if (p->spi.cfg->role != NB_SPI_BY_SIDE) {
		return p->spi.cfg->role;
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	if (me.side == REMAPPR_SIDE_LEFT) {
		return NB_SPI_CONTROLLER;
	}
	if (me.side == REMAPPR_SIDE_RIGHT) {
		return NB_SPI_TARGET;
	}
#endif
	return NB_SPI_BY_SIDE;
}

/* ---- target ---------------------------------------------------------------- */

static K_THREAD_STACK_DEFINE(nb_spi_stack, CONFIG_REMAPPR_NODE_BUS_SPI_TARGET_STACK_SIZE);
static struct k_thread nb_spi_thread;

static void nb_spi_target_fn(void *a, void *b, void *c)
{
	struct nb_port *p = a;
	const struct spi_config cfg = {
		.frequency = p->spi.cfg->frequency,
		.operation = NB_SPI_OP | SPI_OP_MODE_SLAVE,
	};

	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (!p->rx_stop) {
		uint8_t sent = nb_spi_pack(p);

		(void)gpio_pin_set_dt(&p->spi.cfg->attention, sent != 0U);
		int rc = nb_spi_transfer(p, &cfg); /* blocks until the controller clocks */

		(void)gpio_pin_set_dt(&p->spi.cfg->attention, 0);
		if (rc < 0) {
			LOG_WRN("%s: SPI target transfer failed (%d)", p->name, rc);
			k_sleep(K_MSEC(1));
			continue;
		}
		nb_spi_unpack(p, sent);
	}
}

/* ---- controller ------------------------------------------------------------ */

static void nb_spi_attention_isr(const struct device *dev, struct gpio_callback *cb,
				 uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	k_sem_give(&nb_wake);
}

/* Clock transfers while the target asks (attention high) or we have bytes. */
static void nb_spi_controller_run(struct nb_port *p)
{
	const struct spi_config cfg = {
		.frequency = p->spi.cfg->frequency,
		.operation = NB_SPI_OP | SPI_OP_MODE_MASTER,
		.cs = {.gpio = p->spi.cfg->cs, .delay = 0},
	};

	for (int i = 0; i < NB_SPI_BURST; i++) {
		if (gpio_pin_get_dt(&p->spi.cfg->attention) <= 0 && !nb_spi_tx_pending(p)) {
			return;
		}
		/* the target re-arms after each transfer before it can take the next */
		uint32_t since = k_cyc_to_us_floor32(k_cycle_get_32() - p->spi.last_cyc);

		if (since < CONFIG_REMAPPR_NODE_BUS_SPI_GAP_US) {
			k_busy_wait(CONFIG_REMAPPR_NODE_BUS_SPI_GAP_US - since);
		}
		uint8_t sent = nb_spi_pack(p);
		int rc = nb_spi_transfer(p, &cfg);

		p->spi.last_cyc = k_cycle_get_32();
		if (rc < 0) {
			LOG_WRN("%s: SPI transfer failed (%d)", p->name, rc);
			return;
		}
		nb_spi_unpack(p, sent);
	}
}

/* ---- ops ------------------------------------------------------------------- */

/* Resolve the role once the side is known, and bring the line up for it. */
static bool nb_spi_up(struct nb_port *p)
{
	if (p->spi.role != NB_SPI_BY_SIDE) {
		return true;
	}
	uint8_t role = nb_spi_role_now(p);

	if (role == NB_SPI_BY_SIDE) {
		if (!p->spi.waiting_logged) {
			LOG_WRN("%s: SPI link waits for this node's side", p->name);
			p->spi.waiting_logged = true;
		}
		return false;
	}
	const struct gpio_dt_spec *att = &p->spi.cfg->attention;

	p->spi.role = role;
	if (role == NB_SPI_TARGET) {
		(void)gpio_pin_configure_dt(att, GPIO_OUTPUT_INACTIVE);
		k_thread_create(&nb_spi_thread, nb_spi_stack,
				K_THREAD_STACK_SIZEOF(nb_spi_stack), nb_spi_target_fn, p,
				NULL, NULL, CONFIG_REMAPPR_NODE_BUS_SPI_TARGET_PRIO, 0,
				K_NO_WAIT);
		k_thread_name_set(&nb_spi_thread, "nb_spi");
	} else {
		(void)gpio_pin_configure_dt(att, GPIO_INPUT);
		gpio_init_callback(&p->spi.att_cb, nb_spi_attention_isr, BIT(att->pin));
		(void)gpio_add_callback_dt(att, &p->spi.att_cb);
		(void)gpio_pin_interrupt_configure_dt(att, GPIO_INT_EDGE_TO_ACTIVE);
	}
	LOG_INF("%s: SPI %s at %u Hz", p->name,
		(role == NB_SPI_TARGET) ? "target" : "controller", p->spi.cfg->frequency);
	return true;
}

static int nb_spi_tx_start(struct nb_port *p, size_t len)
{
	K_SPINLOCK(&p->tx_lock) {
		p->spi.tx_len = (uint16_t)len;
		p->spi.tx_off = 0U;
	}
	if (!nb_spi_up(p)) {
		/* no link yet: the frame goes nowhere, as on an unplugged UART */
		K_SPINLOCK(&p->tx_lock) {
			p->spi.tx_len = 0U;
			p->spi.tx_off = 0U;
			p->tx_busy = false;
		}
		return 0;
	}
	if (p->spi.role == NB_SPI_TARGET) {
		(void)gpio_pin_set_dt(&p->spi.cfg->attention, 1); /* clock me */
	} else {
		nb_spi_controller_run(p); /* node_bus thread: send it now */
	}
	return 0;
}

static void nb_spi_service(struct nb_port *p)
{
	if (nb_spi_up(p) && p->spi.role == NB_SPI_CONTROLLER) {
		nb_spi_controller_run(p);
	}
}

static int nb_spi_rx_start(struct nb_port *p)
{
	p->spi.cfg = p->link_cfg;
	if (!gpio_is_ready_dt(&p->spi.cfg->attention)) {
		LOG_ERR("%s: attention GPIO not ready", p->name);
		return -ENODEV;
	}
	p->spi.role = NB_SPI_BY_SIDE;
	p->spi.last_cyc = k_cycle_get_32();
	(void)nb_spi_up(p);
	return 0;
}

static void nb_spi_rx_stop(struct nb_port *p)
{
	p->rx_stop = true; /* a target thread ends after its transfer in flight */
}

const struct remappr_clink_ops nb_spi_ops = {
	.tx_start = nb_spi_tx_start,
	.rx_start = nb_spi_rx_start,
	.rx_stop = nb_spi_rx_stop,
	.service = nb_spi_service,
};
