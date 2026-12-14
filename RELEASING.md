<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Releasing

Same flow as the app (remappr-app `RELEASING.md`): `dev` collects the work,
a PR `dev` → `main` is the release, and GitHub Actions does the rest.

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
3. **build** runs `hardware.yml`: every hardware scenario in
   `app/*/sample.yaml` (build only, sysbuild), the size budget and the
   symbol-absence gate. `tools/ci/stamp_version.py` first checks that the tag
   and `VERSION` agree. `tools/ci/collect_images.py` packs one zip per scenario
   (`remappr-X.Y.Z-<preset>.<board>.zip`: each image's `.hex` / `.bin` /
   `.uf2` / signed files, and `merged.hex` where the build makes one) and
   `SHA256SUMS`.
4. **publish** uploads them to the draft, downloads them again and checks
   `SHA256SUMS`, then publishes. A failed build or check leaves the draft
   unpublished: nothing half-built ships.
5. **sync-dev** merges `main` back into `dev`, so `dev` carries the release
   commit.

To force a version (a first 1.0.0, say): run `release` from the Actions tab
with `release_as`. It pushes an empty `Release-As:` commit to `main`.

## Betas

Run `beta.yml` from the Actions tab **on `dev`**, with the version the beta
leads to (`0.3.0`). It tags dev's head `v0.3.0-beta.N` (N counts up), builds
every image with that version stamped in (`EXTRAVERSION = beta.N`, in the CI
checkout only), and publishes a GitHub **pre-release**: the beta channel of
`docs/plans/firmware-update-plan.md` (D5). It refuses a version that is already
released.

## What the images are, for now

Release images are **dev builds**: the twister scenarios, built with MCUboot's
dev key, no §19 control auth, no watchdog (`docs/dev/release-builds.md`). They
are for the bench, not for devices you ship, and the release notes say so.
Signed release builds (`-S remappr-release`, image keys per image class in a
protected `release` environment), `tools/fwpkg` packages, `manifest.json` and
`index.json` come with phases 1 and 6 of `docs/plans/firmware-update-plan.md`. They
slot into the build and publish jobs. The flow above does not change.

## Switching it on

- Secret **`RELEASE_PAT`**: a fine-grained token on this repo with *Contents*
  and *Pull requests* read/write. A push or PR made with `GITHUB_TOKEN` starts
  no workflow, so without the PAT the release PR's merge would never come back
  to tag the release.
- Branch **`dev`**, level with `main` (it exists; bring it level first).
- Optional: protect `main` and require `main-guard`. Then switch the
  release-PR merge in `release.yml` to `--auto` and allow auto-merge.
- Last, set the repo variable **`RELEASE_FLOW`** to `on` (Settings → Secrets
  and variables → Actions → Variables). `release.yml`, `beta.yml` and
  `main-guard.yml` then run their jobs; any other value, or none, skips them.
