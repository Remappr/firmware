// Pattern check: Observer (Tier 1) — applied — value sources register in a link-time list and the screen service pulls from them by id; providers never know the screen.
/*
 * Remappr screen service (display part design §3): draws what TBL_DISPLAY says
 * each display shows, from the values the device's services provide.
 *
 * A service that has a value a screen can show registers a source for its
 * registry ids (REMAPPR_SCREEN_SRC_*, include/remappr/screen.h), and says when
 * it changed:
 *
 *     static int my_read(uint8_t id, struct remappr_screen_value *v)
 *     {
 *             v->num = level;
 *             return 0;
 *     }
 *     REMAPPR_SCREEN_SOURCE_DEFINE(my_level, REMAPPR_SCREEN_SRC_BATTERY,
 *                                  REMAPPR_SCREEN_SRC_BATTERY, my_read);
 *     ...
 *     remappr_screen_changed();
 *
 * A display no page names shows the fallback drawer's content (the OLED
 * service's four text slots).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SCREEN_SVC_H_
#define REMAPPR_SCREEN_SVC_H_

#include <stdint.h>

#include <zephyr/sys/iterable_sections.h>

#include <remappr/canvas.h>
#include <remappr/screen.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Longest text value. */
#define REMAPPR_SCREEN_TEXT_MAX 24U

/** One value as a source gives it: text when text_len > 0, else num. */
struct remappr_screen_value {
	int32_t num;
	uint8_t text_len;
	char text[REMAPPR_SCREEN_TEXT_MAX];
};

/** A provider of the registry ids [first, last]. */
struct remappr_screen_source {
	uint8_t first;
	uint8_t last;
	/** Fill @p v for @p id. @return 0, or -ENODATA while there is none. */
	int (*read)(uint8_t id, struct remappr_screen_value *v);
};

#define REMAPPR_SCREEN_SOURCE_DEFINE(_name, _first, _last, _read)                                  \
	static const STRUCT_SECTION_ITERABLE(remappr_screen_source, _name) = {                     \
		.first = (_first),                                                                 \
		.last = (_last),                                                                   \
		.read = (_read),                                                                   \
	}

/** Read value @p id from whichever source provides it. @return 0, -ENOENT
 *  (no source) or the source's error. */
int remappr_screen_read(uint8_t id, struct remappr_screen_value *v);

/** Something a screen may show changed: draw again soon. Any context. */
void remappr_screen_changed(void);

/** What a display no page names shows: @p draw fills its canvas (cleared
 *  first). One drawer; NULL leaves such displays blank. */
void remappr_screen_set_fallback(void (*draw)(uint8_t d, struct remappr_canvas *cv));

/** The host value keys (REMAPPR_SCREEN_SRC_HOST + key) the stored pages
 *  show, a clock counting as the TIME key, each once, up to @p cap into
 *  @p out. @return how many. */
int remappr_screen_host_keys(uint8_t *out, uint8_t cap);

/** Is page content drawn on display @p d (a page names it)? */
bool remappr_screen_has_page(uint8_t d);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SCREEN_SVC_H_ */
