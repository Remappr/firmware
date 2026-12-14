/*
 * subsys/remappr/wireless/wireless.c — the wireless MCU-family switch.
 *
 * Resolves the ONE family descriptor linked into this image (the
 * REMAPPR_WIRELESS_MCU_FAMILY Kconfig choice picks exactly one family's
 * translation units) and logs it at bring-up. Selection is a compile-time
 * ladder, not a runtime table: only the selected family's descriptor object is
 * linked, so there is nothing to dispatch over at runtime. New families extend
 * the ladder — see docs/dev/adding-a-wireless-family.md.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/wireless.h>

#include <zephyr/init.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_wireless, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_WIRELESS_FAMILY_NORDIC)
extern const struct remappr_wireless_family remappr_wireless_family_nordic;
#define REMAPPR_WIRELESS_ACTIVE (&remappr_wireless_family_nordic)
/*
 * Fill a family slot -> add its arm here, e.g.
 *   #elif defined(CONFIG_REMAPPR_WIRELESS_FAMILY_ESP32)
 *   extern const struct remappr_wireless_family remappr_wireless_family_esp32;
 *   #define REMAPPR_WIRELESS_ACTIVE (&remappr_wireless_family_esp32)
 */
#else
/* No proprietary radio family (native_sim, wired / BLE-only). */
static const struct remappr_wireless_family remappr_wireless_family_none = {
	.name = "none",
	.phy = "none",
	.has_dev = false,
	.has_hub = false,
};
#define REMAPPR_WIRELESS_ACTIVE (&remappr_wireless_family_none)
#endif

const struct remappr_wireless_family *remappr_wireless_family(void)
{
	return REMAPPR_WIRELESS_ACTIVE;
}

static int remappr_wireless_banner(void)
{
	const struct remappr_wireless_family *f = remappr_wireless_family();

	LOG_INF("wireless family: %s (phy %s)%s%s", f->name, f->phy,
		f->has_dev ? " [dev]" : "", f->has_hub ? " [hub]" : "");
	return 0;
}

SYS_INIT(remappr_wireless_banner, APPLICATION, 0);
