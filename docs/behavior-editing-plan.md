# Fix behavior editing on every input node — firmware 0.1.1

**Plan v3 · 2026-12-15 · implementation pending.** The entire plan is a
`fix` for the 0.1.0 configuration path. The next firmware release is **v0.1.1**.
The plan revision and wire schema versions are independent of the release.
The revised mouse and joystick default supersedes v1 Q4.

**Defect.** A device can accept configuration that the app cannot subsequently
discover, create, edit or reliably save. Empty collections disappear. Some
editors assume fixed slots or guessed capacities. Mouse and joystick buttons
bypass the behavior engine. The repair is complete when the same supported
configuration survives creation, editing, commit, reboot and a fresh client
on every applicable node.

A user can select any behavior for any input node that can execute it. A user
can create, inspect, edit and delete configurations for the behaviors in the
installed image, even when the starting configuration is empty. A saved entry
can remain unbound and still be there after reconnecting from another computer.

## Decisions and boundaries

- **Build time** selects engine code, outputs, storage budgets and optional
  services. Keep R1 parked, including app-driven rebuild and update. Reuse
  Kconfig selection and the generated behavior catalog. Adding an entry never
  requires compiling code if the necessary features are already built.
- **Runtime** edits bindings, reusable definitions, rules and settings on the
  selected node. The same editors serve keyboards, mice, joysticks and future
  input nodes. Device type affects suggested defaults and input presentation.
  It never acts as a behavior allowlist.
- **User choice** includes an explicit All supported preset. Show every option,
  its prerequisites and the cost of the selected build. Let users choose the
  trade-offs. Never silently remove selections or shrink tables to make a build
  fit. A build must still link, fit its partitions and pass runtime bounds.
- **Compatibility** keeps existing saved mappings, direct button actions (Q3),
  fixed-slot adapters and older images usable. New presets apply to fresh builds.
  Joystick axes as engine inputs stay parked (Q5). Preserve analog reporting.
- **Deletion** keeps Q1 for editable configurations. Preview effects, remove the
  entry and clear its uses in one operation. Handle unavailable or concealed
  data explicitly as described below.

## Architecture decision

Keep one editable document per node in the client and one validated binary
configuration per node on the device. Perform CRUD locally. Compile and commit
the entire draft as one transaction. A single deletion can change several
tables, so separate device CRUD commands would require cross-table transactions
and leave more failure modes on a small MCU. The existing blob already carries
the result. Add wire operations only for facts the client cannot infer or data
it cannot safely reconstruct.

### Ownership

| Owner | Owns | Contract with the next layer |
|---|---|---|
| [Behavior generator](../tools/behaviors/gen_behaviors.py) and manifests | Frozen behavior IDs, aliases, parameter types, dependencies and recommended defaults | Generate a versioned catalog for the client and compact firmware metadata from the same input. A companion schema describes rule tables and resources without inventing behavior IDs for them. |
| Node integration | Board geometry, actual output handlers, static pools and the current transport | Supply a read-only description of this node to discovery and validation. Derive capacities from the same arrays and engine constants used on apply. |
| Shared behavior runtime | Engine instance, keymap decoding, input ownership, deadlines, quiesce and reactivation | One implementation instantiated per engine-enabled node. Node adapters supply physical edges, native fallback and resolved output callbacks. |
| [Device config](../subsys/remappr/device_config/device_config.c) and [config store](../lib/config_store/config_store.c) | Admission, staging, validation, activation and recovery | Keep the current single writer and two flash slots. No editor or behavior handler writes flash directly. |
| Client adapter | Discovery, legacy negotiation and mapping between wire records and canonical IDs | Return a complete snapshot or an explicit partial/error state. Keep target identity and original bytes with the decoded document. |
| Client document and compiler | All pending edits, references, validation, resource usage and final bytes | One edit path for sheet, picker, layers and imports. Return diagnostics with entity ID, field, reason and required/available amounts. |
| App | Display, intent, confirmation and undo | Render the adapter's allowed operations. Never calculate table offsets, rewrite references or maintain a second editable copy. |

Keep pure engine code in [lib/behavior](../lib/behavior/) and binary codecs in
[lib/config_blob](../lib/config_blob/). Extract reusable node glue incrementally
from [kb_config.c](../app/remappr/src/node/keyboard/kb_config.c). Retain the
existing device descriptor, config consumers and control callbacks. Keep matrix
timing, sensor motion, axis sampling and transport-specific reports in node
adapters. Use static storage and existing build gates. Avoid a second runtime
registry, heap allocation per binding or a schema interpreter on the MCU.

### One edit path

1. **Open.** Read target identity and active revision, discover capabilities,
   read the blob and verify the revision again. Retry a changed snapshot.
   Separate installed capabilities from transient route availability. Losing
   a route must never erase a saved binding.
2. **Plan.** Resolve a typed intent such as delete macro M against the current
   draft. Return a proposed document, affected locations and diagnostics.
   Bind the preview to the draft revision. Recompute it if another edit lands.
3. **Apply locally.** Confirm the exact preview, replace the draft in one step
   and record its inverse for undo. Derive counts and references from the
   document. A duplicate gets a fresh ID. Editing a shared definition affects
   all uses and the UI offers a copy for editing only one use.
4. **Compile.** Validate the graph, allocate indices deterministically, lower
   records, measure resources and encode once. Use that same result for the
   preview and push whenever draft and target revisions still match. Errors
   keep the draft editable. No silent clipping, placeholder records or partial
   saves. A no-op save sends nothing.
5. **Commit.** Serialize writers per target. Check the expected active revision
   at admission and again before activation. A newer candidate version alone
   cannot establish that its source is current. Coordinate control pushes and
   cluster adoption through the same staging owner. Revalidate on the device.
6. **Reconcile.** Read back the committed revision and compare against the
   intended document. Clear pending edits only on confirmed success. On a
   lost reply, query the active revision and compare content before retrying.
   On conflict retain the draft and show changes against the new base.

**Example regression.** Create macros A, B and C. Bind C to a button, call B
from A and assign B to a combo output. Delete B. Preview the removed call and
cleared combo output. C retains its ID and binding even though its wire index
shifts. Undo restores every use. After a confirmed save, boot and fresh read,
A and C remain editable and the button still plays C. Run this with the same
document on keyboard, mouse and joystick adapters.

### Patch compatibility

- Preserve 0.1.0 behavior IDs, table meanings, commands, config framing and
  factory input semantics. Keep the existing encoding for documents it can
  fully represent. Negotiate extensions by advertised capability and table
  version, never by comparing release strings.
- **New client, old device.** Exercise the original read/write path for
  representable edits. If an edit needs unavailable storage, show precisely
  what cannot survive and keep the draft. Never report success for a lost
  definition.
- **Old client, new device.** Retain legacy saves for legacy documents. Once
  a document contains data an old writer could silently discard, reject an
  unnegotiated whole-config replacement at the device and explain how to
  recover. Require explicit negotiated deletion of protected extensions.
  Test with an actual 0.1.0 writer fixture.
- **Upgrade and rollback.** Do not rewrite stored blobs merely on boot.
  Preserve a known-good 0.1.0 backup before first use of incompatible data.
  Test downgrade with that backup separately from failed-commit rollback.
  A redacted readback cannot serve as a complete backup. Use an existing
  trusted source document or a device-managed recovery copy that preserves
  private data. Two rotating slots do not constitute a permanent backup.

## 1. Defaults and routing for mouse and joystick

[Logitech's G502 documentation](https://support.logi.com/hc/en-us/articles/360023259174-Choose-between-G502-gaming-mouse-on-board-memory-and-automatic-detection)
describes onboard button assignments and DPI settings. The
[Thrustmaster T.16000M manual](https://ts.thrustmaster.com/download/accessories/Manuals/T16000M/T16000M-User_manual.pdf)
documents buttons, hat and axes. Neither establishes tap-hold as an industry
default. Offer it as a Remappr editing feature. Out of the box, ordinary presses
must still behave immediately.

| Build preset | Mouse and joystick policy |
|---|---|
| Standard (new default) | Native controls, button remapping, block/pass, basic layer controls, key and modifier bindings, media keys, tap-hold and stored macros. Include the output routes they need. Start with empty macro and rule lists and no timed bindings. |
| Minimal | Existing native controls and direct actions, engine off. Preserve a minimal build for constrained boards and regression comparisons. |
| Custom | Start from any preset. Select individual behaviors, rule tables, outputs and capacities. Explain dependencies before enabling them. |
| All supported | Select all implementable behaviors and rule tables for the board and intended transport, including optional output dependencies. List any unavailable operation with its concrete reason. Report a fit failure with costs and possible reductions. |

Keep existing keyboard defaults. Define Standard explicitly in the build
configuration. Current `recommended_for` values alone omit mouse/joystick
tap-hold and some key actions. Audit generated defaults and independently
enabled features such as combos, recording slots and conditionals. Avoid
allocating unrelated pools just because one family member is selected.
Publish a board-specific Standard budget after measurements. If a board cannot
meet Standard, document the exception and expose its actual preset and limits.

### Button contract

1. Preserve existing button numbering, mouse button map, wheel, motion, DPI,
   joystick buttons, hat and axes. No engine work on the motion/axis hot path
   unless a selected feature consumes it. Use a button-position map with a
   clear distinction between native fallback and intentionally disabled.
2. A valid direct action wins, including explicit disable. Otherwise an
   engine-mapped button participates in layer resolution, combos and timers.
   A transparent binding falls through layers to native behavior at the base.
   A block consumes the press. An untouched button retains native mapping.
   Show shadowed engine bindings and offer an explicit switch to engine mode.
   Keep current fallback for unsupported legacy direct actions.
3. For combos involving otherwise native buttons, route those participants
   through the engine and replay native events exactly once on a miss. Warn
   about added delay only for affected buttons. Exclude direct-action buttons
   from engine chords and flag conflicts before save. Define a native output
   for replay rather than feeding synthetic input back into the engine.
4. Save the owner and resolved output on press. Release through that owner
   across layer/profile changes. Merge native and synthetic holds on the same
   output so one release cannot cancel another. On disconnect, config swap or
   reset, cancel timers, release held outputs and reconcile physical state.
5. Wire real local HID or forwarded outputs, including host descriptors and
   coordinator support. Verify keyboard, consumer, system control, pointer,
   joystick and device actions per operation. The current mouse direct-action
   router handles only a subset. Test live connection changes separately from
   what a build can support. Never advertise a route based on a Kconfig default
   alone.

## 2. Discovery and editor capabilities

Generate the app catalog from [behavior manifests](../behaviors/README.md)
using frozen IDs, parameters, aliases, requirements and recommendations.
Extend the schema with editor kind, operation constraints and required services
where needed. Ship descriptions in the app so optional firmware names can stay
off. Treat the [generated reference](../behaviors/REFERENCE.md) as the inventory.
Add a coverage test for every manifest and every independent rule table.

Build one capability snapshot per target node, firmware build, configuration
revision and output route. Refresh after reconnect, flash, target/route change
or external commit. Keep a draft attached to its original target. On a
revision mismatch, reload or rebase with conflict review before writing.

| Question | Authority and app behavior |
|---|---|
| What could I build? | Catalog plus board and transport prerequisites. List unavailable choices with reasons. Recommendations affect sorting and defaults only. |
| What is installed? | Page through `GET_BEHAVIORS` and check BUILT, USED and MISSING separately. A used but absent ID stays visible for repair. Missing names are valid. A family bit alone cannot distinguish leader from tap-dance. |
| Can this operation run? | Check required output, concrete operation, service and parameter range. Validate nested outputs too. An alias resolves to its target and fixed parameters. A generic peripheral handler alone cannot promise joystick, haptic or MIDI support. |
| Which rules exist? | Discover table support separately. Combos, conditional layers and key overrides can exist without a corresponding bindable behavior ID. |
| Can I edit it here? | Combine adapter operations (read, create, update, delete, bind, reset), schema support, write access and current connection. Keep existing unsupported content inspectable. |
| Will this edit fit? | Compile the draft against the target limits in §3. Full tables still allow edits, deletes and reuse. |

Reuse `GET_LIMITS`, `GET_KEYMAP_BOUNDS` and `GET_BEHAVIORS`. Expose the
existing KEYBOARD keymap operations on every engine-capable input node,
including forwarded targets. This namespace is currently gated by keymap
callbacks. Register handlers, advertise verbs, update namespace versioning and
test discovery on each node. Add a paged operation-support query where existing
output flags cannot distinguish subcommands. Freeze operation IDs and return
availability, missing dependencies and applicable argument bounds.

Show the sheet when at least one collection is supported or existing content
needs inspection. Show an empty editor with New when creation is supported.
Keep singleton settings in their relevant editor. For QMK/Vial, preserve fixed
slots, including zero-slot devices. Never infer support from a missing family
flag or a count of zero. For legacy Remappr images, distinguish unknown from
absent, use known adapter support and existing validation, and label unknown
limits. A failed discovery request is retryable, never an empty catalog.

## 3. Limits, usage and diagnostics

Keep Q2's paged KEYBOARD command, provisionally `GET_TABLE_LIMITS`. One table
can have several limits. Key each record by **table ID and resource ID**.
Reserve a global scope for constraints spanning tables. Keep resource IDs
stable and units explicit. Do not assign a verb number until the protocol PR.

- Proposed v1 request carries a start cursor. Reply carries schema version,
  total records, start, count and length-delimited records in stable order.
  Use little-endian u16 cursors/counts and u32 maxima. Each record identifies
  scope/table, resource, unit, constraint kind and maximum. Fit the smallest
  supported response budget. Require forward progress and reject duplicate,
  truncated or inconsistent pages. Skip unknown optional records by length.
- List every supported table with a primary capacity, followed by its other
  limits. Zero is a real limit. Only a complete, understood listing proves
  absence. Older firmware returning unsupported means limits unknown.
- Derive effective maxima from actual decoder arrays, engine bounds, board
  geometry and wire widths. Share constants with validation. For example,
  conditionals use a 32-bit active mask, and the behavior pool may be enlarged
  for built-in cells. Report the usable minimum across all constraints.
- Keep byte capacity and geometry in their existing authoritative queries.
  Report static maxima from firmware. Compute current and proposed usage from
  compiled records, including deduplication, expansion, metadata and framing.
  Use the same byte accounting as the push path, including any required
  alignment. Runtime queue occupancy and build RAM are separate metrics.

| Resource | Required accounting |
|---|---|
| Keymap | Positions, layers, cells, behavior records, shared SUBS, names and unbound definitions |
| Tap-hold and composites | Trigger positions, per-list lengths, sub-record count, nesting depth and valid field ranges |
| Macros | Stored definitions, total steps, per-macro length, supported step types, call depth and recursion. Report runtime recording slots and steps separately. |
| Combos | Compiled records, total positions, keys per chord, layer expansion and valid positions |
| Leaders | Records, total usages and maximum sequence length |
| Conditionals | Rules, total if-layer references, per-rule inputs and layer stack constraints |
| Overrides and dictionaries | Override records, autocorrect entries, encoded text/storage limits and configurable alternate pairs |
| Other inputs | Direct actions, encoder and slider bindings, local and forwarded input geometry |
| Whole config | Final bytes, table format versions and any applicable framing limits |

Extend the existing client compiler's `checkPools` and diagnostics into one
usage report shared by editors, export and commit. A three-button combo on four
explicit layers currently consumes four records and twelve positions. Show
“1 combo · 4/32 records · 12/128 positions” when those are the reported limits.
For variable-cost edits, allow drafting and explain the first failing change,
for example “Needs 3 more position slots, 2 available”. Disable New only when
no valid addition fits. Allow changes that free space. Block destructive
truncation and validate again on the device before activation.

## 4. Editing coverage and firmware audit

CRUD applies to saved objects. A simple parameterless behavior is configured
by creating, reading, changing or clearing its binding. A reusable definition
has its own lifecycle, independent of how many bindings use it. A singleton
setting has read, update and reset. Keep transient engine state separate.

| Area | Work and acceptance criteria |
|---|---|
| Keys, layers, locks, sticky keys, repeat, pointer, media, lighting, system, output, peripheral and Unicode | Use the shared binding picker and typed parameter editor. Validate commands individually, including aliases. Preserve optional fields. Check output metadata against handlers, especially `layermod` which emits modifiers. |
| Tap-hold | Reuse existing hold-tap edits. Expose supported timing, flavor, trigger positions and defaults. Current POSHOLD addresses top-level behavior records. Reject nested positional lists before save until the format can represent them losslessly. |
| Tap-dance (`multitap`) and mod-morph (`modswap`) | Named definitions with ordered children, timing or modifier matching and suppression. Preserve shared definitions, ordering and nested references. Reuse existing mod-morph staging. |
| Stored macros | Named definitions, steps, calls, timing and privacy. Enforce depth, cycle and supported-step checks. Keep private bodies write-only. |
| Record/play macro | Bind a runtime slot, show actual slot limits and lifetime. These slots are independent of stored macro indices. Expose slot management only when the device implements it. |
| Combos and key overrides | Full rule editors with layer scope, trigger, output, timing/modifier fields as applicable. Preserve rule order and flag conflicts. |
| Leaders | Separate the leader key's capture window from sequence CRUD. Validate usages, duplicate sequences and output references. |
| Conditional layers | Reuse `setConditionalLayers`. Edit a nonempty set of required layers and a resulting layer. Validate references, flag self-dependencies and cycles, test chained activation and release. Preview affected rules on layer deletion. |
| Autocorrect and Caps Word | Reuse dictionary edits and existing idle timeout. Autocorrect control and dictionary availability are separate. Caps Word continuation keys are hardcoded in `behavior.c`. Custom continuation sets would require a new optional table and are a follow-up. |
| Alt-repeat | Today `altrepeat_of` has five fixed symmetric pairs. Add an optional versioned pair table, decoder, validator, lookup, reporting and editor. Absent table restores legacy defaults, present empty table means no pairs. Reject ambiguous duplicates and self-pairs. Keep modifier handling and no-match behavior. Gate storage on configurable alt-repeat. |
| Independent settings | Reuse supported tapping term, sticky release, macro timing and Unicode mode controls. Distinguish persisted defaults from temporary overrides. |

Do not promise a generic “tap for any action, hold for any action” editor on
the strength of existing mod-tap and layer-tap. They have specific output
fields. A native mouse click on tap and a macro on hold would need a separate
composite design and capability. Keep that extension separate from Standard.

## 5. References, persistence and safe deletion

1. Use one canonical draft per node. Reuse existing string IDs for definitions
   and layers. Convert index-keyed staged edits to ID-based operations before
   supporting structural changes. Resolve compact wire indices only at compile
   time. Never use a display name as identity.
2. Prove create → save **without binding** → reconnect → bind for every
   reusable kind. The current compiler lowers some definitions only on first
   reference. Emit unbound roots and their children too. Verify the decoder can
   reconstruct identity, names, order and distinct but equal definitions.
   Where existing records cannot express that, add a versioned definition
   directory with stable ID, kind, order and record reference. Count its bytes
   and test compatibility. Never require dummy key bindings or a local cache.
3. Use one typed reference traversal for usage search, preview, duplication,
   deletion, validation and serialization. Cover keymap cells, macro calls,
   nested children, combo and leader outputs, encoder directions/presses,
   slider steps, layer references, position lists and names. Inspect action
   bindings by kind. Never renumber unrelated numeric values such as HID
   usages, direct button codes or recording slots.
4. Preview every affected location, including indirect uses and pending edits.
   Clear behavior uses to explicit no-op (`&block` in the current catalog),
   remove calls, preserve composite slots, and remove any dependent rule that
   has no valid representation after deletion. List such removals separately.
   Never substitute transparent/native fallback for intentional disable.
   Apply atomically with undo. Deleting a binding alone keeps its definition.
5. Read back the committed revision into a fresh client. Compare semantic
   equality of untouched known data and byte equality of untouched opaque
   payloads. Retain unknown fields, versions and tables where safe. If an
   unknown format might contain references being rewritten, require a compatible
   writer before commit. No silent loss, including on an unrelated edit.

### Private data and whole-config writes

Firmware redacts private macro bodies and cluster keys on read. Replaying those
bytes would lose data. A hidden macro may itself call a macro being deleted.
A client-only reference scan cannot guarantee Q1 in that case.

Add an authenticated device-side preserve operation tied to the source config
revision. Prototype it before finalizing wire fields. Use typed references to
existing private records, never arbitrary flash offsets. Stream the final
content into the inactive slot in write order. Resolve protected data from the
active slot, calculate the final framing and CRC on-device before writing the
header where required, and budget a bounded extra pass for this work. Do not
patch already programmed flash or allocate a second full blob. Carry forward
untouched secrets on-device, remap private calls with
the same old-to-new index map and validate the final merged blob before atomic
commit. Return a privacy-safe impact summary for confirmation without exposing
hidden steps. Reject stale maps and conflicting edits. Test power loss and
rollback. Until supported, keep existing protective write checks and explain
when a complete trusted source config is needed. Never copy redacted zeros into
a replacement config or claim full deletion support on such legacy images.

### Activation and recovery

The store's scratch buffer also holds live data, and the keyboard decoder
rewrites its pools in place. Serialize validation and activation with engine
processing. Restore the active scratch contents on rejected validation. Check
bounds and references without mutating live decode pools. Quiesce before
replacing their contents, then apply on the node loop. Retain the existing
defaults → revert → reapply path if activation fails. Exercise power loss
before and after the commit marker and boot recovery from a marked blob that
fails semantic decode. Never acknowledge a failed apply as a successful edit.

## 6. Delivery and verification

### Release contract

All implementation stages below belong to **fix 0.1.1**. Use
`fix(behavior): …`, `fix(config): …` or the appropriate fix scope for
implementation commits and squash titles across the affected repositories.
Keep standalone documentation commits under `docs`. Avoid `feat`, breaking
markers and unrelated changes in this patch batch. If a design would require
breaking 0.1.0, revise the design before merging.

Follow [RELEASING.md](../RELEASING.md) for the active firmware release flow.
When enabled, integrate fixes through `dev` and release via `dev` → `main`.
With automation off, follow the documented direct-to-main and local release
path. Client and app retain the existing `feat/remappr-firmware-improvements`
integration branch and then merge into `design/review-fixes`. The branch name
does not determine the release type.

Check the complete commit range since `v0.1.0` and verify the proposed release
is exactly `0.1.1` before publication. Keep the release manifest and firmware
version at their released baseline until the release step. Verify the tag,
VERSION, changelog, hardware size and symbol gates agree. Record tested client
and app revisions alongside the firmware candidate.

### Implementation sequence

Start with failing 0.1.0 fixtures. Make one end-to-end repair first, from an
empty macro collection through create, bind, save, reconnect and delete.
Include an unbound definition and a constrained target. Use that path to
validate the contracts before converting every editor. Prototype the two
highest-risk boundaries early, private preservation and native button replay.
Mirror wire changes in the protocol spec, TypeScript and Python protocol
modules, CLI, fixtures and native tests in the same stage.

1. **Catalog and empty sheet.** Generate editor coverage, distinguish individual
   behaviors from tables, preserve fixed-slot adapters. Test empty, full,
   read-only, missing-output, leader-only and old images.
2. **Discovery and budgets.** Implement paged limits and operation support,
   compiler usage reports and CLI inspection. Test zero, exact fit, one over,
   shared pools, short pages, unknown IDs and mismatched builds.
3. **Persistence and CRUD foundation.** Prove unbound round trips, shared
   references, undo, middle deletion, private preservation and stale revision
   rejection. Start with stored macros and a nested composite. Run randomized
   edit sequences and compare fresh readbacks. Release structural editing per
   kind only when its preservation tests pass.
4. **Remaining editors.** Cover every row in §4, including conditional layers.
   Ship configurable alt-repeat as a separate gated firmware and app change.
5. **Shared engine on input nodes.** Start the routing and budget prototype
   alongside stage 2. Extract common decode, validation, discovery and engine
   glue from keyboard ownership. Keep hardware dispatch local. Enable Standard
   by default after routing, memory and hardware checks pass on both node types.

### Build and bench gates

For keyboard, mouse and joystick, record flash, static RAM, stack high-water,
config partition headroom, input-to-report latency and missed reports. Compare
Minimal, basic engine, Standard, a constrained Custom build and All supported
on the smallest relevant boards and a representative larger board. Publish
measured deltas and fit failures. Do not estimate ROM from verb count or size
shared pools from button count alone. User-selected All need not fit every MCU.

Run native decoder/engine/control tests, client and app Vitest and TypeScript
checks, and hardware tests on both a mouse and joystick. Exercise native
defaults under motion/axis load, direct-action precedence, timed holds, chord
misses, two owners of one output, route loss, forwarded nodes, reconnect and
config changes while held. Verify old configs retain their original semantics
and unrelated edits preserve every table. Record any missing hardware coverage.
