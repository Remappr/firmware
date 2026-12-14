/*
 * Remappr keycodes (keymap-dsl §5.3) — the RK_* namespace for `&key` and the
 * keycode parameter of every action.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * Values ARE the USB HID Usage Table codes (Keyboard/Keypad page 0x07,
 * https://usb.org/sites/default/files/hut1_7.pdf) — identical to the HID usages
 * input_to_hid_code() already produces, so an action carries the usage directly
 * and the engine emits it with no translation. RK_* is the ONE keycode namespace
 * (no INPUT_KEY_* / KC_ / bare numbers; keymap-dsl §0).
 *
 * Modifier masks: an action that takes MODS (&modtap / &autoshift / &stickymod)
 * accepts a single modifier RK_* name (e.g. &modtap RK_LSHIFT RK_A) — the parser
 * converts a modifier USAGE (0xE0..0xE7) to its mask bit. A multi-modifier mask
 * is built from the REMAPPR HID modifier bits (future helper); single-mod is the
 * common case and is what these names cover.
 *
 * This ships the codes used today plus the common page; the rest of the usage
 * table is filled in incrementally (see the TODO block at the end).
 */

#ifndef DT_BINDINGS_REMAPPR_KEYS_H_
#define DT_BINDINGS_REMAPPR_KEYS_H_

/* ---- Letters (0x04..0x1D) ------------------------------------------------ */
#define RK_A 0x04
#define RK_B 0x05
#define RK_C 0x06
#define RK_D 0x07
#define RK_E 0x08
#define RK_F 0x09
#define RK_G 0x0A
#define RK_H 0x0B
#define RK_I 0x0C
#define RK_J 0x0D
#define RK_K 0x0E
#define RK_L 0x0F
#define RK_M 0x10
#define RK_N 0x11
#define RK_O 0x12
#define RK_P 0x13
#define RK_Q 0x14
#define RK_R 0x15
#define RK_S 0x16
#define RK_T 0x17
#define RK_U 0x18
#define RK_V 0x19
#define RK_W 0x1A
#define RK_X 0x1B
#define RK_Y 0x1C
#define RK_Z 0x1D

/* ---- Number row (0x1E..0x27) — 1..9 then 0 ------------------------------- */
#define RK_1 0x1E
#define RK_2 0x1F
#define RK_3 0x20
#define RK_4 0x21
#define RK_5 0x22
#define RK_6 0x23
#define RK_7 0x24
#define RK_8 0x25
#define RK_9 0x26
#define RK_0 0x27

/* ---- Whitespace / editing (0x28..0x2C) ----------------------------------- */
#define RK_ENTER     0x28
#define RK_ESC       0x29
#define RK_BACKSPACE 0x2A
#define RK_TAB       0x2B
#define RK_SPACE     0x2C

/* ---- Punctuation (0x2D..0x38) -------------------------------------------- */
#define RK_MINUS        0x2D /* - _ */
#define RK_EQUAL        0x2E /* = + */
#define RK_LEFTBRACKET  0x2F /* [ { */
#define RK_RIGHTBRACKET 0x30 /* ] } */
#define RK_BACKSLASH    0x31 /* \ | */
#define RK_SEMICOLON    0x33 /* ; : */
#define RK_QUOTE        0x34 /* ' " */
#define RK_GRAVE        0x35 /* ` ~ */
#define RK_COMMA        0x36 /* , < */
#define RK_DOT          0x37 /* . > */
#define RK_SLASH        0x38 /* / ? */
#define RK_CAPSLOCK     0x39

/* ---- Function row F1..F12 (0x3A..0x45) ----------------------------------- */
#define RK_F1  0x3A
#define RK_F2  0x3B
#define RK_F3  0x3C
#define RK_F4  0x3D
#define RK_F5  0x3E
#define RK_F6  0x3F
#define RK_F7  0x40
#define RK_F8  0x41
#define RK_F9  0x42
#define RK_F10 0x43
#define RK_F11 0x44
#define RK_F12 0x45

/* ---- System / navigation cluster (0x46..0x52) ---------------------------- */
#define RK_PRINTSCREEN 0x46
#define RK_SCROLLLOCK  0x47
#define RK_PAUSE       0x48
#define RK_INSERT      0x49
#define RK_HOME        0x4A
#define RK_PAGEUP      0x4B
#define RK_DELETE      0x4C
#define RK_END         0x4D
#define RK_PAGEDOWN    0x4E
#define RK_RIGHT       0x4F
#define RK_LEFT        0x50
#define RK_DOWN        0x51
#define RK_UP          0x52

/* ---- Keypad (0x53..0x63, 0x67, 0x85) ------------------------------------- */
#define RK_NUMLOCK   0x53
#define RK_KPSLASH   0x54
#define RK_KPASTERISK 0x55
#define RK_KPMINUS   0x56
#define RK_KPPLUS    0x57
#define RK_KPENTER   0x58
#define RK_KP1       0x59
#define RK_KP2       0x5A
#define RK_KP3       0x5B
#define RK_KP4       0x5C
#define RK_KP5       0x5D
#define RK_KP6       0x5E
#define RK_KP7       0x5F
#define RK_KP8       0x60
#define RK_KP9       0x61
#define RK_KP0       0x62
#define RK_KPDOT     0x63
#define RK_KPEQUAL   0x67
#define RK_KPCOMMA   0x85

/* ---- Misc (0x65) --------------------------------------------------------- */
#define RK_APPLICATION 0x65 /* context-menu key */

/* ---- Function row F13..F24 (0x68..0x73) ---------------------------------- */
#define RK_F13 0x68
#define RK_F14 0x69
#define RK_F15 0x6A
#define RK_F16 0x6B
#define RK_F17 0x6C
#define RK_F18 0x6D
#define RK_F19 0x6E
#define RK_F20 0x6F
#define RK_F21 0x70
#define RK_F22 0x71
#define RK_F23 0x72
#define RK_F24 0x73

/* ---- Modifiers (0x E0..0xE7) — usable as a key OR a single MODS mask ------ */
#define RK_LCTRL  0xE0
#define RK_LSHIFT 0xE1
#define RK_LALT   0xE2
#define RK_LGUI   0xE3
#define RK_RCTRL  0xE4
#define RK_RSHIFT 0xE5
#define RK_RALT   0xE6
#define RK_RGUI   0xE7

/* ---- &system action argument (enum remappr_system_action) ---------------- */
#define RK_SYS_RESET         0
#define RK_SYS_BOOTLOADER    1
#define RK_SYS_SOFT_OFF      2
#define RK_SYS_EXT_POWER     3 /* toggle VCC to peripherals (§5.2-I) */
#define RK_SYS_CLEAR_STORAGE 4 /* wipe stored config                 */
#define RK_SYS_DEBUG         5 /* toggle debug / console output      */
#define RK_SYS_NKRO          6 /* toggle N-key rollover report mode  */
#define RK_SYS_SWAP_KEYS     7 /* apply runtime key-position swaps   */
#define RK_SYS_UNPAIR        8 /* forget the dongle, re-pair afresh  */

/* ---- &consumer argument: Consumer page (0x0C) media usages (RC_*) ---------
 * Values ARE USB HID Consumer-page (0x0C) usage IDs (HUT 1.7 §10) — a separate
 * namespace from the RK_* keyboard page. Carried in the action's param0 and
 * emitted on the consumer-control HID interface (full-state: usage on press, 0
 * on release). Add more from the spec as boards need them — never invent a value.
 */
#define RC_VOL_UP        0x00E9 /* Volume Increment                          */
#define RC_VOL_DOWN      0x00EA /* Volume Decrement                          */
#define RC_MUTE          0x00E2 /* Mute                                      */
#define RC_PLAY_PAUSE    0x00CD /* Play/Pause                                */
#define RC_STOP          0x00B7 /* Stop                                      */
#define RC_NEXT          0x00B5 /* Scan Next Track                           */
#define RC_PREV          0x00B6 /* Scan Previous Track                       */
#define RC_EJECT         0x00B8 /* Eject                                     */
#define RC_BRIGHT_UP     0x006F /* Display Brightness Increment              */
#define RC_BRIGHT_DOWN   0x0070 /* Display Brightness Decrement              */
#define RC_MEDIA_SELECT  0x0183 /* AL Consumer Control Config (media player) */
#define RC_MAIL          0x018A /* AL Email Reader                           */
#define RC_CALC          0x0192 /* AL Calculator                             */
#define RC_WWW_SEARCH    0x0221 /* AC Search                                 */
#define RC_WWW_HOME      0x0223 /* AC Home                                   */
#define RC_WWW_BACK      0x0224 /* AC Back                                   */
#define RC_WWW_FORWARD   0x0225 /* AC Forward                                */
#define RC_WWW_STOP      0x0226 /* AC Stop                                   */
#define RC_WWW_REFRESH   0x0227 /* AC Refresh                                */
#define RC_WWW_FAVORITES 0x022A /* AC Bookmarks                              */

/* ---- &syscontrol argument: Generic Desktop (0x01) System Control usages ----
 * Values ARE USB HID Generic-Desktop-page usage IDs (HUT 1.7 §4, the System
 * Control collection, GD usage 0x80) — yet another namespace, distinct from the
 * RK_* keyboard page, the RC_* consumer page AND the local RK_SYS_* device verbs
 * (those are small enum values handled on-device, not sent to the host). Carried
 * in the action's param0 and emitted on the system-control HID interface
 * (full-state: usage on press, 0 on release). Never invent a value — add from
 * the spec as boards need them (the interface declares 0x81..0x8F, Power Down ..
 * Warm Restart; a usage past 0x8F needs a descriptor change, and 0x90..0x93
 * System D-Pad must stay out — it makes Linux see a joystick).
 */
#define RSC_POWER        0x0081 /* System Power Down                         */
#define RSC_SLEEP        0x0082 /* System Sleep                              */
#define RSC_WAKE         0x0083 /* System Wake Up                            */

/*
 * TODO (filled incrementally as boards need them): International / NonUS keys
 * (0x32 NonUS#, 0x64 NonUS\, 0x87..0x8B Intl), Lang1..Lang9 (0x90..0x98), the
 * Power / Execute / Help / Menu cluster (0x66, 0x74..), and KP parenthesis /
 * operators (0xB0..0xC7). Add the RK_* line here with its HID usage value when
 * first referenced — never invent a value.
 */

#endif /* DT_BINDINGS_REMAPPR_KEYS_H_ */
