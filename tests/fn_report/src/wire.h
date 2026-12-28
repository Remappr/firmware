/*
 * The wires of the function report tests: every port sends over a modelled line
 * that takes its time per byte, and every frame is kept with the time its first
 * byte left. The test plays the peers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef TEST_WIRE_H_
#define TEST_WIRE_H_

#include <zephyr/kernel.h>
#include <remappr/node_proto.h>

#define UP 0 /* port 0: the parent, or a coordinator's first child */
#define DN 1 /* port 1: the child */
#define DN2 2 /* port 2: another child */
#define PORTS 3

struct sent {
	uint8_t  port;
	bool     input;   /* an INPUT_EVENT, in ev; else a CONTROL frame, in h + pl */
	uint32_t at_us;
	struct remappr_input_event ev;
	struct remappr_ctrl_header h;
	uint8_t  pl[REMAPPR_CTRL_MAX_PAYLOAD];
};

/* What the node sent since wire_clear(), oldest first. */
extern struct sent wire_log[1024];
extern volatile size_t wire_count;
extern uint32_t wire_us_per_byte; /* 10 = 1 Mbaud */

void *wire_setup(void); /* node_bus up, both ports on the modelled wire */
void wire_clear(void);

/* The n-th (from 0) CONTROL frame of @p type sent on @p port, or NULL. */
const struct sent *wire_nth(int port, uint8_t type, size_t n);
size_t wire_times(int port, uint8_t type); /* how many of them */

/* Peer frames. Several calls without a sleep arrive together. */
void rx_control(int port, uint8_t type, uint16_t src, const void *pl, uint16_t len);
void rx_header(int port, const struct remappr_ctrl_header *h, const void *pl);
void rx_key(int port, uint8_t src, uint16_t usage, bool pressed);
void rx_hello(int port, uint32_t caps, uint32_t functions);

/* Join: the child on @p port (its short-id is returned; on a relay the parent
 * grants @p grant), and us to our parent as @p id. */
uint16_t join_child(int port, uint32_t caps, uint16_t grant);
void join_parent(uint32_t caps, uint32_t functions, uint16_t id);
void leave(int port);

/* A gamepad report: buttons, and X. */
struct pad {
	uint8_t b[REMAPPR_FN_REPORT_GAMEPAD_LEN];
};
struct pad pad(uint32_t buttons, int16_t x);
void rx_pad(int port, uint16_t src, const struct pad *p);
/* The caps a HELLO sent on @p port last carried, and its function bits. */
uint32_t hello_caps(int port, uint32_t *functions);

/* A child's heartbeat says which answer of ours it knows. It learns it from our
 * HELLO, unless it is deaf: then every HELLO to it is lost. */
extern bool peer_deaf[PORTS];
extern uint8_t peer_knows[PORTS]; /* the flags in its heartbeat */
/* A heartbeat of the peer on @p port, with a config identity unless both are 0. */
void rx_heartbeat(int port, uint32_t version, uint32_t crc);

/* Sleep @p ms while the joined peers stay alive. */
void run_ms(uint32_t ms);

/* The power clock: long untouched (true), or just used. */
bool gone_idle(void);

#endif /* TEST_WIRE_H_ */
