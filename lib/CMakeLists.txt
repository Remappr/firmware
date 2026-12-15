# Remappr pure-C libraries (behavior, config_blob, node_proto) — populated from M2

# Shared CRC-8/CRC-16 CCITT codec (pure, native_sim-tested) — the single
# source of truth used by node_proto and spi_link.
add_subdirectory_ifdef(CONFIG_REMAPPR_CRC crc)

# Identity block encoder (pure, native_sim-tested): how a host recognises a
# Remappr device without VID/PID (docs/plans/usb-ids-plan.md §8.2).
add_subdirectory_ifdef(CONFIG_REMAPPR_IDENTITY identity)

# HID report codec (pure, native_sim-testable) — used by the behavior engine,
# the HID/BLE outputs, the radio link and the dongle.
add_subdirectory_ifdef(CONFIG_REMAPPR_HID_REPORT hid_report)

# Behavior engine (pure C, injected time, native_sim-tested) — §28.
add_subdirectory_ifdef(CONFIG_REMAPPR_BEHAVIOR behavior)

# Keymap-DSL parser: placement cursor walk + action mapping + composite layout
# (pure C, native_sim-tested) — keymap-dsl §5/§6. The DT_FOREACH_* token-array
# builders stay in the keyboard image (app/remappr/src/node/keyboard).
add_subdirectory_ifdef(CONFIG_REMAPPR_KEYMAP_PARSE keymap_parse)

# Binary config blob codec + validator (pure C, native_sim-tested) — §19/§21.
add_subdirectory_ifdef(CONFIG_REMAPPR_CONFIG_BLOB config_blob)

# Universal-response fragmentation: splits an oversized [0xE2][UCH][inner] reply
# into a FRAG chain over one transport frame (pure C, native_sim-tested) — §9.2.
add_subdirectory_ifdef(CONFIG_REMAPPR_CONTROL_FRAG control_frag)

# Dual-slot config storage logic (pure C, native_sim-tested) — §19.
add_subdirectory_ifdef(CONFIG_REMAPPR_CONFIG_STORE config_store)

# Capability registry: what a board physically supports + caps-aware blob
# validation (pure C, native_sim-tested) — §4.
add_subdirectory_ifdef(CONFIG_REMAPPR_CAPABILITIES capabilities)

# Resource budget: static pool headroom reporting for a decoded config
# (pure C, native_sim-tested) — §15.
add_subdirectory_ifdef(CONFIG_REMAPPR_RESOURCE_BUDGET resource_budget)

# Runtime module manager: uniform module contract + pure selection/drive logic
# (pure C, native_sim-tested) — §5/§7. The link-time registry + section walker
# are in subsys/remappr/module_mgr.
add_subdirectory_ifdef(CONFIG_REMAPPR_MODULE_MGR module_mgr)

# Role manager: resolves (caps, declared personality, hints) -> {role,
# personality, enabled-module mask} + pure bridges to the frozen radio/node-role
# enums (pure C, native_sim-tested) — §5/§29. The glue is in
# subsys/remappr/role_mgr; the unified boot path in subsys/remappr/boot.
add_subdirectory_ifdef(CONFIG_REMAPPR_ROLE_MGR role_mgr)

# Node-bus wire codec: COBS framing, CRC, INPUT_EVENT/CONTROL serde
# (pure C, native_sim-tested + fuzzed) — §11/§12.
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_PROTO node_proto)

# BLE multi-host profile-slot manager (pure C, native_sim-tested + fuzzed) — §13.
add_subdirectory_ifdef(CONFIG_REMAPPR_PROFILE_SLOTS profile_slots)

# 2.4 GHz radio wire codec + link-layer logic (pure C, native_sim-tested +
# fuzzed) — §15/§16. Crypto is the §17 session layer below, not here.
add_subdirectory_ifdef(CONFIG_REMAPPR_RADIO_PROTO radio_proto)

# Shared crypto core: the PSA primitives (X25519/ECDH+HKDF/AES-CCM/CSPRNG/ct-eq)
# both session layers build on (PSA-backed, native_sim-tested) — §17/§19.
add_subdirectory_ifdef(CONFIG_REMAPPR_CRYPTO_CORE crypto_core)

# 2.4 GHz pairing + session crypto (PSA-backed, native_sim-tested) — §17.
add_subdirectory_ifdef(CONFIG_REMAPPR_RADIO_CRYPTO radio_crypto)

# Control-plane auth: ephemeral-static X25519 handshake + AES-CCM command
# envelope over crypto_core (pure, native_sim-tested) — §19.
add_subdirectory_ifdef(CONFIG_REMAPPR_CONTROL_AUTH control_auth)

# Device-side link brain: beacon tracking, pairing/session handshakes,
# slotted input TX (pure C over radio_proto + radio_crypto) — §15/§16/§17.
add_subdirectory_ifdef(CONFIG_REMAPPR_RADIO_LINK radio_link)

# Dongle receiver brain: pipes/sessions/beacon/failsafe orchestration
# (pure C over radio_proto + radio_crypto, native_sim-tested) — §15/§16/§17.
add_subdirectory_ifdef(CONFIG_REMAPPR_DONGLE_HUB dongle_hub)

# ESB peer ACK-payload link: follower core + hub ACK queue (pure C over
# radio_proto + radio_crypto, native_sim-tested) — §8.4.
add_subdirectory_ifdef(CONFIG_REMAPPR_PEER_LINK peer_link)

# BLE peer link core: pairing window, reconnect roles, role swap (pure C,
# native_sim-tested) — §8.5.
add_subdirectory_ifdef(CONFIG_REMAPPR_PEER_BLE peer_ble)

# SPI link v2 wire codec: framing, opcodes, version handshake, credit flow
# control between main MCU and radio coprocessor (pure C, native_sim-tested +
# fuzzed) — §14. Split-tier transport under CONFIG_REMAPPR_RADIO_SPI.
add_subdirectory_ifdef(CONFIG_REMAPPR_SPI_LINK spi_link)

# Shared UI/sensor input normalizer: encoder->detent, ADC slider->brightness,
# pointer REL/BTN, key code->position (pure C, native_sim-tested) — §12/§29.
add_subdirectory_ifdef(CONFIG_REMAPPR_UI_INPUT ui/input)

# Part settings: descriptors, value rules, TBL_SENSOR checks, SENSOR-namespace
# replies (pure C, native_sim-tested; docs/plans/sensor-settings-plan.md). Grouped under
# parts/ with the other device-neutral part models.
add_subdirectory_ifdef(CONFIG_REMAPPR_PART_SETTINGS parts/settings)

# UI feedback cluster, grouped under ui/feedback (paths only — §29 regroup;
# Kconfig symbols + <remappr/*.h> include names unchanged).
# RGB effect engine: HSV + time-synced effect render + RGB_SYNC codec
# (pure C, native_sim-tested) — §7. Cluster-synced by state, not pixels.
add_subdirectory_ifdef(CONFIG_REMAPPR_RGB ui/feedback/rgb)

# Haptic pattern engine + HAPTIC_TRIGGER codec (pure C, native_sim-tested) — §7.
add_subdirectory_ifdef(CONFIG_REMAPPR_HAPTIC ui/feedback/haptic)

# DISPLAY_DATA codec for the OLED (pure C, native_sim-tested) — §7.
add_subdirectory_ifdef(CONFIG_REMAPPR_DISPLAY ui/feedback/display)

# 1-bit canvas + font + panel packing (pure C, native_sim-tested) — display part design §2.
add_subdirectory_ifdef(CONFIG_REMAPPR_CANVAS ui/canvas)

# Host values store: slots, pieces, expiry (pure C, native_sim-tested) — display part design §4.
add_subdirectory_ifdef(CONFIG_REMAPPR_HOST_STORE host_values)

# Status LED level logic: which LED is lit for link / pairing / bonded /
# heartbeat (pure C, native_sim-tested).
add_subdirectory_ifdef(CONFIG_REMAPPR_STATUS_LED ui/feedback/status_led)

# Pointer accumulator: coalesces motion/wheel/button events into one mouse
# report per tick (pure C, native_sim-tested) — §15/§29.
add_subdirectory_ifdef(CONFIG_REMAPPR_MOUSE mouse)

# PixArt PAW3395 sensor core: datasheet register sequences, the sequencer that
# walks them, burst decode and resolution (pure C, native_sim-tested) —
# docs/plans/paw3395-driver-plan.md. The bus side is drivers/input/paw3395/remappr_paw3395.c.
add_subdirectory_ifdef(CONFIG_REMAPPR_PAW3395 paw3395)

# Joystick report model: the 17-byte gamepad report, the analog-axis pipeline
# (calibration, deadzone, curve), counted holds and calibration capture (pure
# C, native_sim-tested) — input-layout plan §4.
add_subdirectory_ifdef(CONFIG_REMAPPR_JOYSTICK joystick)

# On-device autocorrect: reversed-trie dictionary + matcher behind
# REMAPPR_BH_AUTOCORRECT (pure C, native_sim-tested) — §5.2-E.
add_subdirectory_ifdef(CONFIG_REMAPPR_AUTOCORRECT autocorrect)

# Semantic action namespace + resolver: maps (personality, action) -> concrete
# output descriptor, mapping (not collapsing) the frozen HID/mouse/connectivity/
# lighting outputs (pure C, native_sim-tested) — §F. The Zephyr output adapter
# is CONFIG_REMAPPR_PERSONALITY_ADAPTER in subsys/remappr/personality.
add_subdirectory_ifdef(CONFIG_REMAPPR_ACTION action)

# HID report-rate step table + clamp: snaps a desired rate to the highest
# supported step within min(USB, radio) ceilings (pure C, native_sim-tested) —
# §7.4. Feeds the GET_RATE_LIMITS / SET_REPORT_RATE control verbs; the per-board
# transport retune wires remappr_control_set_rate_ops() separately.
add_subdirectory_ifdef(CONFIG_REMAPPR_REPORT_RATE report_rate)

# Input layout: the GET_INPUT_LAYOUT pager (INPUT namespace) + a table source
# merging keymap positions with the board's declared inputs (pure C,
# native_sim-tested) — input-layout plan §2.
add_subdirectory_ifdef(CONFIG_REMAPPR_INPUT_LAYOUT input_layout)

# OTA device-side model: BOOTLOADER_COMMAND codec + update-status state machine
# (pure C, native_sim-tested) — §22.
add_subdirectory_ifdef(CONFIG_REMAPPR_OTA ota)

# Safe-mode boot resilience: pure boot-attempt / forced-recovery / mark-good
# FSM over an injected persisted-state seam, plus the compiled-in recovery
# (safe) blob (pure C, native_sim-tested) — §G. The retained-RAM backend,
# safe-boot button, and boot-path integration are in subsys/remappr/safe_mode.
add_subdirectory_ifdef(CONFIG_REMAPPR_SAFE_MODE safe_mode)

# Diagnostics surface: pure encoder/decoder for the GET_DIAGNOSTICS snapshot
# (boot reason, role/personality, enabled modules, resource headroom, config
# version, stack high-water) (pure C, native_sim-tested) — §20. The Zephyr glue
# that reads the live values is in subsys/remappr/diagnostics.
add_subdirectory_ifdef(CONFIG_REMAPPR_DIAGNOSTICS diagnostics)

# Battery telemetry: state-of-charge curve + 4-byte codec (pure C,
# native_sim-tested) — P2. The devicetree-selected measurement backend (fuel
# gauge / ADC divider) is bench-gated; the curve + codec feed LIST_NODES + BAS.
add_subdirectory_ifdef(CONFIG_REMAPPR_BATTERY battery)

# Power levels: idle clock -> active / idle / sleep / off (pure C, native_sim-
# tested). The service that applies levels is subsys/remappr/power.
add_subdirectory_ifdef(CONFIG_REMAPPR_POWER_LEVELS power)
