/* SPDX-License-Identifier: Apache-2.0 */
/* Link-time registry of sensor adapters: a const (ROM) iterable section
 * gathering every REMAPPR_SENSOR_DEFINE() entry. Provides the
 * _remappr_sensor_list_start / _end symbols subsys/remappr/sensor walks. */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(remappr_sensor, Z_LINK_ITERABLE_SUBALIGN)
