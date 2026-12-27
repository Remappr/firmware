/*
 * Remappr remappr-slot route (firmware update plan, phase 2): the FW verbs
 * write a new image into MCUboot's slot 1 while the device runs, FW_APPLY checks
 * it and asks MCUboot for a test swap, and the new image confirms itself once
 * its checks hold within the confirm window (remappr/bootloader.h).
 *
 * The transfer resumes after a reset: the write progress and the transfer's id
 * are kept in settings, so FW_BEGIN with the same size and id carries on.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/dfu/flash_img.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/storage/stream_flash.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>

#include <remappr/bootloader.h>
#include <remappr/config_blob.h>
#if defined(CONFIG_REMAPPR_HID)
#include <remappr/hid.h>
#define USB_READY() remappr_hid_ready()
#elif defined(CONFIG_REMAPPR_HID_MOUSE)
#include <remappr/hid_mouse.h>
#define USB_READY() remappr_hid_mouse_ready()
#elif defined(CONFIG_REMAPPR_HID_GAMEPAD)
#include <remappr/hid_gamepad.h>
#define USB_READY() remappr_hid_gamepad_ready()
#else
#define USB_READY() false /* unreachable: VALIDATE refuses the check */
#endif

LOG_MODULE_DECLARE(remappr_bootloader, CONFIG_REMAPPR_BOOTLOADER_LOG_LEVEL);

#define SLOT0_ID FIXED_PARTITION_ID(slot0_partition)
#define SLOT1_ID FIXED_PARTITION_ID(slot1_partition)

#define KEY_PROG "rfw/prog" /* stream_flash's bytes written */
#define KEY_XFER "rfw/xfer" /* struct xfer_id */
#define PROGRESS_STEP 16384U

/* MCUboot's image header and TLV area (bootutil/image.h). */
#define IMAGE_MAGIC          0x96f3b83dU
#define IMAGE_HEADER_LEN     32U
#define TLV_INFO_MAGIC       0x6907U
#define TLV_PROT_INFO_MAGIC  0x6908U
#define TLV_SHA256           0x10U

struct xfer_id {
	uint32_t size;
	uint8_t id[REMAPPR_FW_ID_LEN];
};

static K_MUTEX_DEFINE(lock);
static struct flash_img_context img;
static struct xfer_id xfer;
static bool active;   /* a transfer is open in this boot */
static size_t saved;  /* bytes written when progress was last saved */

/* ---- settings ------------------------------------------------------------ */

struct direct {
	void *dst;
	size_t len;
	bool found;
};

static int direct_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		     void *param)
{
	struct direct *d = param;

	if (settings_name_next(key, NULL) == 0 && len == d->len &&
	    read_cb(cb_arg, d->dst, d->len) == (ssize_t)d->len) {
		d->found = true;
	}
	return 0;
}

static bool load_key(const char *key, void *dst, size_t len)
{
	struct direct d = {.dst = dst, .len = len};

	return settings_load_subtree_direct(key, direct_cb, &d) == 0 && d.found;
}

static void forget(void)
{
	(void)settings_delete(KEY_XFER);
	(void)settings_delete(KEY_PROG);
	active = false;
	saved = 0;
}

/* ---- slot facts ---------------------------------------------------------- */

/* shortcut: one sector for swap-using-move plus one for MCUboot's trailer
 * (under a sector on every board here); read imgtool's own limit if a board
 * ever has a trailer larger than a sector. */
static uint32_t max_image_size(void)
{
	const struct flash_area *fa;
	struct flash_pages_info pg;
	uint32_t max = 0;

	if (flash_area_open(SLOT1_ID, &fa) != 0) {
		return 0;
	}
	if (flash_get_page_info_by_offs(flash_area_get_device(fa), fa->fa_off, &pg) == 0 &&
	    fa->fa_size > 2U * pg.size) {
		max = fa->fa_size - 2U * pg.size;
	}
	flash_area_close(fa);
	return max;
}

static bool running_test_image(void)
{
	return mcuboot_swap_type() == BOOT_SWAP_TYPE_REVERT;
}

/* ---- the transfer -------------------------------------------------------- */

static uint32_t received(void)
{
	return active ? (uint32_t)(flash_img_bytes_written(&img) + img.stream.buf_bytes) : 0U;
}

static void save_progress(void)
{
	size_t done = flash_img_bytes_written(&img);

	if (done - saved >= PROGRESS_STEP || done == xfer.size) {
		if (stream_flash_progress_save(&img.stream, KEY_PROG) == 0) {
			saved = done;
		}
	}
}

static int fw_begin(const uint8_t *arg, size_t len, uint8_t *out, size_t *olen)
{
	struct xfer_id want;
	struct xfer_id had;

	if (len != REMAPPR_FW_BEGIN_ARG_LEN || arg[0] != REMAPPR_FW_INFO_IMAGE_MAIN) {
		return -EINVAL;
	}
	want.size = sys_get_le32(&arg[1]);
	memcpy(want.id, &arg[5], REMAPPR_FW_ID_LEN);
	if (want.size <= IMAGE_HEADER_LEN || want.size > max_image_size()) {
		return -EINVAL;
	}
	/* Slot 1 holds the image a test swap reverts to: keep it until confirmed. */
	if (running_test_image()) {
		return -EBUSY;
	}
	if (active && memcmp(&want, &xfer, sizeof(want)) == 0) {
		goto reply; /* a resent BEGIN: carry on */
	}
	if (settings_subsys_init() != 0 || flash_img_init_id(&img, SLOT1_ID) != 0) {
		return -EBUSY;
	}
	xfer = want;
	active = true;
	saved = 0;
	if (load_key(KEY_XFER, &had, sizeof(had)) && memcmp(&had, &want, sizeof(want)) == 0 &&
	    stream_flash_progress_load(&img.stream, KEY_PROG) == 0) {
		saved = flash_img_bytes_written(&img);
		LOG_INF("Update resumes at %zu of %u", saved, want.size);
	} else {
		(void)settings_delete(KEY_PROG);
		if (settings_save_one(KEY_XFER, &want, sizeof(want)) != 0) {
			LOG_WRN("Update cannot resume after a reset (settings)");
		}
		LOG_INF("Update begins: %u bytes", want.size);
	}
reply:
	sys_put_le32(received(), out);
	*olen = 4U;
	return 0;
}

static int fw_write(const uint8_t *arg, size_t len, uint8_t *out, size_t *olen)
{
	if (len < 5U) {
		return -EINVAL;
	}
	const uint32_t off = sys_get_le32(arg);
	const uint8_t *data = &arg[4];
	size_t n = len - 4U;
	uint32_t have = received();
	int rc = 0;

	if (!active || off > have) {
		rc = -EBUSY; /* nothing open, or a gap: the reply says where to go on */
	} else if ((uint64_t)off + n > xfer.size) {
		rc = -EINVAL;
	} else if (off + n > have) {
		/* Skip what is already in (a resend that overlaps), write the rest. */
		data += have - off;
		n -= have - off;
		const bool last = (have + n == xfer.size);

		if (flash_img_buffered_write(&img, data, n, last) != 0) {
			LOG_ERR("Slot 1 write failed at %u", have);
			forget();
			rc = -EBUSY;
		} else {
			save_progress();
		}
	}
	sys_put_le32(received(), out);
	*olen = 4U;
	return rc;
}

static void fw_status(uint8_t *out, size_t *olen)
{
	uint8_t st = REMAPPR_FW_XFER_IDLE;
	struct xfer_id x = xfer;
	uint32_t got = received();

	if (active) {
		st = (got == xfer.size) ? REMAPPR_FW_XFER_COMPLETE : REMAPPR_FW_XFER_RECEIVING;
	} else {
		size_t prog = 0;

		memset(&x, 0, sizeof(x));
		if (load_key(KEY_XFER, &x, sizeof(x))) {
			st = REMAPPR_FW_XFER_RESUMABLE;
			got = load_key(KEY_PROG, &prog, sizeof(prog)) ? (uint32_t)prog : 0U;
		}
	}
	out[0] = st;
	sys_put_le32(got, &out[1]);
	sys_put_le32(x.size, &out[5]);
	memcpy(&out[9], x.id, REMAPPR_FW_ID_LEN);
	*olen = REMAPPR_FW_STATUS_LEN;
}

/* ---- checking the image -------------------------------------------------- */

/* Find TLV @p type in the area starting at @p off (its info header); copy up to
 * @p cap bytes of it. @return its length, or -1. */
static int find_tlv(const struct flash_area *fa, uint32_t off, uint16_t magic, uint16_t type,
		    uint8_t *val, size_t cap)
{
	uint8_t h[4];

	if (flash_area_read(fa, off, h, sizeof(h)) != 0 || sys_get_le16(h) != magic) {
		return -1;
	}
	const uint32_t end = off + sys_get_le16(&h[2]);

	for (uint32_t p = off + 4U; p + 4U <= end;) {
		if (flash_area_read(fa, p, h, sizeof(h)) != 0) {
			return -1;
		}
		const uint16_t t = sys_get_le16(h);
		const uint16_t l = sys_get_le16(&h[2]);

		if (p + 4U + l > end) {
			return -1;
		}
		if (t == type) {
			if (l > cap || flash_area_read(fa, p + 4U, val, l) != 0) {
				return -1;
			}
			return l;
		}
		p += 4U + l;
	}
	return -1;
}

/* @return 0, or a REMAPPR_FW_APPLY_* reason. */
static uint8_t check_image(void)
{
	const struct flash_area *fa;
	uint8_t h[IMAGE_HEADER_LEN];
	uint8_t hash[32];
	uint8_t hw_id[REMAPPR_FW_HW_ID_MAX];
	uint8_t rbuf[64];
	uint8_t cls;
	uint8_t why = 0;

	if (flash_area_open(SLOT1_ID, &fa) != 0) {
		return REMAPPR_FW_APPLY_FLASH;
	}
	if (flash_area_read(fa, 0, h, sizeof(h)) != 0) {
		why = REMAPPR_FW_APPLY_FLASH;
		goto out;
	}
	const uint32_t hdr = sys_get_le16(&h[8]);
	const uint32_t prot = sys_get_le16(&h[10]);
	const uint32_t body = hdr + sys_get_le32(&h[12]);

	if (sys_get_le32(h) != IMAGE_MAGIC || hdr < IMAGE_HEADER_LEN || body + prot + 4U > xfer.size ||
	    find_tlv(fa, body + prot, TLV_INFO_MAGIC, TLV_SHA256, hash, sizeof(hash)) != 32) {
		why = REMAPPR_FW_APPLY_HEADER;
		goto out;
	}
	const struct flash_area_check chk = {
		.match = hash, .clen = body + prot, .off = 0, .rbuf = rbuf, .rblen = sizeof(rbuf),
	};

	if (flash_area_check_int_sha256(fa, &chk) != 0) {
		why = REMAPPR_FW_APPLY_HASH;
		goto out;
	}
	/* Images from before phase 2 carry neither TLV and are refused. */
	if (prot == 0U ||
	    find_tlv(fa, body, TLV_PROT_INFO_MAGIC, REMAPPR_FW_TLV_CLASS, &cls, 1) != 1 ||
	    cls != remappr_fw_image_class()) {
		why = REMAPPR_FW_APPLY_CLASS;
		goto out;
	}
	if (find_tlv(fa, body, TLV_PROT_INFO_MAGIC, REMAPPR_FW_TLV_HW_ID, hw_id, sizeof(hw_id)) !=
		    (int)sizeof(CONFIG_REMAPPR_HW_ID) - 1 ||
	    memcmp(hw_id, CONFIG_REMAPPR_HW_ID, sizeof(CONFIG_REMAPPR_HW_ID) - 1U) != 0) {
		why = REMAPPR_FW_APPLY_BOARD;
	}
out:
	flash_area_close(fa);
	return why;
}

static void reboot_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	sys_reboot(SYS_REBOOT_WARM);
}

static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_fn);

static int fw_apply(uint8_t *out, size_t *olen)
{
	uint8_t why = (!active || received() != xfer.size) ? REMAPPR_FW_APPLY_INCOMPLETE
							   : check_image();

	if (why == 0U && boot_request_upgrade(BOOT_UPGRADE_TEST) != 0) {
		why = REMAPPR_FW_APPLY_FLASH;
	}
	if (why != 0U) {
		out[0] = why;
		*olen = 1U;
		return -EBUSY;
	}
	LOG_INF("Update applied: test swap on the next boot");
	forget();
	(void)k_work_reschedule(&reboot_work, K_MSEC(REMAPPR_FW_ENTER_DELAY_MS));
	return 0;
}

/* ---- confirming a new image ---------------------------------------------- */

static bool confirmed_by_app;

static void confirm(void)
{
	if (running_test_image() && boot_write_img_confirmed() == 0) {
		LOG_INF("Image confirmed");
	}
}

static bool checks_hold(uint8_t checks)
{
	bool ok = !(checks & REMAPPR_UPDATE_CHECK_APP) || confirmed_by_app;

	return ok && (!(checks & REMAPPR_UPDATE_CHECK_USB) || USB_READY());
}

static void watch_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(watch_work, watch_fn);

/* Polls the checks of a test image; at the end of the window, reboots so
 * MCUboot puts the previous image back. */
static void watch_fn(struct k_work *w)
{
	ARG_UNUSED(w);

	if (!running_test_image()) {
		return;
	}
	if (checks_hold(remappr_update_checks())) {
		confirm();
		return;
	}
	if (k_uptime_get() >= (int64_t)remappr_update_confirm_s() * MSEC_PER_SEC) {
		LOG_WRN("New image not confirmed within %u s: reverting",
			remappr_update_confirm_s());
		sys_reboot(SYS_REBOOT_WARM);
	}
	(void)k_work_reschedule(&watch_work, K_MSEC(CONFIG_REMAPPR_FW_SLOT_POLL_MS));
}

static int watch_init(void)
{
	if (running_test_image()) {
		LOG_INF("Running a test image: confirm within %u s", remappr_update_confirm_s());
		(void)k_work_reschedule(&watch_work, K_MSEC(CONFIG_REMAPPR_FW_SLOT_POLL_MS));
	}
	return 0;
}

SYS_INIT(watch_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

/* ---- FW verbs and FW_GET_INFO -------------------------------------------- */

int remappr_fw_cmd(enum remappr_fw_op op, const uint8_t *arg, size_t arg_len, uint8_t *out,
		   size_t cap, size_t *olen)
{
	int rc = 0;

	*olen = 0;
	if (cap < REMAPPR_FW_STATUS_LEN) {
		return -EINVAL;
	}
	k_mutex_lock(&lock, K_FOREVER);
	switch (op) {
	case REMAPPR_FW_OP_BEGIN:
		rc = fw_begin(arg, arg_len, out, olen);
		break;
	case REMAPPR_FW_OP_WRITE:
		rc = fw_write(arg, arg_len, out, olen);
		break;
	case REMAPPR_FW_OP_STATUS:
		fw_status(out, olen);
		break;
	case REMAPPR_FW_OP_APPLY:
		rc = fw_apply(out, olen);
		break;
	case REMAPPR_FW_OP_CONFIRM:
		confirmed_by_app = true;
		confirm();
		break;
	case REMAPPR_FW_OP_ABORT:
		forget();
		break;
	default:
		rc = -EINVAL;
		break;
	}
	k_mutex_unlock(&lock);
	return rc;
}

/* @return true when slot @p id holds an image header. */
static bool put_slot_version(int id, uint8_t *v)
{
	struct mcuboot_img_header h;

	memset(v, 0, 4);
	if (boot_read_bank_header(id, &h, sizeof(h)) != 0 || h.mcuboot_version != 1) {
		return false;
	}
	v[0] = h.h.v1.sem_ver.major;
	v[1] = h.h.v1.sem_ver.minor;
	sys_put_le16(h.h.v1.sem_ver.revision, &v[2]);
	return true;
}

void remappr_fw_slot_rec(uint8_t rec[REMAPPR_FW_SLOT_REC_LEN])
{
	const int swap = mcuboot_swap_type();
	uint8_t flags = 0;

	rec[0] = REMAPPR_FW_INFO_IMAGE_MAIN;
	(void)put_slot_version(SLOT0_ID, &rec[1]);
	if (put_slot_version(SLOT1_ID, &rec[5])) {
		flags |= REMAPPR_FW_SLOT_F_SLOT1;
	}
	if (boot_is_img_confirmed()) {
		flags |= REMAPPR_FW_SLOT_F_CONFIRMED;
	}
	if (swap == BOOT_SWAP_TYPE_REVERT) {
		flags |= REMAPPR_FW_SLOT_F_TEST;
	}
	if (swap == BOOT_SWAP_TYPE_TEST || swap == BOOT_SWAP_TYPE_PERM) {
		flags |= REMAPPR_FW_SLOT_F_PENDING;
	}
	rec[9] = flags;
	sys_put_le32(max_image_size(), &rec[10]);
}
