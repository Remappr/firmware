/* SPDX-License-Identifier: Apache-2.0 */
/* Link-time list of config consumers (REMAPPR_CONFIG_CONSUMER_DEFINE). */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_config_consumer, Z_LINK_ITERABLE_SUBALIGN)
