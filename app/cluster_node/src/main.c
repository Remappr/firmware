/*
 * Remappr cluster_node — a minimal node_bus host for the cluster simulator
 * (architecture plan §35). Runs the node_bus subsystem over native-pty-uart
 * ports so N of these processes, wired by tools/cluster_sim, exercise the join
 * pipeline, framing and input forwarding end-to-end before hardware exists.
 *
 * Role is compile-time (CONFIG_REMAPPR_NODE_BUS_MAIN): the main consumes input
 * locally and logs every delivered event ("INPUT src=.. id=.. p=..") so the
 * harness can assert end-to-end delivery; a child periodically submits a synthetic
 * key event once any port has joined, which node_bus forwards upstream.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/node_bus.h>

LOG_MODULE_REGISTER(cluster_node, LOG_LEVEL_INF);

static void on_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);
	LOG_INF("INPUT src=%u id=0x%04x p=%d", ev->src, ev->input_id,
		ev->pressed);
}

static bool any_port_ready(void)
{
	for (uint8_t i = 0; i < remappr_node_bus_port_count(); i++) {
		if (remappr_node_bus_port_ready(i)) {
			return true;
		}
	}
	return false;
}

int main(void)
{
	int err;

	LOG_INF("cluster_node boot (role=%s)",
		IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN) ? "main" : "node");

	remappr_node_bus_set_input_sink(on_input, NULL);

	err = remappr_node_bus_init();
	if (err) {
		LOG_ERR("node_bus init failed (%d)", err);
		return err;
	}

	if (IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN)) {
		/* The main just consumes + logs forwarded input. */
		k_sleep(K_FOREVER);
		return 0;
	}

	/* Child: once joined, emit a synthetic key event stream upstream. */
	uint8_t seq = 0;

	while (true) {
		if (any_port_ready()) {
			struct remappr_input_event ev = {
				.kind = REMAPPR_INPUT_KEY,
				.pressed = true,
				.seq = seq & 0x7,
				.input_id = 0x0001,
			};

			(void)remappr_node_bus_submit_input(&ev);
			LOG_INF("submit press id=0x%04x seq=%u", ev.input_id, seq);
			k_sleep(K_MSEC(50));

			ev.pressed = false;
			(void)remappr_node_bus_submit_input(&ev);
			seq++;
		}
		k_sleep(K_MSEC(500));
	}

	return 0;
}
