#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# Cut a source-only release from a workstation (RELEASING.md, "Local fallback"):
# the same checks and assets as release.yml / beta.yml, for when GitHub Actions
# is off or paused. Needs git, gh (logged in) and the workspace venv.
#
#   tools/ci/release.sh check  [--skip-twister]
#   tools/ci/release.sh beta   X.Y.Z [--dry-run] [--skip-twister]
#   tools/ci/release.sh stable X.Y.Z [--dry-run] [--skip-twister]
set -euo pipefail

fw_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
ws_dir=$(cd "$fw_dir/.." && pwd)
venv=${REMAPPR_VENV:-$ws_dir/.venv}
cd "$fw_dir"

usage() {
	cat <<'EOF'
usage: tools/ci/release.sh <command> [options]

  check  [--skip-twister]                  VERSION, pytest suites, license files, twister
  beta   X.Y.Z [--dry-run] [--skip-twister]  tag dev's head vX.Y.Z-beta.N, pre-release
  stable X.Y.Z [--dry-run] [--skip-twister]  tag main's head vX.Y.Z (VERSION must say X.Y.Z)

  --dry-run       run every check, tag and publish nothing
  --skip-twister  skip the native_sim twister run (tools/dev/twister.sh)

Releases are source only: west.yml (+ VERSION for stable) and SHA256SUMS.
EOF
}

die() { echo "release.sh: $*" >&2; exit 1; }

dry_run=0 skip_twister=0 args=()
for a in "$@"; do
	case $a in
	--dry-run) dry_run=1 ;;
	--skip-twister) skip_twister=1 ;;
	-h | --help) usage; exit 0 ;;
	-*) die "unknown option $a (see --help)" ;;
	*) args+=("$a") ;;
	esac
done
set -- "${args[@]+"${args[@]}"}"

check() {
	[[ -x $venv/bin/python3 ]] || die "no Python venv at $venv (set REMAPPR_VENV)"
	echo "== VERSION"
	"$venv/bin/python3" tools/ci/stamp_version.py --check ${1:+"$1"} app/remappr/VERSION
	echo "== pytest"
	"$venv/bin/python3" -m pytest -q tools/ci/tests tools/behaviors/tests \
		tools/control_cli/tests tools/fwpkg/tests tools/recipe/tests
	echo "== license files"
	for f in LICENSE LICENSE-EXCEPTION NOTICE CLA.md; do
		[[ -s $f ]] || die "$f missing or empty"
	done
	if ((skip_twister)); then
		echo "== twister skipped (--skip-twister)"
	else
		echo "== twister"
		tools/dev/twister.sh
	fi
}

# On <branch>, clean, and level with origin; --dry-run only warns.
require_branch() {
	local problems=()
	[[ $(git branch --show-current) == "$1" ]] || problems+=("not on $1")
	[[ -z $(git status --porcelain) ]] || problems+=("working tree not clean")
	git fetch --quiet --tags origin "$1" || problems+=("cannot fetch origin/$1")
	[[ $(git rev-parse HEAD) == $(git rev-parse "origin/$1" 2>/dev/null) ]] ||
		problems+=("HEAD is not origin/$1")
	((${#problems[@]} == 0)) && return
	local p
	for p in "${problems[@]}"; do
		((dry_run)) && echo "warning: $p (--dry-run goes on)" >&2 || die "$p"
	done
}

valid_version() {
	[[ ${1:-} =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "version must be X.Y.Z, got '${1:-}'"
	git rev-parse -q --verify "refs/tags/v$1" >/dev/null && die "v$1 is already released"
	return 0
}

# Stages the release assets in a temp dir, prints its path.
stage_assets() {
	local dir
	dir=$(mktemp -d)
	cp west.yml "$dir/"
	local files=(west.yml)
	if [[ $1 == stable ]]; then
		cp app/remappr/VERSION "$dir/VERSION"
		files+=(VERSION)
	fi
	(cd "$dir" && sha256sum "${files[@]}" >SHA256SUMS)
	echo "$dir"
}

# tag, push, release, then download and check the assets as a user gets them.
publish() {
	local tag=$1 kind=$2 dir
	dir=$(stage_assets "$kind")
	git tag -a "$tag" -m "$tag"
	git push origin "refs/tags/$tag"
	local flags=(--verify-tag --title "$tag" --generate-notes)
	[[ $kind == beta ]] && flags+=(--prerelease)
	gh release create "$tag" "${flags[@]}" "$dir"/*
	mkdir "$dir/check"
	gh release download "$tag" --dir "$dir/check" --pattern west.yml --pattern VERSION --pattern SHA256SUMS
	(cd "$dir/check" && sha256sum -c SHA256SUMS)
	rm -rf "$dir"
	echo "released $tag"
}

cmd=${1:-}
case $cmd in
check)
	(($# == 1)) || die "check takes no version"
	check
	;;
beta)
	(($# == 2)) || die "usage: beta X.Y.Z"
	require_branch dev
	valid_version "$2"
	n=$(git tag -l "v$2-beta.*" | sed -n "s/^v${2//./\\.}-beta\.\([0-9]\+\)$/\1/p" | sort -n | tail -1)
	tag="v$2-beta.$((${n:-0} + 1))"
	echo "next beta: $tag"
	check
	((dry_run)) && { echo "dry run: would tag and release $tag"; exit 0; }
	publish "$tag" beta
	;;
stable)
	(($# == 2)) || die "usage: stable X.Y.Z"
	require_branch main
	valid_version "$2"
	check "$2"
	((dry_run)) && { echo "dry run: would tag and release v$2"; exit 0; }
	publish "v$2" stable
	;;
"") usage; exit 1 ;;
*) die "unknown command '$cmd' (see --help)" ;;
esac
