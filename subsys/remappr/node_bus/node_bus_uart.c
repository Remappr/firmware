/*
 * Remappr node-bus — the UART cluster-link transport (device model §8.1).
 *
 * Two backends, picked at build time: async (DMA) and interrupt-driven. Both
 * feed rx_rb and clear tx_busy once the frame in flight has left, and the core
 * reaches them only through nb_uart_ops.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_UART_ASYNC)

static void nb_uart_cb(const struct device *dev, struct uart_event *evt,
		       void *user_data)
{
	struct nb_port *p = user_data;

	ARG_UNUSED(dev);

	switch (evt->type) {
	case UART_RX_RDY: {
		uint32_t put = ring_buf_put(&p->rx_rb,
					    evt->data.rx.buf + evt->data.rx.offset,
					    evt->data.rx.len);

		/* The ring is ~2.5 ms of line time at 1 Mbaud: a starved node_bus
		 * thread loses bytes here (the CRC then drops the frame) — count them
		 * so the loss is visible in the peer status. */
		p->rx_drops += (uint32_t)evt->data.rx.len - put;
		k_sem_give(&nb_wake);
		break;
	}
	case UART_RX_BUF_REQUEST:
		uart_rx_buf_rsp(p->bus, p->rx_buf[p->rx_next], NB_RX_CHUNK);
		p->rx_next ^= 1U;
		break;
	case UART_RX_DISABLED:
		/* Re-arm continuous reception — unless init gave this port up. */
		if (p->rx_stop) {
			break;
		}
		p->rx_next = 1U;
		uart_rx_enable(p->bus, p->rx_buf[0], NB_RX_CHUNK,
			       CONFIG_REMAPPR_NODE_BUS_RX_IDLE_US);
		break;
	case UART_TX_DONE:
	case UART_TX_ABORTED:
		K_SPINLOCK(&p->tx_lock) {
			p->tx_busy = false;
		}
		k_sem_give(&nb_wake);
		break;
	default:
		break;
	}
}

static int nb_uart_tx_start(struct nb_port *p, size_t len)
{
	return uart_tx(p->bus, p->tx_active, len, SYS_FOREVER_US);
}

static int nb_uart_rx_start(struct nb_port *p)
{
	int rc = uart_callback_set(p->bus, nb_uart_cb, p);

	if (rc != 0) {
		LOG_ERR("%s: UART has no async API (%d) — wire DMA to it or build "
			"with REMAPPR_NODE_BUS_UART_IRQ", p->name, rc);
		return rc;
	}
	p->rx_next = 1U;
	rc = uart_rx_enable(p->bus, p->rx_buf[0], NB_RX_CHUNK, CONFIG_REMAPPR_NODE_BUS_RX_IDLE_US);

	/* -EBUSY: still receiving from an init that failed on a later port (its
	 * disable may not have completed) — the callback re-arms, rx_stop is clear. */
	return (rc == -EBUSY) ? 0 : rc;
}

static void nb_uart_rx_stop(struct nb_port *p)
{
	(void)uart_rx_disable(p->bus);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
static int nb_uart_apply(struct nb_port *p, const struct uart_config *cfg)
{
	(void)uart_rx_disable(p->bus); /* async: the driver re-arms via the cb */
	int rc = uart_configure(p->bus, cfg);

	p->rx_next = 1U;
	(void)uart_rx_enable(p->bus, p->rx_buf[0], NB_RX_CHUNK,
			     CONFIG_REMAPPR_NODE_BUS_RX_IDLE_US);
	return rc;
}
#endif

#else /* CONFIG_REMAPPR_NODE_BUS_UART_IRQ */

/* Hand the rest of tx_active to the TX FIFO; once all of it is in, stop the TX
 * interrupt and free the slot for nb_kick_tx. */
static void nb_uart_irq_tx(struct nb_port *p)
{
	if (p->tx_off < p->tx_len) {
		int n = uart_fifo_fill(p->bus, &p->tx_active[p->tx_off],
				       p->tx_len - p->tx_off);

		if (n > 0) {
			p->tx_off += (uint16_t)n;
		}
		if (p->tx_off < p->tx_len) {
			return; /* the rest goes when the FIFO has room again */
		}
	}
	uart_irq_tx_disable(p->bus);
	K_SPINLOCK(&p->tx_lock) {
		p->tx_busy = false;
	}
	k_sem_give(&nb_wake);
}

static void nb_uart_isr(const struct device *dev, void *user_data)
{
	struct nb_port *p = user_data;
	uint8_t buf[16];

	(void)uart_irq_update(dev);
	while (uart_irq_rx_ready(dev) > 0) {
		int n = uart_fifo_read(dev, buf, sizeof(buf));

		if (n <= 0) {
			break;
		}
		/* Same ring and drop accounting as the async RX_RDY path. */
		uint32_t put = ring_buf_put(&p->rx_rb, buf, (uint32_t)n);

		p->rx_drops += (uint32_t)n - put;
		k_sem_give(&nb_wake);
	}
	if (uart_irq_tx_ready(dev) > 0) {
		nb_uart_irq_tx(p);
	}
}

static int nb_uart_tx_start(struct nb_port *p, size_t len)
{
	p->tx_len = (uint16_t)len;
	p->tx_off = 0U;
	uart_irq_tx_enable(p->bus); /* the ISR fills the FIFO */
	return 0;
}

static int nb_uart_rx_start(struct nb_port *p)
{
	int rc = uart_irq_callback_user_data_set(p->bus, nb_uart_isr, p);

	if (rc != 0) {
		LOG_ERR("%s: UART has no interrupt-driven API (%d)", p->name, rc);
		return rc;
	}
	uart_irq_rx_enable(p->bus);
	return 0;
}

static void nb_uart_rx_stop(struct nb_port *p)
{
	uart_irq_rx_disable(p->bus);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
static int nb_uart_apply(struct nb_port *p, const struct uart_config *cfg)
{
	uart_irq_rx_disable(p->bus);
	int rc = uart_configure(p->bus, cfg);

	uart_irq_rx_enable(p->bus);
	return rc;
}
#endif

#endif /* CONFIG_REMAPPR_NODE_BUS_UART_ASYNC */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
static int nb_uart_rate_get(struct nb_port *p, uint32_t *rate)
{
	struct uart_config cfg;
	int rc = uart_config_get(p->bus, &cfg);

	if (rc == 0) {
		*rate = cfg.baudrate;
	}
	return rc;
}

static int nb_uart_reconfigure(struct nb_port *p, uint32_t rate)
{
	struct uart_config cfg;
	int rc = uart_config_get(p->bus, &cfg);

	if (rc != 0) {
		return rc;
	}
	cfg.baudrate = rate;
	return nb_uart_apply(p, &cfg);
}
#endif

const struct remappr_clink_ops nb_uart_ops = {
	.tx_start = nb_uart_tx_start,
	.rx_start = nb_uart_rx_start,
	.rx_stop = nb_uart_rx_stop,
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
	.rate_get = nb_uart_rate_get,
	.reconfigure = nb_uart_reconfigure,
#endif
};
