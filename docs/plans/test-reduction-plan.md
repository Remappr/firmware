<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Test reduction plan (v0.3)

Status: 2026-12-28, measured and stopped. The builds are the cost, not the
reruns this plan set out to cut. Phase 1a was tried on `tests/behavior`: no test
was lost, but a full run gets only about 1 % shorter, so it was not merged.
Nothing here is scheduled; §4 and §7 say what would pay if it is taken up again.

- **Part A is new** (2026-12-28, measured on `3a2a7196`).
- **Part B is recovered**: v0.2 of 2026-12-07 as rebuilt from the session log,
  unchanged except for heading levels. The file was never committed and was lost
  on 2026-12-28. Its numbers and file lists are of that date. Where the two
  parts differ, part A holds.

# Part A: the plan today (new)

## 1. Measurements

One `gate.sh nat tests` run: 22 jobs, warm compiler cache (83 % hits over the
cache's life), 6 min 19 s. Build times are twister's per-build times summed, on
a loaded machine, so read them as shares and not as absolute costs.

| | |
|---|---:|
| Scenarios (one build each) | 200 |
| Suites | 103 |
| Tests run | 6,368 (+ 88 skipped) |
| Distinct tests | 2,526 |
| Reruns | 3,842 |
| Build time | 7,760 s |
| Run time | 167 s, of which `node_traces` 134 s |

**The builds are the cost, not the reruns.** Running tests is 2 % of the total,
and without `node_traces` 0.4 %. A rerun of the whole behavior suite takes 0.2 s.
Leaving a rerun out helps only because its source file is then not compiled.

Where the build time goes:

| Part | Time | Share |
|---|---:|---:|
| Zephyr and other modules, 21,134 objects | 3,356 s | 43 % |
| CMake: devicetree, Kconfig, generation | 1,959 s | 25 % |
| Generated headers, archives, links | 1,145 s | 15 % |
| Remappr libraries, 6,540 objects | 788 s | 10 % |
| Test files, 1,466 objects | 494 s | 6 % |

So 83 % of a build is the same whatever the suite tests; the smallest suites
cost 19 to 25 s each. Dropping test files can reach at most the last 6 %.

Suites with the most build time:

| Suite | Scenarios | Runs | Distinct | Reruns | Build | Run |
|---|---:|---:|---:|---:|---:|---:|
| `node_bus` | 24 | 130 | 45 | 85 | 812 s | 1.1 s |
| `node_safe_mode` | 9 | 75 | 37 | 38 | 614 s | 16.8 s |
| `node_traces` | 6 | 122 | 72 | 50 | 428 s | 134.3 s |
| `behavior` | 9 | 2,426 | 291 | 2,135 | 370 s | 2.0 s |
| `hid_interfaces` | 8 | 45 | 8 | 37 | 319 s | 0.1 s |
| `node_input` | 6 | 52 | 10 | 42 | 301 s | 0.1 s |
| `device_runtime` | 6 | 87 | 16 | 71 | 246 s | 0.2 s |
| `config_blob` | 4 | 1,157 | 292 | 865 | 171 s | 1.7 s |
| `rgb_led` | 3 | 32 | 17 | 15 | 157 s | 0.1 s |
| `haptic_svc` | 3 | 10 | 6 | 4 | 140 s | 0.1 s |
| `control` | 3 | 386 | 130 | 256 | 128 s | 0.5 s |
| 72 suites with one scenario | 72 | | | 0 | 2,320 s | |

## 2. What changed since v0.2

- 160 builds became 200. `behavior` gained `native_fallback`, `config_blob`
  gained `fixed_alt_repeat`, `node_bus` went from 21 to 24 scenarios.
- `SKIP_WITHOUT` was already there; it still marks the tests a family needs.
- v0.2 would have dropped `test_autocorrect_engine.c` from the variants. That is
  wrong for `no_macros`: corrections play through the macro step player, which
  that variant builds without call frames. The file never names a family, so
  v0.2's search did not find it. It is kept.
- v0.2 listed `families_off_engine` as a variant suite. It cannot be: it asserts
  at build time that every family is off. It stays in `behavior_families_off`.
- `tools/dev/gate.sh` replaced the private gate scripts (see §5).

## 3. Phase 1a: `tests/behavior` (tried, not merged)

In the trial each of the eight variants sets `TEST_SUBSET=variant` and has the tag
`variant`. Such a build has:

- `engine_positions`, `behavior_list`, `nothing_stuck` and `autocorrect_engine`;
- every shared suite and package test whose file names `REMAPPR_BEHAVIOR_HAS_`
  or `REMAPPR_BH_TRANS`, found at configure time. The second is for
  `native_fallback`, which changes what a transparent cell does;
- the suites of every family the variant does build, as before, because families
  call each other's hooks.

`remappr.behavior` still builds everything.

| Scenario | Tests before | Tests after | Skipped before and after |
|---|---:|---:|---:|
| `remappr.behavior` | 284 | 284 | 0 |
| `native_fallback` | 291 | 188 | 0 |
| `no_tap_hold` | 225 | 122 | 24 |
| `no_combos` | 266 | 163 | 3 |
| `no_macros` | 261 | 158 | 9 |
| `no_sequences` | 266 | 163 | 4 |
| `no_unicode` | 273 | 170 | 4 |
| `no_conditionals` | 281 | 178 | 0 |
| `no_key_overrides` | 279 | 176 | 0 |
| **Total** | **2,426** | **1,602** | 44 |

Compiled objects went from 1,561 to 1,233 (−21 %) and build time from 259 s to
191 to 198 s (about −25 %; the job counts of these runs differed). The number of
builds is the same. Of a full run that is about 1 %.

Coverage: the same 291 distinct tests run before and after. Every variant drops
the same 103, and all of them run in `remappr.behavior`. The 7 `native_fallback`
tests run only in their own variant, as before. The skipped tests are the same.

The dropped tests: `chord`, `sticky_key`, `consumer`, `sysctrl`, `peripheral`,
`caps_word`, `encoder`, `slider`, `system`, `mouse`, `output_lighting`,
`debounce`, `key_repeat`, `mod_morph`, and the 29 tests of the package files
that name neither a family nor a transparent cell.

Deliberate breakages, each in code only one variant builds:

| Broken | Variant | Full suite | Subset |
|---|---|---|---|
| The no-op tap-hold hook reports a retro tap as due | `no_tap_hold` | fails, 28 tests | fails, 9 tests |
| `&key` reports a built-out override as handled | `no_key_overrides` | crashes | crashes |
| The missing-callback check of the native fallback is gone | `native_fallback` | crashes | crashes |
| Without macro calls, the player does not reset its step index | `no_macros` | **passes** | **passes** |
| Without macro calls, a macro's end forgets its held modifiers | `no_macros` | not run | **passes** |

The last two show a gap that was there before: no test plays two corrections in
a row, or ends a player sequence with a modifier still held, with the macros
family off. No dropped test uses the player, so the subset did not cause it. A
test for each belongs in `test_autocorrect_engine.c` or `test_unicode.c`.

Limit: the search finds a test by what its file names. A test that depends on a
family only through shared engine code has to be put in the fixed list by hand,
as `autocorrect_engine` is.

## 4. What would cut the builds

Within the rulings (Phase 3):

1. **Put the small pure-library suites into a few images.** 38 of the 72
   single-scenario suites have no overlay and only plain `CONFIG_REMAPPR_*=y`
   lines, for example `action`, `crc`, `battery`, `mouse`, `radio_proto`,
   `paw3395`. They cost 1,004 s for 788 tests. In four images they would cost
   about 120 s: **34 builds and about 11 % of all build time**, the largest
   single gain. `behavior_families_off` already builds sources of other suites
   this way, so the files stay where they are. The price: a library is no longer
   built alone, so a missing Kconfig dependency between two of them can hide,
   and a crash in one suite blocks the rest of that image.
2. **Merge `node_bus` scenarios** whose features can live together (v0.2,
   Phase 3 item 1). About 33 s for each build saved. The short timeouts have to
   be checked against each other first.

Not covered by a ruling, so only proposed:

3. **Zephyr's `unit_testing` board** for the same pure libraries. It compiles
   only the files named, with no kernel. Untested here, and the gate and CI
   select `native_sim`.
4. **Two families per variant** (four `no_*` builds in place of seven): saves
   about 3 builds, but a failure no longer names one family.

## 5. `twister.sh` and the `variant` tag

Ruling 3 says a plain `twister.sh` skips `variant` scenarios. It was made when a
full local run was the daily check. The guide now says to run the suites a
change can reach and leave the full run to CI. That takes away most of the
reason for it, and the skip has a cost: someone who changes `lib/behavior` needs
exactly the variants. `twister.sh` is therefore **not changed**, and no scenario
has the tag. If the ruling is kept, the skip should apply only when no suite is
named, and `gate.sh` should never skip.

## 6. Open questions, if it is taken up again

1. Keep, narrow or drop ruling 3 (§5)?
2. Do item 1 of §4 before the rest of Phase 1? It saves far more than
   the remaining variant subsets can.
3. Is losing the "library built alone" check acceptable for those 38 suites?

## 7. Next suites, by gain

| Order | Work | Expected gain |
|---|---|---|
| 1 | 38 pure-library suites into about 4 images | −34 builds, about −880 s |
| 2 | `node_bus` merges | about 33 s for each build saved |
| 3 | `node_safe_mode`, `hid_interfaces`, `node_input`: look for scenarios that can share a build | 40 to 70 s for each build saved |
| 4 | `config_blob` subset | about −700 reruns, a few seconds |
| 5 | `control` subset (needs `test_control.c` split) | about −230 reruns, a few seconds |

The ruled order is `behavior`, `config_blob`, `control`, the rest, then Phase 3.
This table is by gain and changes nothing until question 2 is answered.

# Part B: v0.2 of 2026-12-07 (recovered)

## Test reduction plan (v0.2)

Status: all rulings made 2026-12-07; Phase 1 in progress, one PR per suite.

### Where the 4,936 comes from

Source: the last full native twister run (d6 part 5, 2026-12-06): 160 native_sim
builds, 5,012 test cases (4,914 passed, 66 skipped, 22 blocked, 10 not run),
about 3,820 CPU-seconds of build time.

There are only about **2,050 distinct `ZTEST` functions** in `tests/`. The rest is
the same tests run again: a scenario in `testcase.yaml` that flips one Kconfig
reruns the whole suite.

| Suite | Scenarios | Runs | Distinct | Reruns | Build CPU |
|---|---:|---:|---:|---:|---:|
| `tests/behavior` | 8 | 2,005 | 259 | **1,746** | 237 s |
| `tests/config_blob` | 3 | 792 | 264 | **528** | 83 s |
| `tests/control` | 3 | 358 | 120 | **238** | 72 s |
| `tests/radio_link` | 2 | 153 | 78 | 75 | 52 s |
| `tests/node_bus` | 21 | 87 | 30 | 57 | **535 s** |
| `tests/device_runtime` | 4 | 56 | 14 | 42 | 96 s |
| `tests/paw3395_driver` | 3 | 63 | 21 | 42 | 65 s |
| `tests/behavior_selection` | 3 | 46 | 16 | 30 | 60 s |
| `tests/host_link` | 2 | 63 | 37 | 26 | 50 s |
| others | | | | ~90 | |

Three suites (`behavior`, `config_blob`, `control`) make up 2,500 of the ~2,900
reruns. `node_bus` adds few cases but costs the most build time (21 builds).

The number of cases is not the real cost. Builds are: each scenario is a full
Zephyr build of 20 to 40 s. The plan cuts both.

### Phase 1: variant scenarios run only what the variant changes (≈ −1,950 cases)

A variant exists to prove one build-out (a family off, a check built out, an
output flipped). It does not need to rerun every suite of the base scenario.

Mechanism: a CMake variable from the scenario, `extra_args: TEST_SUBSET=variant`.
The suite's `CMakeLists.txt` then compiles only the files listed for that subset.
Twister cannot pass per-scenario ztest filters (`-test=suite::*` is a global CLI
option only), so selection has to happen at build time.

| Suite | Variant keeps | Est. runs after |
|---|---|---:|
| `behavior` ×7 (`no_tap_hold` … `no_key_overrides`) | `engine_regressions`, `engine_positions`, `nothing_stuck`, `behavior_list`, `families_off_engine`, `layers`, the package `test.c` files that still build | ~85 each (was ~245) |
| `config_blob.shared_built_out` | `config_check`, `family_check`, `input_refusal`, the radio/mouse/action decode refusal cases | ~60 (was 264) |
| `config_blob.outputs` | `config_check`, `family_check` | ~30 (was 264) |
| `control.families_off`, `control.coordinator_sliders` | GET_LIMITS tests only. Needs `test_control.c` split: move the ~9 `test_get_limits_*` and `test_manifest_*` cases to `test_control_limits.c` | ~10 each (was ~120) |
| `radio_link.peer_age`, `host_link`, `device_runtime`, `paw3395_driver`, `behavior_selection`, `rgb_led` | Audit each: keep the cases that read the flipped option | −150 total, estimate |

Result: about 5,000 → 3,050 runs, with the same build count. Every variant still
builds and still runs the engine-core smoke cases under its configuration.

Risk: a family's `#ifdef` that breaks a core path covered only by a dropped
file. Mitigation: before dropping a file from a variant, grep for `CONFIG_<family>`
in the code it exercises; keep any file that touches a guarded path.

#### Phase 1a: `tests/behavior` (first PR, awaiting approval)

Facts (main `a97ddd4`):

- 8 scenarios: base + 7 `no_<family>` variants. Each variant already leaves its
  own family's suites out (`CMakeLists.txt`, `if(CONFIG_REMAPPR_BEHAVIOR_<F>)`).
  The other ~245 cases run again under every variant.
- The engine core reacts to a family through `REMAPPR_BEHAVIOR_HAS_<F>`
  (`include/remappr/behavior_table.h`): `lib/behavior/behavior.c` (tap-hold
  position state and hold path), `behavior_internal.h`, `include/remappr/behavior.h`.
- The shared test files that exercise those paths are exactly the ones that name
  `REMAPPR_BEHAVIOR_HAS_` (mostly through `SKIP_WITHOUT`): `activation`,
  `engine_regressions`, `layers`, `layer_verbs`, `pointer_macro`, `queue`,
  `selection`, `system_verbs`, `text_verbs`, `trace_replay`, and 11 of the
  `behaviors/*/test.c` package tests. Every case that skips in a variant today
  lives in one of these.
- The other 16 shared files (`mod_morph`, `sticky_key`, `toggle`, `key_repeat`,
  `chord`, `system`, `sysctrl`, `consumer`, `autocorrect_engine`, `peripheral`,
  `caps_word`, `encoder`, `slider`, `mouse`, `output_lighting`, `debounce`) and
  the remaining package tests never name a family. They pass in every variant
  on the last full run.

Change:

1. `tests/behavior/CMakeLists.txt`: when `TEST_SUBSET` is `variant`, build
   - the core smoke files: `test_engine_positions.c` (its position state size
     changes with tap-hold), `test_nothing_stuck.c`, `test_behavior_list.c`
     (the built list changes per family);
   - every `src/test_*.c` and built `behaviors/*/test.c` whose text contains
     `REMAPPR_BEHAVIOR_HAS_`, found at configure time with `file(STRINGS ...
     REGEX)`. A new test that uses `SKIP_WITHOUT` joins the variants on its own,
     so no hand-kept list can drift;
   - the family's own suites, as today.
   Without `TEST_SUBSET` nothing changes.
2. `tests/behavior/testcase.yaml`: move the shared keys into `common:`; each
   `no_<family>` scenario gets `extra_args: TEST_SUBSET=variant` and the tag
   `variant` (the tag is used by Phase 4; harmless until then).
3. `tests/behavior_families_off` (all families out together) is left as it is.

Expected: 2,005 → about 750 runs (base 259 + 7 × ~70). Same 8 builds, slightly
shorter. No case is deleted; every one still runs in the base scenario.

Gate:

- `tests/behavior` + `tests/behavior_families_off` via `<ws>/lowprio`, output
  under `<ws>/testBuilds/`: 0 failures; per-variant counts match the estimate;
  the cases skipped per variant are the same set as before (they live in kept files).
- Configure-time check: each variant's build log lists the files it picked,
  compared once by hand against the list above.
- No HIL: tests only.

Risk: a core path guarded by a family that only a dropped file reaches. The
grep above finds no such file today; the auto-detect keeps new ones in.

### Phase 2: fold copy-paste cases into table-driven tests (≈ −400 to −600 cases)

Candidates: the biggest single suites, where cases differ only by input bytes.

- `tests/node_proto` (160 cases, one scenario): encode/decode/reject per message type.
- `tests/config_blob` decoders: `cluster_decode` (35), `personality_decode` (19),
  `link_profile_decode` (15), `mouse_decode` (14), `decode` (12): length and
  range refusals.
- `tests/radio_proto` (53), `tests/dongle_hub` (53), `tests/paw3395` (48).

Rule: one `ZTEST` per behaviour, looping over a `static const` case table, with
`zassert_*(..., "%s", c->name)` so a failure still names the case. Only merge
cases with the same arrange/act/assert shape. Leave the regression tests named
after a bug alone; their names are the documentation.

Cost: fewer lines in the twister report. A failing table stops at its first bad
row, so a regression that breaks several rows shows one at a time.

### Phase 3: fewer builds (no change to case count, ≈ −25 builds)

1. `node_bus` (21 builds, 535 s): merge the `MAIN=y` + `app.overlay` scenarios
   whose features can coexist (`election`, `input_refresh`, `position_fwd_main`,
   `baud_switch`, `config_sync_main`) into one or two. Check first that the short
   timeout overrides (`*_MS=50`) do not fight each other. Keep the transport
   variants (`irq`, `cport`, `auto`) separate: they swap the backend.
2. Small sibling suites (51 single-scenario suites with ≤15 cases): merge pairs
   whose `prj.conf` and overlays agree, for example `ota` + `ota_svc`,
   `status_led` + `status_led_svc`, `role_mgr` + `role_mgr_svc`,
   `display` + `display_part`, `hid_report` + `hid_report_queue` + `hid_state`,
   `battery` + `battery_fuel_gauge` + `battery_svc`. Merge only where the
   configs agree; a lib test and its service test often need different stubs.
3. `behavior_families_off` (all families off) vs the 7 single-family variants:
   keep both; one proves the families together, the others each `#ifdef` alone.

### Phase 4: a fast default run (optional)

Tag every config-variant scenario `variant`. `tools/dev/twister.sh` with no
suite argument skips them (`-e variant`); `twister.sh --full` and the PR gate run
everything. Daily runs drop to roughly the 2,050 distinct cases on ~90 builds.

### Not in scope

- The 51 app/hardware build scenarios (`app.remappr.*`): build checks, not unit
  tests; they do not count toward the 4,936.
- Deleting tests for coverage reasons. No case is dropped outright in this plan:
  each removal is either a rerun under a variant or a merge into a table.

### Rulings

1. **RULED 2026-12-07: subset per variant.** (Rejected: `build_only: true` for
   the variants, which loses the runtime smoke check; keeping full reruns.)
2. **RULED: allow table-driven merges** (Phase 2), with the case name in every
   assert message; regression tests named after a bug stay separate.
3. **RULED: the default `twister.sh` run skips `variant` scenarios** (Phase 4);
   `--full` and the PR gate run everything.
4. **RULED: Phase 1 one PR per suite** (`behavior`, `config_blob`, `control`,
   rest), then Phase 3, then Phase 2 file by file.

### Expected end state

| | Now | After 1 | After 1–3 |
|---|---:|---:|---:|
| Test cases | ~5,000 | ~3,050 | ~2,500 |
| Native builds | 160 | 160 | ~135 |
