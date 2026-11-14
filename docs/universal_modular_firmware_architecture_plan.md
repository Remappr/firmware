# Universal Modular Firmware Architecture Plan

## 0. Purpose

This document describes a modular firmware architecture for a configurable embedded device ecosystem.

The firmware is intended to support multiple product types from the same platform:

- keyboard nodes
- mouse nodes
- joystick/gamepad nodes
- audio interface nodes
- Bluetooth audio nodes
- wireless dongles
- low-latency continuous stream dongles
- radio coprocessors
- future sensors and control surfaces

The key idea is:

```text
same firmware platform
same module architecture
same config model
different runtime personalities
```

The project should start small, but the code should be structured so that each new device type can be added without rewriting the core architecture.

---

## 1. Core Philosophy

### Main Principle

```text
Start small.
Architect modular.
Do not activate unused complexity.
Do not hardcode assumptions that block future modules.
```

The firmware should be built around generic modules and runtime configuration.

A button should not inherently be a keyboard key.

A touchpad should not inherently be a mouse surface.

An encoder should not inherently be a volume knob.

An audio stream should not use the same scheduling assumptions as a keyboard event.

Instead:

```text
hardware module → generic event/stream → personality binding → output pipeline
```

Example:

```text
button_1 pressed
  → generic UI event
  → keyboard personality maps it to keypress
  → audio personality maps it to mute
  → joystick personality maps it to gamepad button
```

---

## 2. High-Level System Model

The firmware supports multiple runtime roles and personalities.

### Roles

A role describes the device's position in the system.

```text
NODE
DONGLE
RADIO_COPROCESSOR
BRIDGE
DEVKIT
```

### Personalities

A personality describes what the device behaves as.

```text
KEYBOARD_NODE
MOUSE_NODE
JOYSTICK_NODE
AUDIO_INTERFACE_NODE
BLUETOOTH_AUDIO_NODE
AUDIO_DONGLE
INPUT_DONGLE
HYBRID_DONGLE
CONTROL_SURFACE
MIDI_CONTROLLER
GENERIC_STREAM_NODE
```

### Example

```text
role: NODE
personality: AUDIO_INTERFACE_NODE
```

or:

```text
role: DONGLE
personality: AUDIO_DONGLE
```

or:

```text
role: NODE
personality: MOUSE_NODE
```

This separation prevents the architecture from becoming locked to product names too early.

---

## 3. Runtime Boot Flow

Every device follows the same boot flow.

```text
boot
 ↓
initialize minimal HAL
 ↓
load hardware capabilities
 ↓
load active config
 ↓
validate config against capabilities
 ↓
role manager selects role + personality
 ↓
enable required modules
 ↓
disable unrelated modules
 ↓
start real-time pipelines
 ↓
start slow/control services
```

### Important Rule

The firmware may contain many modules, but only the modules required by the active config should run.

```text
same firmware capabilities
config-defined runtime personality
strict module isolation
```

---

## 4. Capability Registry

Each board should declare what it physically supports.

Example capabilities:

```text
has_usb
has_usb_hid
has_usb_audio
has_radio_2g4
has_ble
has_audio_codec
has_i2s_tdm
has_mic_preamp
has_phantom_power
has_pixart_sensor
has_touchpad
has_imu
has_buttons
has_encoders
has_sliders
has_rgb
has_display
has_battery
has_flash_storage
```

The config system must validate that requested modules are compatible with the board.

Bad example:

```text
personality: AUDIO_INTERFACE_NODE
enabled module: hal/codec
board capability: no audio codec
```

This should fail validation and boot into safe mode.

---

## 5. Config-Defined Runtime Personality

A config declares what the device should become.

### Audio Interface Node Example

```text
config says: audio_interface_node

enable:
- devices/audio_endpoint
- analog_frontend/mic_preamp
- analog_frontend/phantom_power
- hal/codec
- hal/i2s_tdm
- processing/audio_dsp
- pipelines/continuous_stream
- pipelines/audio
- transports/usb/audio_class
- transports/radio_2g4/stream_mode
- ui/controls/buttons
- ui/controls/encoders
- ui/controls/sliders
- ui/feedback/rgb
- ui/feedback/display
- transports/vendor_control

disable:
- features/keyboard_behavior
- features/mouse_motion
- features/joystick_mapping
- output/hid_keyboard
- output/hid_mouse
- output/hid_gamepad unless explicitly needed
```

### Audio Dongle Example

```text
config says: audio_dongle

enable:
- devices/audio_dongle
- transports/radio_2g4/stream_mode
- pipelines/continuous_stream
- pipelines/audio
- transports/usb/audio_class
- services/clock_sync
- services/jitter_buffer
- services/packet_loss_concealment
- transports/vendor_control
- diagnostics/audio_stream_stats

disable:
- features/keyboard_behavior
- features/mouse_motion
- features/joystick_mapping
- output/hid_keyboard
- output/hid_mouse
- output/hid_gamepad
```

### Keyboard Node Example

```text
config says: keyboard_node

enable:
- devices/input_endpoint
- sensors/matrix
- ui/controls/buttons
- ui/controls/encoders if present
- ui/feedback/rgb if present
- features/keyboard_behavior
- pipelines/event_input
- output/hid_keyboard
- transports/usb/hid if wired
- transports/radio_2g4/event_mode if wireless
- transports/vendor_control

disable:
- processing/audio_dsp
- pipelines/continuous_stream
- transports/usb/audio_class
- services/jitter_buffer
```

### Mouse Node Example

```text
config says: mouse_node

enable:
- devices/input_endpoint
- sensors/pointer/pixart
- ui/controls/buttons
- ui/feedback/rgb if present
- features/mouse_motion
- pipelines/event_input
- output/hid_mouse
- transports/usb/hid if wired
- transports/radio_2g4/event_mode if wireless
- transports/vendor_control

disable:
- processing/audio_dsp
- pipelines/continuous_stream
- transports/usb/audio_class
- features/keyboard_behavior
```

### Joystick/Gamepad Node Example

```text
config says: joystick_node

enable:
- devices/input_endpoint
- sensors/touch/touchpad if present
- sensors/motion/imu if present
- sensors/analog/joystick_axis
- ui/controls/buttons
- ui/feedback/rgb if present
- features/joystick_mapping
- pipelines/event_input
- output/hid_gamepad
- transports/usb/hid if wired
- transports/radio_2g4/event_mode if wireless
- transports/vendor_control

disable:
- processing/audio_dsp
- pipelines/continuous_stream
- transports/usb/audio_class
- features/keyboard_behavior
- features/mouse_motion unless explicitly used
```

### Bluetooth Audio Node Example

```text
config says: bluetooth_audio_node

enable:
- devices/audio_endpoint
- hal/codec
- hal/i2s_tdm
- processing/audio_dsp if needed
- pipelines/audio
- transports/ble/audio
- ui/controls/buttons
- ui/controls/encoders
- ui/feedback/rgb
- transports/ble/control
- transports/vendor_control if USB config is available

disable:
- transports/radio_2g4/stream_mode unless hybrid mode is enabled
- transports/usb/audio_class unless wired audio mode is enabled
- features/keyboard_behavior
- features/mouse_motion
- features/joystick_mapping
```

---

## 6. Proposed Repository Structure

```text
firmware/
├─ CMakeLists.txt
├─ west.yml
├─ README.md
│
├─ apps/
│  └─ universal_runtime/
│     ├─ CMakeLists.txt
│     ├─ prj.conf
│     └─ src/main.c
│
├─ boards/
│  ├─ universal_dongle/
│  ├─ keyboard_node/
│  ├─ mouse_node/
│  ├─ joystick_node/
│  ├─ audio_interface_node/
│  ├─ audio_receiver_dongle/
│  └─ devkit/
│
├─ core/
│  ├─ boot/
│  ├─ role_manager/
│  ├─ module_manager/
│  ├─ capability_registry/
│  ├─ scheduler/
│  ├─ event_bus/
│  ├─ stream_bus/
│  ├─ memory/
│  ├─ time/
│  ├─ config/
│  ├─ storage/
│  ├─ diagnostics/
│  ├─ safety/
│  └─ security/
│
├─ hal/
│  ├─ gpio/
│  ├─ usb/
│  ├─ spi/
│  ├─ i2c/
│  ├─ uart/
│  ├─ i2s_tdm/
│  ├─ radio/
│  ├─ codec/
│  ├─ flash/
│  ├─ battery/
│  ├─ clock/
│  └─ power/
│
├─ sensors/
│  ├─ matrix/
│  ├─ pointer/
│  │  ├─ pixart_common/
│  │  ├─ paw3395/
│  │  ├─ pmw3360/
│  │  └─ trackball/
│  ├─ touch/
│  │  ├─ touchpad/
│  │  ├─ capacitive_strip/
│  │  └─ multitouch/
│  ├─ motion/
│  │  ├─ imu/
│  │  └─ gyro/
│  └─ analog/
│     ├─ joystick_axis/
│     ├─ potentiometer/
│     ├─ hall_effect/
│     └─ pressure/
│
├─ ui/
│  ├─ controls/
│  │  ├─ buttons/
│  │  ├─ encoders/
│  │  ├─ sliders/
│  │  ├─ touch_controls/
│  │  └─ footswitches/
│  ├─ feedback/
│  │  ├─ rgb/
│  │  ├─ leds/
│  │  ├─ display/
│  │  ├─ meters/
│  │  └─ haptics/
│  └─ bindings/
│     ├─ input_bindings/
│     └─ feedback_bindings/
│
├─ devices/
│  ├─ input_endpoint/
│  ├─ audio_endpoint/
│  ├─ dongle/
│  ├─ radio_coprocessor/
│  ├─ control_surface/
│  └─ generic_stream_endpoint/
│
├─ features/
│  ├─ keyboard_behavior/
│  │  ├─ layers/
│  │  ├─ combos/
│  │  ├─ macros/
│  │  ├─ tap_hold/
│  │  ├─ mod_tap/
│  │  └─ one_shot/
│  ├─ mouse_motion/
│  │  ├─ dpi/
│  │  ├─ smoothing/
│  │  ├─ acceleration/
│  │  └─ gestures/
│  ├─ joystick_mapping/
│  ├─ audio_controls/
│  ├─ audio_dsp/
│  │  ├─ gain/
│  │  ├─ gate/
│  │  ├─ eq/
│  │  ├─ compressor/
│  │  ├─ limiter/
│  │  ├─ mixer/
│  │  └─ router/
│  └─ midi_mapping/
│
├─ pipelines/
│  ├─ event_input/
│  ├─ continuous_stream/
│  ├─ audio/
│  │  ├─ capture/
│  │  ├─ playback/
│  │  ├─ monitor/
│  │  ├─ packetizer/
│  │  └─ depacketizer/
│  ├─ hid/
│  ├─ midi/
│  └─ control/
│
├─ output/
│  ├─ hid/
│  │  ├─ keyboard/
│  │  ├─ mouse/
│  │  ├─ gamepad/
│  │  ├─ consumer/
│  │  └─ system/
│  ├─ usb_audio/
│  ├─ midi/
│  └─ vendor/
│
├─ transports/
│  ├─ usb/
│  │  ├─ hid/
│  │  ├─ audio_class/
│  │  ├─ midi/
│  │  └─ vendor/
│  ├─ radio_2g4/
│  │  ├─ event_mode/
│  │  ├─ stream_mode/
│  │  ├─ pairing/
│  │  └─ encryption/
│  ├─ ble/
│  │  ├─ hid/
│  │  ├─ audio/
│  │  └─ control/
│  ├─ wired_bus/
│  └─ spi_radio/
│
├─ services/
│  ├─ config_service/
│  ├─ diagnostics_service/
│  ├─ update_service/
│  ├─ pairing_service/
│  ├─ clock_sync/
│  ├─ jitter_buffer/
│  ├─ packet_loss_concealment/
│  ├─ audio_service/
│  ├─ hid_service/
│  ├─ midi_service/
│  └─ wireless_service/
│
├─ protocol/
│  ├─ control/
│  ├─ radio_packets/
│  ├─ stream_packets/
│  ├─ event_packets/
│  ├─ config_packets/
│  └─ firmware_update/
│
├─ config/
│  ├─ schema/
│  ├─ binary/
│  ├─ validator/
│  ├─ defaults/
│  ├─ presets/
│  └─ compiler/
│
├─ diagnostics/
│  ├─ latency/
│  ├─ packet_trace/
│  ├─ audio_stream_stats/
│  ├─ rf_stats/
│  ├─ usb_stats/
│  ├─ health/
│  └─ logging/
│
├─ tools/
│  ├─ config_compiler/
│  ├─ config_validator/
│  ├─ packet_sniffer/
│  ├─ audio_stream_tester/
│  ├─ hid_report_inspector/
│  ├─ firmware_packer/
│  └─ simulators/
│
└─ tests/
   ├─ unit/
   ├─ integration/
   ├─ hardware/
   ├─ audio/
   ├─ radio/
   └─ config/
```

> **2026-11:** `config/schema/` and `tools/config_compiler/` are not part of the
> firmware tree. The config schema and compiler live in `remapprClientFirmware`.

---

## 7. Module Contract

Every module should implement a predictable interface.

Example conceptual interface:

```c
typedef struct {
    const char *name;

    int (*init)(void);
    int (*start)(void);
    int (*stop)(void);

    int (*apply_config)(const void *config);
    int (*get_capabilities)(void *out_caps);

    int (*process)(void);
} module_api_t;
```

Not every module needs to do heavy processing.

Examples:

```text
button module:
- init GPIO
- emit button events

audio codec module:
- configure codec registers
- start I2S/TDM DMA

radio stream module:
- reserve RF slots
- send/receive stream packets

RGB module:
- consume feedback events
- update LEDs outside critical audio path
```

---

## 8. Event, Stream, and Control Pipelines

The firmware should not treat all data the same.

### Event Pipeline

Used for:

```text
keyboard
mouse buttons
mouse motion
joystick buttons
touch gestures
encoders
sliders
UI controls
```

Properties:

```text
bursty
small packets
sequence numbers
low latency
usually no continuous bandwidth reservation
```

### Continuous Stream Pipeline

Used for:

```text
audio
future high-rate sensors
continuous low-latency data
```

Properties:

```text
fixed-size blocks
reserved bandwidth
timestamps
sample counters
jitter buffer
clock sync
packet loss handling
```

### Control Pipeline

Used for:

```text
configuration
diagnostics
firmware update
pairing
device info
debug streams
```

Properties:

```text
reliable
acknowledged
can be slower
must not block fast paths
```

---

## 9. Audio Architecture

### Audio Interface Node

```text
Mic / Instrument / Line Input
  ↓
analog frontend
  ↓
ADC / codec
  ↓
audio DSP
  ↓
routing engine
  ├─ local DAC/headphone monitor
  ├─ USB Audio wired mode
  └─ wireless continuous stream
```

### Wireless Audio Dongle

```text
2.4 GHz continuous stream RX
  ↓
depacketizer
  ↓
jitter buffer
  ↓
clock drift correction / ASRC if needed
  ↓
USB Audio Class
  ↓
PC / DAW
```

### Full-Duplex Audio

For interface-to-PC and PC-to-interface:

```text
Audio Interface Node
  ADC/DSP → wireless stream TX → dongle → USB Audio IN to PC
  DAC     ← wireless stream RX ← dongle ← USB Audio OUT from PC
```

### Audio Fast Path Rules

```text
- no malloc/free
- no JSON parsing
- no printf/log formatting
- no blocking locks
- no firmware update work
- no config validation
- no radio pairing handshake
- no dynamic graph rebuild
```

---

## 10. Wireless Architecture

The firmware should support at least two radio scheduling models.

### Event Mode

Used for keyboard, mouse, joystick, and UI events.

```text
small packets
bursty traffic
low latency
no continuous slot reservation
```

### Stream Mode

Used for audio and other continuous low-latency data.

```text
fixed time slots
reserved airtime
sequence counters
timestamps
optional FEC
packet loss concealment
low-priority control slots
```

### Control Over Wireless

Control/config packets must use low-priority slots.

```text
audio stream priority > event priority > control > diagnostics > update
```

---

## 11. USB Personality System

USB descriptors are part of the active personality.

Examples:

```text
input_dongle:
- composite HID keyboard
- HID mouse
- HID gamepad
- vendor interface

audio_dongle:
- USB Audio Class 2.0
- vendor interface

hybrid_dongle:
- USB Audio Class 2.0
- HID keyboard/mouse/gamepad
- MIDI optional
- vendor interface

audio_interface_node wired mode:
- USB Audio Class 2.0
- MIDI optional
- vendor interface
```

### Important Rule

Changing USB class/personality may require USB re-enumeration.

Config changes affecting USB descriptors should require:

```text
save config
reboot or USB re-enumerate
activate new USB personality
```

---

## 12. UI and Sensor Abstraction

UI and sensors are shared subsystems, not owned by one device type.

### UI Controls

```text
buttons
encoders
sliders
touch controls
footswitches
```

### UI Feedback

```text
RGB
LEDs
displays
meters
haptics
```

### Sensors

```text
keyboard matrix
PixArt pointer sensor
touchpad
IMU/gyro
analog axis
potentiometer
hall effect sensor
pressure sensor
```

### Personality Bindings

Same hardware, different meaning:

```text
audio interface:
encoder → gain / headphone volume
button → mute / phantom power / pad
slider → monitor mix
RGB → level meter / clipping / wireless status
display → sample rate / gain / status

keyboard:
button/matrix → keypress
encoder → volume / scroll / layer
touchpad → pointer / gestures / layer control
RGB → layer/profile/status

mouse:
PixArt sensor → pointer movement
button → mouse button / DPI / profile
RGB → DPI / battery / profile

joystick:
touchpad → gamepad touchpad
IMU → motion control
analog axis → joystick axis
button → gamepad button
RGB → mode/status
```

---

## 13. Semantic Binding Layer

Avoid direct hardware-to-output coupling.

Bad:

```text
button_1 → send HID key A
```

Better:

```text
button_1 → action.mute_input_1
button_1 → action.keyboard_key_A
button_1 → action.gamepad_cross
```

Then the active personality maps actions to outputs.

Example:

```json
{
  "ui_bindings": {
    "encoder_1": "audio.input_1.gain",
    "encoder_2": "audio.headphone.volume",
    "button_1": "audio.input_1.mute",
    "button_2": "audio.input_1.phantom_48v.toggle",
    "slider_1": "audio.monitor.mix",
    "rgb_ring_1": "audio.input_1.level_meter",
    "display_1": "audio.status_screen"
  }
}
```

---

## 14. Configuration System

### User-Facing Format

Use JSON, YAML, or another readable format for app import/export.

### Firmware Runtime Format

Use compact validated binary configuration.

```text
user config
  ↓ app/compiler
validated binary config
  ↓ device flash
runtime table lookup
```

Do not parse user-facing JSON in the real-time path.

### Config Slots

```text
factory_config
safe_config
active_config
staged_config
backup_config
```

### Config Update Flow

```text
receive staged config
validate
check hardware capabilities
check resource budget
commit
activate
save backup
rollback if activation fails
```

---

## 15. Resource Budget Validation

Before activating config, validate:

```text
CPU budget
RAM usage
DMA channels
RF airtime
USB bandwidth
audio buffer memory
power budget
battery mode compatibility
codec capabilities
sample rate compatibility
USB descriptor compatibility
```

Example failure:

```text
48 kHz 24-bit 2x2 full-duplex audio
+ high-rate mouse stream
+ RGB animations
+ BLE control
+ small MCU RAM
```

The validator should reject or downgrade the config.

---

## 16. Priority Classes

Define explicit priority classes.

```text
priority_0: safety / emergency
priority_1: continuous audio stream
priority_2: pointer motion / high-rate event input
priority_3: keyboard / joystick events
priority_4: UI feedback / RGB / display refresh
priority_5: control / config / diagnostics
priority_6: firmware update
```

The scheduler should prevent lower-priority work from blocking higher-priority pipelines.

---

## 17. Clock and Time Synchronization

This is essential for wireless audio and useful for distributed input.

### Audio Clock Domains

```text
interface ADC clock
dongle USB clock
PC audio clock
radio packet timing
```

These clocks will drift.

The architecture should support:

```text
timestamps
sample counters
jitter buffers
clock drift estimation
adaptive USB feedback
ASRC if required
packet loss concealment
latency statistics
```

### Input Clock Sync

For keyboard/mouse/joystick modules:

```text
timestamp events
preserve ordering
estimate node clock offsets if distributed
do not wait for perfect sync
```

---

## 18. Radio Coprocessor Model

A radio coprocessor should remain communication-focused.

It may handle:

```text
pairing
encryption
session keys
radio scheduling
packet counters
link health
RSSI
event packet TX/RX
stream packet TX/RX
```

It should not handle:

```text
keyboard behavior
mouse acceleration
joystick mapping
audio DSP
gain staging
mixing
USB audio routing
configuration ownership
```

For audio, the radio coprocessor may need stream-level awareness:

```text
this packet belongs to a continuous stream
this stream has reserved slots
this stream has priority over control traffic
```

But it should not process audio samples.

---

## 19. Security

Wireless communication should use session-based encryption.

Rules:

```text
pairing can be slow
normal packets must be fast
no handshake during real-time streaming
precompute session keys
use packet counters/nonces
protect against replay
authenticate control/config writes
sign firmware updates
```

Audio stream encryption must not add unpredictable latency.

---

## 20. Diagnostics

Build diagnostics early.

### Core Diagnostics

```text
boot reason
active personality
enabled modules
config version
capabilities
resource usage
stack usage
heap usage if any
watchdog reason
```

### Event Diagnostics

```text
event latency
dropped events
packet loss
input rate
HID report rate
```

### Audio Diagnostics

```text
sample rate
block size
stream latency
jitter buffer level
underruns
overruns
packet loss
clock drift estimate
ASRC correction amount
USB feedback rate
```

### Radio Diagnostics

```text
RSSI
packet loss
retry count
FEC correction count
airtime usage
link state
paired devices
```

---

## 21. Safe Mode and Recovery

Because config controls runtime personality, bad config must not brick the device.

Add:

```text
safe boot button
factory config
safe config
config rollback
USB recovery personality
watchdog fallback
boot counter fallback
firmware rollback
signed firmware images
```

Safe mode should expose:

```text
USB vendor/config interface
device info
config reset
firmware update
diagnostics
```

---

## 22. Development Phases

### Phase 0 — Foundation

```text
- boot
- logging
- basic HAL
- module manager skeleton
- capability registry skeleton
- config loader skeleton
- safe config
```

### Phase 1 — First Simple Personality

```text
- role: NODE
- personality: KEYBOARD_NODE or simple input node
- buttons/matrix input
- USB HID output
- vendor control: GET_DEVICE_INFO
```

### Phase 2 — Config-Driven Module Enable

```text
- enable/disable modules from config
- validate capabilities
- staged/active config
- basic diagnostics
```

### Phase 3 — Generic UI Layer

```text
- buttons
- encoders
- sliders
- RGB
- semantic bindings
```

### Phase 4 — Mouse/Input Sensors

```text
- PixArt sensor
- motion pipeline
- mouse HID
- touchpad input abstraction
```

### Phase 5 — Universal Input Dongle

```text
- 2.4 GHz event mode
- input receiver
- composite USB HID
- keyboard + mouse + joystick support
```

### Phase 6 — Wired Audio Interface

```text
- codec/I2S/TDM
- audio blocks
- direct monitor
- USB Audio Class
- basic DSP
```

### Phase 7 — Wireless Audio Stream

```text
- continuous stream packet format
- audio packetizer/depacketizer
- jitter buffer
- clock drift correction
- audio dongle as USB Audio device
```

### Phase 8 — Full-Duplex Wireless Audio

```text
- interface to dongle capture stream
- dongle to interface playback stream
- latency tuning
- packet loss concealment
```

### Phase 9 — Bluetooth Audio Node

```text
- BLE audio profile support if hardware/software stack allows
- phone pairing
- audio controls
- compatibility mode
```

### Phase 10 — Hybrid Devices

```text
- audio + HID
- audio interface with buttons/encoders/RGB
- keyboard with touchpad
- joystick with touchpad/IMU
- control surface / MIDI mode
```

---

## 23. Critical Design Rules

```text
1. Same platform, config-defined runtime personality.

2. Start small, but keep module boundaries clean.

3. Hardware modules are generic.

4. Device personality assigns meaning.

5. Event, stream, and control pipelines are separate.

6. Audio is continuous and must reserve timing/bandwidth.

7. Keyboard/mouse/joystick are event-oriented.

8. Control/config/diagnostics must never block real-time paths.

9. USB descriptors are personality-dependent and may require re-enumeration.

10. Wireless audio needs jitter buffer, clock sync, and packet loss strategy.

11. Config must be validated against board capabilities.

12. Bad config must fall back to safe mode.

13. Radio coprocessor is communication-focused, not behavior/DSP-focused.

14. Build diagnostics early.

15. Avoid hardcoding product assumptions into generic modules.
```

---

## 24. Minimal First Implementation Recommendation

The first version should not attempt to implement all personalities.

A good first implementation:

```text
role: NODE
personality: SIMPLE_INPUT_NODE

features:
- board boots
- config loads
- capability registry works
- module manager enables modules
- button input works
- USB HID keyboard output works
- vendor control returns device info
- safe mode works
```

But the code should already be shaped like:

```text
button event
  → event bus
  → semantic binding
  → personality action
  → output pipeline
```

Not:

```text
button event
  → hardcoded keyboard key
```

This keeps the first milestone small while preserving the architecture for future audio, wireless, mouse, joystick, and Bluetooth devices.
