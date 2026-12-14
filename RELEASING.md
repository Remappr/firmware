<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Releasing

Same flow as the app (remappr-app `RELEASING.md`): `dev` collects the work,
a PR `dev` → `main` is the release, and GitHub Actions does the rest.
`tools/ci/release.sh` does the same from a workstation when Actions is off
([Local fallback](#local-fallback)).

## Source-only releases

`remappr-firmware` is board-agnostic: boards live in `remappr_boards` or are
generated from the user's JSON by `board-gen`, so no image built here fits a
user's device. A release is therefore **source only**:

- a version tag, `vX.Y.Z` (stable) or `vX.Y.Z-beta.N` (beta);
- `app/remappr/VERSION` and `CHANGELOG.md` at that tag;
- release assets: the tag's `west.yml` (the pinned Zephyr and module
  revisions), `VERSION` (stable only) and `SHA256SUMS` over them.

No `.hex` / `.uf2` / `.zip` is attached. `hardware.yml` stays as the
**verification gate**: every preset and MCU target must compile and pass the
size budget and the symbol-absence gate before the release is published. Its
images remain workflow artifacts (bench builds, dev keys), never release
assets.

**Status: off.** The workflows are in place but every job is skipped until the
repo variable `RELEASE_FLOW` is `on` (see [Switching it on](#switching-it-on)).
Until then PRs still go straight into `main` and nothing is released.

## Branches

- Branch from `main`, open the PR into **`dev`**. CI (`ci.yml`) runs on it as
  on any PR.
- `main` only takes `dev` (and release-please's own release PR).
  `main-guard.yml` fails any other PR into `main`.
- To release, open a PR `dev` → `main` and merge it with a **merge commit**.

## What happens on the merge

`release.yml`, on every push to `main`:

1. **release-please** reads the conventional commits since the last release
   (`feat` → minor, `fix` → patch while 0.x; a `!` or `BREAKING CHANGE` → minor
   while 0.x) and opens a release PR. It bumps `app/remappr/VERSION` (the
   `x-release-please-*` markers) and `CHANGELOG.md`. The workflow merges it at once.
2. That merge tags `vX.Y.Z` and creates the GitHub release as a **draft**.
3. **build** runs `hardware.yml` as the gate: every hardware scenario in
   `app/*/sample.yaml` (build only, sysbuild), the size budget and the
   symbol-absence gate. `tools/ci/stamp_version.py` first checks that the tag
   and `VERSION` agree.
4. **publish** checks out the tag, writes `SHA256SUMS` over `west.yml` and
   `VERSION`, uploads the three to the draft, downloads them again and runs
   `sha256sum -c`, then publishes. A failed gate or check leaves the draft
   unpublished: nothing unverified ships.
5. **sync-dev** merges `main` back into `dev`, so `dev` carries the release
   commit.

To force a version (a first 1.0.0, say): run `release` from the Actions tab
with `release_as`. It pushes an empty `Release-As:` commit to `main`.

## Betas

Run `beta.yml` from the Actions tab **on `dev`**, with the version the beta
leads to (`0.3.0`). It picks `v0.3.0-beta.N` (N counts up), runs the
`hardware.yml` gate with that version stamped in (`EXTRAVERSION = beta.N`, in
the CI checkout only), then creates a draft **pre-release** on dev's head with
`west.yml` and `SHA256SUMS`, checks them and publishes it: the beta channel of
`docs/plans/firmware-update-plan.md` (D5). It refuses a version that is already
released.

## Local fallback

`tools/ci/release.sh` cuts the same releases from a workstation, e.g. while
GitHub Actions is paused. It needs `git`, `gh` (logged in) and the workspace
venv (`<ws>/.venv`, or `REMAPPR_VENV`).

```sh
tools/ci/release.sh check [--skip-twister]
tools/ci/release.sh beta   0.3.0 [--dry-run] [--skip-twister]
tools/ci/release.sh stable 0.3.0 [--dry-run] [--skip-twister]
```

- **check**: `stamp_version.py --check` (VERSION is a stable X.Y.Z), the
  pytest suites under `tools/{ci,behaviors,control_cli,fwpkg,recipe}/tests`,
  the license files (`LICENSE`, `LICENSE-EXCEPTION`, `NOTICE`, `CLA.md`) and
  `tools/dev/twister.sh` (native_sim).
- **beta X.Y.Z**: on a clean `dev` level with `origin/dev`, refuses an already
  tagged `vX.Y.Z`, picks the next `vX.Y.Z-beta.N`, runs `check`, then tags,
  pushes the tag and creates a GitHub pre-release with `west.yml` and
  `SHA256SUMS`, downloaded again and checked.
- **stable X.Y.Z**: on a clean `main` level with `origin/main` whose `VERSION`
  already says X.Y.Z, refuses an already tagged `vX.Y.Z`, runs `check`, then
  tags, pushes and creates the release with `west.yml`, `VERSION` and
  `SHA256SUMS`.
- `--dry-run` runs every check, warns instead of failing on the branch checks,
  and tags nothing.

Locally there is no release-please: for a stable release, bump `VERSION` and
`CHANGELOG.md` in a PR first, and bring `dev` level with `main` afterwards.
The local fallback does not run the `hardware.yml` gate; run it (or
`west twister -T app --all --build-only`) before a stable release.

## Switching it on

- Secret **`RELEASE_PAT`**: a fine-grained token on this repo with *Contents*
  and *Pull requests* read/write. A push or PR made with `GITHUB_TOKEN` starts
  no workflow, so without the PAT the release PR's merge would never come back
  to tag the release.
- Branch **`dev`**, level with `main` (it exists; bring it level first).
- Optional: protect `main` and require `main-guard`. Then switch the
  release-PR merge in `release.yml` to `--auto` and allow auto-merge.
- `release.config.json`'s `bootstrap-sha` names a commit on `main` (history
  rewrites invalidate it: reset it to `main`'s head).
- Last, set the repo variable **`RELEASE_FLOW`** to `on` (Settings → Secrets
  and variables → Actions → Variables). `release.yml`, `beta.yml` and
  `main-guard.yml` then run their jobs; any other value, or none, skips them.
