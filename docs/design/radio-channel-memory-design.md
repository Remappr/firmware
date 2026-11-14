# Radio: remembered channels + manual-only channel change (design, 2026-10-23)

## Problem (measured)
A rebooted node re-links in 6-13 s. It keeps the dongle's hop map in RAM only, so after a
reboot it sweeps channels 0..100 holding each ~544 ms (one full hop cycle). The dongle's
map drifted (gen 216-255 in a day, automatic PER swaps) to lowest channel 15/24, so
15 x 0.544 = 8.2 s, 24 x 0.544 = 13 s. After LINKED the link is fine.

## Goals (user, 2026-10-23)
1. Nodes remember the channel map + the seed/pool list; scan those first after a reboot.
2. Any Remappr-firmware device may pair with the dongle (not one build pairing).
3. A channel change moves every connected device to the new channels together.
4. Channel changes happen only when the user triggers them; no automatic swaps.

## Design

### Node (no wire change)
- Persist per bond (settings key `remappr/radio/map`): last adopted map + map_gen, written
  only when a beacon brings a different map_gen (manual-only => rare writes).
- Persist a "known channels" set = union of every map ever adopted from this dongle
  (capped 32). Changes only ever pull channels from the dongle's pool, so this set
  converges on the pool without the dongle sending it.
- Node DT `remappr,radio-config` channel-seed (same binding the dongle uses; a node board
  overlay or a shared default) as the first-boot / never-linked list.
- Scan order while SEARCHING: remembered map -> known set -> seed -> rest of band 0..100.
  Each still holds one hop cycle. Expected: remembered map hit within ~0.5-1 s.
- Forget/unpair clears the stored map + known set with the bond.

### Dongle
- No automatic swaps: chanmap keeps PER stats (GET_LINK_STATS unchanged, the app shows
  them) but `remappr_chanmap_record` no longer swaps on its own.
- Persist the active map + pool order + map_gen (settings) so a dongle reboot keeps the
  map every node remembered.
- Manual change = new DONGLE verb (W1). Applied as single-slot swaps spaced a few hop
  cycles apart: a node that misses one beacon still shares 7/8 channels, hears the next
  beacon and adopts the new map (today's mechanism; no beacon format change). Nodes off
  at the time re-find it via known set / seed.

### Wire changes needing OK
- W1 DONGLE verb 0x0B CHANGE_CHANNELS. arg: u8 mode
  - 0 = replace the channels whose PER window is over the threshold (dongle picks from pool)
  - 1 = explicit: u8 count + count channel numbers (each must be in the pool/seed, 0..100)
  reply: u8 status, u8 new map_gen, u8 count, channels... (the plan it is rolling out).
  ERR_STATE while a previous roll-out is still in progress.
- No pairing / beacon / TBL_DONGLE change.

### Client + app
- client: `changeChannels(rpc, {mode})` + parse; link-stats already parsed.
- app: dongle Link panel shows per-channel PER (existing stats) + a "Change channels"
  button (confirm dialog: all connected devices move; devices that are off re-find the
  dongle when turned on).

## Tests
- lib unit: chanmap no auto-swap; manual plan staging; node scan order; persistence
  codec round-trip; forget clears.
- HW: node reset -> re-link time (expect < 1.5 s); trigger change with mouse + keyboard
  online -> both follow; change while mouse off -> mouse re-finds after power-on.
