/*
 * The lights of a node with an LED service (CONFIG_REMAPPR_RGB_LED), the same on
 * every function of the node: the config's per-key colors (TBL_RGB) and lighting
 * defaults (TBL_LIGHTING), applied at boot and on every COMMIT, never the stored
 * ones in recovery. The lighting verbs are node_lighting_action (node_sinks.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_LIGHTING_H_
#define REMAPPR_APP_NODE_LIGHTING_H_

#include <stdint.h>

#include <remappr/rgb.h>

/** Layers of per-key colors a mouse or joystick keeps: its keymap's. */
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#define NODE_LIGHTING_LAYERS CONFIG_REMAPPR_NODE_ENGINE_LAYERS
#else
#define NODE_LIGHTING_LAYERS 1
#endif

/** Once the links are up (an effect is flooded over the node bus): apply the
 *  stored config's lights, else show the boot effect. @p colors (@p cap cells,
 *  layers x positions) holds the per-key colors for the life of the image. */
void node_lighting_boot(struct remappr_rgb *colors, uint32_t cap);

/** The engine's active layer, once per loop pass: the per-key colors follow it. */
void node_lighting_follow(uint8_t layer);

#endif /* REMAPPR_APP_NODE_LIGHTING_H_ */
