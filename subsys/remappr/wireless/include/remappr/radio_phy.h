/*
 * subsys/remappr/wireless/include/remappr/radio_phy.h — Radio PHY-HAL (architecture plan §13/§15/§16).
 *
 * ONE header formalizing the two pre-existing radio seams WITHOUT changing
 * either contract:
 *   - DEVICE / PTX role == the former subsys/remappr/radio_link/backend.h
 *   - HUB    / PRX role == the former dongle src/radio.h
 * Signatures are byte-for-byte the old ones; only the names are unified and
 * grouped behind a per-role vtable so the implementation is Kconfig-selectable.
 * The only NEW data surface is a const caps descriptor each backend exports.
 *
 * A backend implements EITHER or BOTH roles (a node-only radio MAY leave the
 * hub ops NULL; the dongle-only build leaves dev ops NULL). The reference ESB
 * backend ships both roles as two separate translation units (device backend
 * in the subsys library, dongle hub in the dongle app) because that mirrors
 * the real build topology — the dongle does not link the device library.
 *
 * SEMANTIC CONTRACT a backend MUST satisfy (today baked into ESB, see
 * radio_proto.h): (1) the RX pipe number IS the device identity — it is NOT in
 * the packet, so the PHY must address by pipe and deliver RX tagged with the
 * originating pipe; (2) per-frame integrity in the PHY (ESB hardware CRC) so
 * the proto carries no software CRC; (3) base+prefix addressing with a fixed
 * pairing/beacon address on pipe 0 and per-bond addresses on pipes 1..7;
 * (4) max on-air payload >= REMAPPR_RADIO_PKT_MAX. A PHY lacking any of these
 * must emulate it internally or the proto must be extended. The conformance
 * test (tests/radio_phy) checks the observable half; REMAPPR_PHY_ASSERT_CAPS()
 * checks the static half at compile time.
 *
 * RX is asynchronous: backends deliver via the rx callback "in radio IRQ
 * context, must only queue". The native_sim mock delivers synchronously for
 * the conformance suite; a real async backend validating delivery needs a
 * host/HW shim (see docs/dev/adding-a-radio-backend.md).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#ifndef REMAPPR_RADIO_PHY_H_
#define REMAPPR_RADIO_PHY_H_

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <remappr/radio_proto.h>   /* REMAPPR_RADIO_PKT_MAX, PIPE_*, MAX_DEVICES, CHANNEL_MAX */
#include <remappr/radio_crypto.h>  /* struct remappr_pair_link */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- capability descriptor (the only added data surface) ------------------ */

/** Addressing model a PHY exposes. ESB = base[4] + per-pipe prefix. */
enum remappr_phy_addr_model {
	/* RX identity is the hardware pipe; device id is NOT in the packet. */
	REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX = 0,
	/* Future: identity carried in-band; proto must add a device-id byte.
	 * Not supported by today's radio_proto packet layout. */
	REMAPPR_PHY_ADDR_INBAND = 1,
};

/*
 * Static, const facts the pure logic ASSUMES about the PHY (today only in
 * §15 comments). A backend exports one instance per role it implements; the
 * conformance test + REMAPPR_PHY_ASSERT_CAPS() bind these to the proto. This
 * makes the implicit contract explicit with ZERO runtime path change — the ESB
 * backends simply publish what ESB already does.
 */
struct remappr_phy_caps {
	const char *name;       /* "esb", "mock", "<vendor>" (non-NULL) */
	uint16_t max_payload;   /* on-air payload cap; MUST be >= REMAPPR_RADIO_PKT_MAX */
	uint8_t  num_pipes;     /* addressable RX pipes incl. pairing pipe 0; ESB = 8 */
	uint8_t  num_channels;  /* RF channels; ESB = REMAPPR_RADIO_CHANNEL_MAX + 1 */
	uint32_t rate_bps;      /* on-air bitrate; sets the §15 tick budget. ESB = 2000000 */
	bool     hw_crc;        /* PHY appends/checks CRC in hardware (proto sends none) */
	bool     hw_ack;        /* PHY does per-frame auto-ACK on bonded pipes */
	uint8_t  addr_model;    /* enum remappr_phy_addr_model */
};

/*
 * TDMA tick derivation (§15): a 2 Mbps-class PHY runs tick_us=250, a 4 Mbps
 * one 125. radio_link.c / dongle.c take the tick from the shared
 * CONFIG_REMAPPR_RADIO_TDMA_TICK_US (default 250, so ESB timing is untouched);
 * this helper lets a FUTURE faster PHY derive its tick and lets the conformance
 * test sanity-check rate_bps. Header-inline = no new object, no runtime cost on
 * the ESB path.
 */
static inline uint32_t remappr_radio_phy_tick_us(const struct remappr_phy_caps *c)
{
	return (c->rate_bps >= 4000000U) ? 125U : 250U;
}

/*
 * Compile-time guard a backend invokes in its translation unit (which already
 * includes <zephyr/kernel.h>, hence BUILD_ASSERT). Breaks the build at the seam
 * — not on air — if a backend's caps under-serve the proto.
 *
 * Operands MUST be integer constant expressions (literals/macros), NOT reads of
 * a const-struct member: C does not treat a struct-member access as a constant
 * expression and BUILD_ASSERT (_Static_assert) would fail to compile. So a
 * backend passes its caps numbers directly, e.g.
 *   REMAPPR_PHY_ASSERT_CAPS(REMAPPR_ESB_CAPS_MAX_PAYLOAD,
 *                           REMAPPR_ESB_CAPS_NUM_PIPES,
 *                           REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX, 1);
 */
#define REMAPPR_PHY_ASSERT_CAPS(max_payload, num_pipes, addr_model, hw_crc)        \
	BUILD_ASSERT((max_payload) >= REMAPPR_RADIO_PKT_MAX,                        \
		     "PHY max_payload too small for radio_proto (need >= PKT_MAX)"); \
	BUILD_ASSERT((num_pipes) >= REMAPPR_RADIO_MAX_DEVICES + 1U,                 \
		     "PHY num_pipes too small (need pairing pipe 0 + 1..MAX_DEVICES)"); \
	BUILD_ASSERT((addr_model) == REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX,            \
		     "radio_proto assumes pipe/base/prefix addressing");           \
	BUILD_ASSERT((hw_crc),                                                     \
		     "radio_proto carries no software CRC; PHY must provide hw_crc")

/* ---- DEVICE / PTX role (== old backend.h, renamed + grouped) -------------- */

/** RX delivery — runs in radio IRQ context, must only queue. (== old contract) */
typedef void (*remappr_phy_rx_cb)(const uint8_t *data, uint8_t len);

/**
 * tx() success sentinel for a HW-ACKed bonded-pipe uplink: a POSITIVE return
 * (not 0) so the glue can use the ACK as a liveness proof (the dongle's PRX
 * heard us this instant). Callers MUST treat any value >= 0 as success and must
 * NOT use the `if (tx(...)) goto err;` idiom. See the tx() contract below.
 */
#define REMAPPR_PHY_TX_ACKED 1

/**
 * Device-role PHY ops. Identical contract to the former backend.h four-fn seam.
 *   init()     — bring up reception on the well-known pairing/beacon address.
 *   listen()   — retune reception to @channel (hop follow / scan).
 *   tx()       — send ONE uplink frame NOW on @channel: pipe 0 -> pairing/beacon
 *                address (no-ACK), any bonded pipe -> the set_bond() address
 *                (HW-ACK if caps->hw_ack). Blocks until air done, then resumes
 *                reception. Return contract:
 *                  - bonded pipe, HW-ACKed   -> REMAPPR_PHY_TX_ACKED (> 0)
 *                  - bonded pipe, no ACK after retransmits -> -EIO
 *                  - pairing/no-ACK pipe, sent -> 0
 *                  - -ENOTCONN if a bonded pipe is used before set_bond()
 *                  - -EINVAL on bad length; other negative errno on driver error
 *                The positive ACK return lets the link core refresh beacon
 *                supervision off proven reachability (a dead peer never ACKs).
 *   set_bond() — program the bonded-pipe address assigned at pairing (§17).
 */
struct remappr_phy_dev_api {
	const struct remappr_phy_caps *caps;
	int (*init)(remappr_phy_rx_cb rx_cb);
	int (*listen)(uint8_t channel);
	int (*tx)(uint8_t pipe, uint8_t channel, const uint8_t *buf, size_t len);
	int (*set_bond)(const struct remappr_pair_link *link);
	/** Power SLEEP: radio fully off (NULL = the backend cannot). The next
	 *  listen() or tx() brings it back. */
	int (*sleep)(void);
	/** Whether the next bonded-pipe tx() leaves the radio transmitting instead
	 *  of going back to receive (NULL = the backend always goes back). While
	 *  held, tx() skips the receive/transmit switch, an ACK payload still
	 *  reaches rx_cb, and no beacon is heard; listen() ends the hold. The link
	 *  core holds while a poll window is open (link speed plan S2). */
	int (*tx_hold)(bool hold);
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	/**
	 * Transmit-only mode (ESB peer follower, §8.4 ACK-payload link): like
	 * init(), but the radio never receives on its own. Until the next
	 * init(), tx() sends every frame, pairing pipe 0 included, with ACK and
	 * the PHY's auto-retransmit (ESB: 3 x 600 µs) and returns:
	 *   - the attempt count (>= 1, so ">= 0 = success" still holds) on ACK;
	 *     an ACK payload reaches @p rx_cb before tx() returns
	 *   - -EIO: no ACK. The frame is dropped but its packet id is rewound:
	 *     sending the SAME bytes again is a retransmit to the hub, which
	 *     then repeats its ACK payload; different bytes are a new frame,
	 *     and the hub counts its last ACK payload as delivered.
	 *   - -ENOTCONN / -EINVAL / other negative as tx() above.
	 * listen() only retunes; sleep() and set_bond() keep the mode.
	 */
	int (*ptx_init)(remappr_phy_rx_cb rx_cb);
#endif
};

/** The active device backend (defined by the selected .c). NULL on hub-only. */
extern const struct remappr_phy_dev_api remappr_phy_dev;

/* ---- HUB / PRX role (== old dongle radio.h, renamed + grouped) ------------ */

/** RX callback — runs in radio IRQ context, must only queue. (== old contract)
 *  @p rssi is the received packet's signal strength in dBm (ESB reports it per
 *  payload); it feeds the §5.9 node directory via remappr_hub_node_set_link.
 *  A backend with no radio (the mock) reports 0. */
typedef void (*remappr_phy_hub_rx_cb)(uint8_t pipe, const uint8_t *data,
				      uint8_t len, int8_t rssi);

/**
 * Hub-role PHY ops. Identical contract to the dongle's former radio.h surface.
 *   init()         — PRX up on @channel: base0+prefix0 = pairing/beacon
 *                    address, base1+prefixes[1..7] = this dongle's bonded
 *                    pipes (@prefixes has 8 entries).
 *   window_begin() — per-period TX window (§15 tick 0): flip to PTX on @channel.
 *   window_tx()    — broadcast one no-ACK frame on the pairing/beacon address
 *                    (the beacon, and pairing/session frames devices catch on
 *                    the shared address). Sent, no delivery proof -> 0.
 *   window_tx_uni() — send ONE frame to a bonded @pipe with HW-ACK requested, so
 *                    ESB auto-retransmits and reports delivery. Used for the §6
 *                    control-relay downlink, whose loss the noack broadcast could
 *                    not recover. Return contract mirrors the device tx():
 *                      - HW-ACKed (node heard it)        -> REMAPPR_PHY_TX_ACKED (>0)
 *                      - no ACK after retransmits        -> -EIO
 *                      - -EINVAL on bad length/pipe; other negative on driver err
 *   window_end()   — resume PRX on the window's channel.
 */
struct remappr_phy_hub_api {
	const struct remappr_phy_caps *caps;
	int (*init)(const uint8_t base1[4], const uint8_t prefixes[8],
		    uint8_t channel, remappr_phy_hub_rx_cb rx_cb);
	int (*window_begin)(uint8_t channel);
	int (*window_tx)(const uint8_t *buf, size_t len);
	int (*window_tx_uni)(uint8_t pipe, const uint8_t *buf, size_t len);
	int (*window_end)(void);
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	/*
	 * ACK-payload mode (ESB peer coordinator, §8.4): after init() the hub
	 * stays in receive and every downlink rides the ACK of a device frame.
	 * At most ONE payload is armed at a time, on any pipe. The PHY sends it
	 * in the ACK of the next new frame on its pipe (and again on every
	 * retransmit of that frame); the NEXT new frame on that pipe proves the
	 * device got it: the payload is dropped and set_ack_cb's callback gets
	 * the pipe, from radio IRQ context, before that frame reaches rx_cb.
	 * Mixing with the window ops is allowed (the dongle does, link speed
	 * plan S1) but window_begin() drops an armed payload without a
	 * callback: the caller must treat it as unconfirmed and re-arm.
	 *   set_ack_cb() — the delivered callback (NULL = none).
	 *   ack_put()    — arm @buf for @pipe. 0, -EBUSY while one is armed or
	 *                  @pipe still holds a dropped one (until its next new
	 *                  frame), -EINVAL on bad length/pipe.
	 *   ack_drop()   — drop the armed payload, no callback (0 if none).
	 *   ack_listen() — retune reception to @channel; an armed payload stays.
	 */
	void (*set_ack_cb)(void (*cb)(uint8_t pipe));
	int (*ack_put)(uint8_t pipe, const uint8_t *buf, size_t len);
	int (*ack_drop)(void);
	int (*ack_listen)(uint8_t channel);
#endif
};

/** The active hub backend (defined by the selected .c). NULL on device-only. */
extern const struct remappr_phy_hub_api remappr_phy_hub;

/* ---- One radio, two roles (CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE, §8.4) ------ */

/** Which role owns the radio in an image built with both. */
enum remappr_phy_role {
	REMAPPR_PHY_ROLE_NONE = 0, /**< nobody: the radio is stopped */
	REMAPPR_PHY_ROLE_DEV  = 1, /**< remappr_phy_dev (an ESB-peer follower) */
	REMAPPR_PHY_ROLE_HUB  = 2, /**< remappr_phy_hub (an ESB-peer coordinator) */
};

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
/**
 * Hand the radio to @p role. A change stops the radio first; the new role's
 * glue then calls that role's init(). Until it does, and for the role that lost
 * it, every call of the other vtable returns -EBUSY and leaves the radio alone.
 * @return 0, or -EINVAL for an unknown role.
 */
int remappr_phy_set_role(enum remappr_phy_role role);

/** The role that owns the radio now. */
enum remappr_phy_role remappr_phy_get_role(void);

#define REMAPPR_PHY_OWNS(role) (remappr_phy_get_role() == (role))
#else
/* One role per image: it always owns the radio. */
#define REMAPPR_PHY_OWNS(role) true
#endif

#ifdef __cplusplus
}
#endif
#endif /* REMAPPR_RADIO_PHY_H_ */
