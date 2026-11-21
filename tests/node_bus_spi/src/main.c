/*
 * node_bus SPI transport (device model §8.3, D4 part 3), node as the SPI
 * controller. The test plays the target half: an emulator on the emulated SPI
 * bus that takes the node's 64-byte transfers and answers with its own, plus
 * the attention line on gpio-emul.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT remappr_test_spi_peer

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>
#include <string.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>

#define XFER 64U
#define ATT_PIN 5

static const struct device *const gpio = DEVICE_DT_GET(DT_NODELABEL(gpio0));

/* ---- the emulated target half ---------------------------------------------- */

static uint8_t got[2048];  /* stream bytes the node sent */
static size_t got_len;
static uint8_t queue[512]; /* stream bytes the target still has to send */
static size_t q_len, q_off;
static uint32_t transfers;
static bool bad_size;

static int peer_io(const struct emul *target, const struct spi_config *cfg,
		   const struct spi_buf_set *tx, const struct spi_buf_set *rx)
{
	ARG_UNUSED(target);
	ARG_UNUSED(cfg);

	if (tx == NULL || rx == NULL || tx->buffers[0].len != XFER ||
	    rx->buffers[0].len != XFER) {
		bad_size = true;
		return -EINVAL;
	}
	const uint8_t *in = tx->buffers[0].buf;
	uint8_t *out = rx->buffers[0].buf;
	uint8_t n = MIN(in[0], (uint8_t)(XFER - 1U));
	uint8_t m = (uint8_t)MIN(q_len - q_off, XFER - 1U);

	transfers++;
	if (got_len + n <= sizeof(got)) {
		memcpy(&got[got_len], &in[1], n);
		got_len += n;
	}
	memset(out, 0, XFER);
	out[0] = m;
	memcpy(&out[1], &queue[q_off], m);
	q_off += m;
	if (q_off >= q_len) {
		(void)gpio_emul_input_set(gpio, ATT_PIN, 0); /* nothing more to send */
	}
	return 0;
}

static const struct spi_emul_api peer_api = {.io = peer_io};

static int peer_init(const struct emul *target, const struct device *parent)
{
	ARG_UNUSED(target);
	ARG_UNUSED(parent);
	return 0;
}

DEVICE_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL, 99, NULL);
EMUL_DT_INST_DEFINE(0, peer_init, NULL, NULL, &peer_api, NULL);

/* Queue stream bytes for the node and raise attention. */
__maybe_unused static void peer_send(const uint8_t *bytes, size_t len)
{
	zassert_true(q_len + len <= sizeof(queue), "peer queue full");
	memcpy(&queue[q_len], bytes, len);
	q_len += len;
	(void)gpio_emul_input_set(gpio, ATT_PIN, 1);
}

/* Whether the node sent a CONTROL frame of @p type since the last check. */
__maybe_unused static bool got_control(uint8_t type)
{
	size_t start = 0;
	bool found = false;

	for (size_t i = 0; i < got_len; i++) {
		if (got[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start) {
			uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
			struct remappr_ctrl_header h;
			const uint8_t *pl;

			if (remappr_ctrl_deframe(&got[start], i - start, scratch,
						 sizeof(scratch), &h, &pl) == REMAPPR_NP_OK &&
			    h.type == type) {
				found = true;
			}
		}
		start = i + 1;
	}
	got_len = 0;
	return found;
}

__maybe_unused static size_t hello_frame(uint16_t src, uint8_t *frame, size_t cap)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.port_count = 1,
		.max_baud = 1000000,
		.uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, 0xEF},
	};
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_hello_encode(&hello, pl, sizeof(pl));

	zassert_true(n > 0, "hello encode failed (%d)", n);
	struct remappr_ctrl_header h = {
		.len = (uint16_t)n,
		.type = REMAPPR_PKT_HELLO,
		.src = src,
		.dst = REMAPPR_CTRL_BROADCAST,
		.hop_limit = 8,
	};
	int f = remappr_ctrl_frame(&h, pl, frame, cap);

	zassert_true(f > 0, "hello frame failed (%d)", f);
	return (size_t)f;
}

static void *spi_setup(void)
{
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_equal(remappr_node_bus_port_count(), 1, "expected 1 port");
	return NULL;
}

#if DT_ENUM_HAS_VALUE(DT_NODELABEL(nb_spi0), spi_role, controller)

ZTEST(node_bus_spi, test_frames_cross_both_ways)
{
	/* Boot: the coordinator probes its member — the HELLO goes out over SPI. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS + 150));
	zassert_true(transfers > 0, "no SPI transfer");
	zassert_true(got_control(REMAPPR_PKT_HELLO), "no HELLO over SPI");

	/* The member answers. Idle delimiters ahead of it make the stream longer
	 * than one transfer, so it arrives in pieces and is put back together. */
	uint8_t stream[XFER + REMAPPR_CTRL_FRAME_MAX];
	size_t pad = XFER;

	memset(stream, REMAPPR_FRAME_DELIMITER, pad);
	size_t n = pad + hello_frame(7, &stream[pad], sizeof(stream) - pad);
	uint32_t before = transfers;

	peer_send(stream, n);
	k_sleep(K_MSEC(60));
	zassert_true(transfers - before >= 2, "a long stream takes several transfers");
	zassert_equal(q_off, q_len, "the node clocked out everything the member had");
	zassert_true(got_control(REMAPPR_PKT_NODE_INFO),
		     "the member's HELLO must reach the join: no NODE_INFO back");
	zassert_false(bad_size, "every transfer is %u bytes", XFER);

	/* Idle: attention low and nothing queued — no transfers. */
	k_sleep(K_MSEC(20));
	before = transfers;
	k_sleep(K_MSEC(40));
	zassert_true(transfers - before <= 2, "an idle link must not keep clocking");
}

#else /* spi-role by-side, no side known */

ZTEST(node_bus_spi, test_link_waits_for_a_side)
{
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS + 300));
	zassert_equal(transfers, 0, "no side, no SPI role: the link must stay down");
}

#endif

ZTEST_SUITE(node_bus_spi, NULL, spi_setup, NULL, NULL, NULL);
