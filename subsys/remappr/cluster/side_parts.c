// Pattern check: no GoF pattern (-) — rejected — one once-per-boot loop over two devicetree phandle lists plus a membership test.
/*
 * Side-gated parts (docs/plans/universal-device-model.md §2.2, §5.2 D7 part 4): the
 * remappr,side-parts node lists, per side, parts marked zephyr,deferred-init.
 * The first side this half runs starts its list; the other list stays off.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <remappr/cluster_id.h>
#include <remappr/part_registry.h>
#include <remappr/side_parts.h>

LOG_MODULE_REGISTER(remappr_side_parts, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#define SP DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_side_parts)

/* A listed part nothing may start at boot. */
#define SP_CHECK(node, prop, idx)                                                                  \
	BUILD_ASSERT(DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), zephyr_deferred_init),            \
		     "a side-gated part needs zephyr,deferred-init");
#define SP_DEV(node, prop, idx) DEVICE_DT_GET(DT_PHANDLE_BY_IDX(node, prop, idx)),
#define SP_LIST(prop) {IF_ENABLED(DT_NODE_HAS_PROP(SP, prop), (DT_FOREACH_PROP_ELEM(SP, prop, SP_DEV))) NULL}

IF_ENABLED(DT_NODE_HAS_PROP(SP, left), (DT_FOREACH_PROP_ELEM(SP, left, SP_CHECK)))
IF_ENABLED(DT_NODE_HAS_PROP(SP, right), (DT_FOREACH_PROP_ELEM(SP, right, SP_CHECK)))

static const struct device *const left_parts[] = SP_LIST(left);
static const struct device *const right_parts[] = SP_LIST(right);
/* By side value: REMAPPR_SIDE_LEFT, REMAPPR_SIDE_RIGHT. */
static const struct device *const *const lists[] = {left_parts, right_parts};

static atomic_t applied = ATOMIC_INIT(REMAPPR_SIDE_NONE);
static atomic_t waiting_logged;

static bool listed(const struct device *const *list, const void *dev)
{
	for (; *list != NULL; list++) {
		if ((const void *)*list == dev) {
			return true;
		}
	}
	return false;
}

void remappr_side_parts_apply(uint8_t side)
{
	if (side >= ARRAY_SIZE(lists)) {
		if (side == REMAPPR_SIDE_NONE && atomic_cas(&waiting_logged, 0, 1)) {
			LOG_INF("side-gated parts wait for a side");
		}
		return;
	}
	if (!atomic_cas(&applied, REMAPPR_SIDE_NONE, side)) {
		return; /* once per boot (§5.2) */
	}
	for (const struct device *const *d = lists[side]; *d != NULL; d++) {
		const int err = device_init(*d);

		if (err != 0 && err != -EALREADY) {
			LOG_ERR("%s: start failed (%d)", (*d)->name, err);
		}
	}
	LOG_INF("side %u parts started", side);
#if IS_ENABLED(CONFIG_REMAPPR_PART)
	remappr_part_resettle();
#endif
}

bool remappr_side_parts_absent(const void *dev)
{
	const atomic_val_t side = atomic_get(&applied);

	if (dev == NULL || side == REMAPPR_SIDE_NONE) {
		return false;
	}
	return listed(lists[side ^ 1], dev) && !listed(lists[side], dev);
}
