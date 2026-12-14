/*
 * remappr-slot on native_sim (firmware update plan, phase 2): FW_BEGIN checks
 * its arg, FW_WRITE takes resends and refuses gaps, FW_STATUS follows the
 * transfer, FW_APPLY refuses an incomplete, corrupted or foreign image and
 * requests a test swap for a good one; TBL_UPDATE's route must be one software
 * can enter; FW_GET_INFO lists the derived route, the slots and the settings.
 *
 * Tests run in name order; the last one applies (and "reboots").
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <errno.h>
#include <string.h>

#include <psa/crypto.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/bootloader.h>
#include <remappr/config_blob.h>
#include <remappr/config_consumer.h>

#include "blob_builder.h"

/* FW_APPLY's reboot lands here; it parks the work queue thread, as a reboot
 * would stop it. */
static volatile int reboots;

void __wrap_sys_reboot(int type)
{
	ARG_UNUSED(type);
	reboots++;
	k_thread_suspend(k_current_get());
}

/* ---- a minimal MCUboot image --------------------------------------------- */

#define HDR   32U
#define BODY  3000U
#define HW_ID CONFIG_REMAPPR_HW_ID

static uint8_t image[2048 + HDR + BODY];
static size_t image_len;

static void put_tlv(size_t *o, uint16_t type, const void *v, uint16_t len)
{
	sys_put_le16(type, &image[*o]);
	sys_put_le16(len, &image[*o + 2]);
	memcpy(&image[*o + 4], v, len);
	*o += 4U + len;
}

/* Build an image of @p cls for @p hw_id; @p body_seed varies its bytes. */
static void make_image(uint8_t cls, const char *hw_id, uint8_t body_seed)
{
	const uint16_t blen = (uint16_t)strlen(hw_id);
	const uint16_t prot = 4U + (4U + 1U) + (4U + blen);
	size_t o = HDR + BODY;
	uint8_t hash[32];
	size_t hlen;

	memset(image, 0, sizeof(image));
	sys_put_le32(0x96f3b83dU, &image[0]);
	sys_put_le16(HDR, &image[8]);
	sys_put_le16(prot, &image[10]);
	sys_put_le32(BODY, &image[12]);
	image[20] = 1; /* version 1.2.3 */
	image[21] = 2;
	sys_put_le16(3, &image[22]);
	for (size_t i = 0; i < BODY; i++) {
		image[HDR + i] = (uint8_t)(i * 7U + body_seed);
	}
	sys_put_le16(0x6908U, &image[o]);
	sys_put_le16(prot, &image[o + 2]);
	o += 4U;
	put_tlv(&o, REMAPPR_FW_TLV_CLASS, &cls, 1U);
	put_tlv(&o, REMAPPR_FW_TLV_HW_ID, hw_id, blen);

	zassert_equal(psa_hash_compute(PSA_ALG_SHA_256, image, o, hash, sizeof(hash), &hlen),
		      PSA_SUCCESS);
	sys_put_le16(0x6907U, &image[o]);
	sys_put_le16(4U + 4U + 32U, &image[o + 2]);
	o += 4U;
	put_tlv(&o, 0x10U, hash, 32U);
	image_len = o;
}

/* ---- driving the verbs --------------------------------------------------- */

static uint8_t out[64];
static size_t olen;

static int cmd(enum remappr_fw_op op, const uint8_t *arg, size_t len)
{
	return remappr_fw_cmd(op, arg, len, out, sizeof(out), &olen);
}

static int begin(uint32_t size, uint8_t id0)
{
	uint8_t arg[REMAPPR_FW_BEGIN_ARG_LEN] = {REMAPPR_FW_INFO_IMAGE_MAIN};

	sys_put_le32(size, &arg[1]);
	memset(&arg[5], id0, REMAPPR_FW_ID_LEN);
	return cmd(REMAPPR_FW_OP_BEGIN, arg, sizeof(arg));
}

static int write_at(uint32_t off, size_t n)
{
	uint8_t arg[4 + 47];

	sys_put_le32(off, arg);
	memcpy(&arg[4], &image[off], n);
	return cmd(REMAPPR_FW_OP_WRITE, arg, 4U + n);
}

static uint32_t reply_u32(void)
{
	return sys_get_le32(out);
}

/* @p id stands for the file's hash prefix: a new image, a new id. */
static void send_all(uint8_t id)
{
	zassert_ok(begin(image_len, id));
	for (uint32_t off = 0; off < image_len; off += 47U) {
		zassert_ok(write_at(off, MIN(47U, image_len - off)));
	}
	zassert_equal(reply_u32(), image_len);
}

static uint8_t apply(void)
{
	int rc = cmd(REMAPPR_FW_OP_APPLY, NULL, 0);

	return rc == 0 ? 0U : out[0];
}

/* ---- tests --------------------------------------------------------------- */

ZTEST(fw_slot, test_1_begin_args)
{
	uint8_t arg[REMAPPR_FW_BEGIN_ARG_LEN] = {1}; /* image 1: no such image */

	sys_put_le32(1000, &arg[1]);
	zassert_equal(cmd(REMAPPR_FW_OP_BEGIN, arg, sizeof(arg)), -EINVAL);
	zassert_equal(cmd(REMAPPR_FW_OP_BEGIN, arg, sizeof(arg) - 1U), -EINVAL);
	zassert_equal(begin(16, 0), -EINVAL, "smaller than a header");
	zassert_equal(begin(0x69000, 0), -EINVAL, "larger than the slot allows");
	zassert_equal(write_at(0, 10), -EBUSY, "no transfer open");
}

ZTEST(fw_slot, test_2_write_rules)
{
	make_image(remappr_fw_image_class(), HW_ID, 1);
	zassert_ok(begin(image_len, 0x11));
	zassert_equal(reply_u32(), 0);

	zassert_ok(write_at(0, 47));
	zassert_ok(write_at(0, 47), "a resend is taken");
	zassert_equal(reply_u32(), 47);
	zassert_ok(write_at(20, 47), "an overlap writes only the new part");
	zassert_equal(reply_u32(), 67);
	zassert_equal(write_at(100, 10), -EBUSY, "a gap is refused");
	zassert_equal(reply_u32(), 67, "and says where to go on");

	zassert_ok(cmd(REMAPPR_FW_OP_STATUS, NULL, 0));
	zassert_equal(olen, REMAPPR_FW_STATUS_LEN);
	zassert_equal(out[0], REMAPPR_FW_XFER_RECEIVING);
	zassert_equal(sys_get_le32(&out[1]), 67);
	zassert_equal(sys_get_le32(&out[5]), image_len);
	zassert_equal(out[9], 0x11);

	zassert_ok(begin(image_len, 0x11), "a resent BEGIN keeps the transfer");
	zassert_equal(reply_u32(), 67);

	zassert_equal(apply(), REMAPPR_FW_APPLY_INCOMPLETE);
	zassert_ok(cmd(REMAPPR_FW_OP_ABORT, NULL, 0));
	zassert_ok(cmd(REMAPPR_FW_OP_STATUS, NULL, 0));
	zassert_equal(out[0], REMAPPR_FW_XFER_IDLE);
}

ZTEST(fw_slot, test_3_refuses_bad_images)
{
	make_image(remappr_fw_image_class(), HW_ID, 2);
	image[HDR + 5] ^= 0xFF; /* after hashing: the body no longer matches */
	send_all(2);
	zassert_equal(apply(), REMAPPR_FW_APPLY_HASH);

	make_image(remappr_fw_image_class() + 1U, HW_ID, 3);
	send_all(3);
	zassert_equal(apply(), REMAPPR_FW_APPLY_CLASS);

	make_image(remappr_fw_image_class(), "other_board/soc", 4);
	send_all(4);
	zassert_equal(apply(), REMAPPR_FW_APPLY_BOARD);

	make_image(remappr_fw_image_class(), HW_ID "@2", 6); /* ours is only a prefix */
	send_all(6);
	zassert_equal(apply(), REMAPPR_FW_APPLY_BOARD);

	if (strcmp(HW_ID, CONFIG_BOARD_TARGET) != 0) {
		/* Another product on the same board: the board target is not enough. */
		make_image(remappr_fw_image_class(), CONFIG_BOARD_TARGET, 7);
		send_all(7);
		zassert_equal(apply(), REMAPPR_FW_APPLY_BOARD);
	}

	make_image(remappr_fw_image_class(), HW_ID, 5);
	image[0] = 0;
	send_all(5);
	zassert_equal(apply(), REMAPPR_FW_APPLY_HEADER);
	zassert_equal(reboots, 0);
	zassert_ok(cmd(REMAPPR_FW_OP_ABORT, NULL, 0));
}

ZTEST(fw_slot, test_4_update_table_route)
{
	struct bb b;
	const uint8_t ok[] = {REMAPPR_UPDATE_SET_ROUTE | REMAPPR_UPDATE_SET_CONFIRM_S, 30, 0, 0,
			      REMAPPR_UPDATE_ROUTE_DEFAULT};
	const uint8_t manual[] = {REMAPPR_UPDATE_SET_ROUTE, 0, 0, 0, 0};
	const uint8_t past[] = {REMAPPR_UPDATE_SET_ROUTE, 0, 0, 0, 1};
	const uint8_t *cases[] = {ok, manual, past};
	const int want[] = {REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_BOUNDS, REMAPPR_CONFIG_ERR_BOUNDS};

	for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
		bb_init(&b);
		bb_table_begin(&b, REMAPPR_TBL_UPDATE, 1);
		for (size_t i = 0; i < sizeof(ok); i++) {
			bb_put8(&b, cases[c][i]);
		}
		bb_table_end(&b);
		bb_finalize(&b, 1, 1, 1);
		zassert_equal(remappr_config_consumers_check(b.buf, b.len), want[c], "case %zu", c);
		if (c == 0) {
			remappr_config_consumers_apply(b.buf, b.len);
		}
	}
	zassert_equal(remappr_update_confirm_s(), 30, "the config's window");
	zassert_equal(remappr_update_checks(), REMAPPR_UPDATE_CHECK_APP, "devicetree's checks");
	remappr_config_consumers_apply(NULL, 0);
	zassert_equal(remappr_update_confirm_s(), CONFIG_REMAPPR_FW_CONFIRM_S, "defaults again");
}

/* Find record @p type in FW_GET_INFO's list; @return its body or NULL. */
static const uint8_t *info_rec(const uint8_t *buf, size_t len, uint8_t type, uint8_t nth)
{
	for (size_t o = 0; o + 2U <= len; o += 2U + buf[o + 1]) {
		if (buf[o] == type && nth-- == 0U) {
			return &buf[o + 2];
		}
	}
	return NULL;
}

ZTEST(fw_slot, test_5_fw_info)
{
	uint8_t buf[REMAPPR_FW_INFO_MAX];
	const size_t n = remappr_fw_info_build(buf, sizeof(buf));
	const uint8_t *slot_route = info_rec(buf, n, REMAPPR_FW_INFO_ROUTE, 1);
	const uint8_t *slot = info_rec(buf, n, REMAPPR_FW_INFO_SLOT, 0);
	const uint8_t *upd = info_rec(buf, n, REMAPPR_FW_INFO_UPDATE, 0);

	zassert_true(n > 0);
	zassert_not_null(slot_route, "the derived route follows the declared one");
	zassert_equal(slot_route[0], 1, "its index is after the declared routes");
	zassert_equal(slot_route[1], REMAPPR_FW_ROUTE_REMAPPR_SLOT);
	zassert_equal(slot_route[2], REMAPPR_FW_ROUTE_F_CHECKED | REMAPPR_FW_ROUTE_F_REVERTS);
	zassert_not_null(slot);
	zassert_equal(sys_get_le32(&slot[10]), 0x69000 - 2U * 4096U, "slot less two sectors");
	zassert_false(slot[9] & (REMAPPR_FW_SLOT_F_TEST | REMAPPR_FW_SLOT_F_PENDING));
	zassert_not_null(upd);
	zassert_equal(sys_get_le16(upd), CONFIG_REMAPPR_FW_CONFIRM_S);
	zassert_equal(upd[2], REMAPPR_UPDATE_CHECK_APP);
	zassert_equal(upd[3], REMAPPR_UPDATE_ROUTE_DEFAULT);
	zassert_equal(upd[4], 0x07, "every field a default");

	const uint8_t *id = info_rec(buf, n, REMAPPR_FW_INFO_HW_ID, 0);

	zassert_not_null(id, "the hw_id record");
	zassert_equal(id[-1], strlen(HW_ID));
	zassert_mem_equal(id, HW_ID, strlen(HW_ID), "CONFIG_REMAPPR_HW_ID");
}

ZTEST(fw_slot, test_9_apply_requests_a_test_swap)
{
	make_image(remappr_fw_image_class(), HW_ID, 9);
	send_all(9);
	zassert_ok(cmd(REMAPPR_FW_OP_STATUS, NULL, 0));
	zassert_equal(out[0], REMAPPR_FW_XFER_COMPLETE);

	zassert_equal(apply(), 0);
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_TEST, "slot 1 swaps in on the next boot");
	zassert_ok(cmd(REMAPPR_FW_OP_STATUS, NULL, 0));
	zassert_equal(out[0], REMAPPR_FW_XFER_IDLE, "the transfer is done with");

	uint8_t rec[REMAPPR_FW_SLOT_REC_LEN];

	remappr_fw_slot_rec(rec);
	zassert_equal(rec[5], 1, "slot 1 version major");
	zassert_equal(rec[6], 2);
	zassert_equal(sys_get_le16(&rec[7]), 3);
	zassert_true(rec[9] & REMAPPR_FW_SLOT_F_PENDING);
	zassert_true(rec[9] & REMAPPR_FW_SLOT_F_SLOT1);

	k_msleep(REMAPPR_FW_ENTER_DELAY_MS + 100);
	zassert_equal(reboots, 1, "reboots after the reply");
}

static void *setup(void)
{
	zassert_equal(psa_crypto_init(), PSA_SUCCESS);
	return NULL;
}

ZTEST_SUITE(fw_slot, NULL, setup, NULL, NULL, NULL);
