#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
# Bench test matrix row runner (docs/boards-and-config-plan.md section 6).
#   run_row.sh R1..R9 --build-only [--device-dir DIR]
# C1 build (build_from_json.py --run via <ws>/lowprio) + C2 devicetree (check_edt.py).
# C3..C8 need hardware and are not run here (report says so). Never flashes.
#
# Inputs per row: $DEVICES/<row>/ holds one or more <name>/{device.json,build.json}
# (board-gen output; multi-device rows R2/R3 simply have two dirs). DEVICES defaults
# to <ws>/scratch/json-devices (shortcut: no boards module yet, see plan 6.3).
set -u
FW=$(cd "$(dirname "$0")/../../.." && pwd)
WS=${WS:-/home/wolffyx/Projects/remappr-ws}
DEVICES=${DEVICES:-$WS/scratch/json-devices}
ROW=${1:-}; shift || true
BUILD_ONLY=0
while [ $# -gt 0 ]; do
  case $1 in
    --build-only) BUILD_ONLY=1 ;;
    --device-dir) DEVICES=$2; shift ;;
    *) echo "unknown arg $1" >&2; exit 2 ;;
  esac
  shift
done
case $ROW in R[1-9]) ;; *) echo "usage: $0 R1..R9 --build-only [--device-dir DIR]" >&2; exit 2 ;; esac
[ $BUILD_ONLY = 1 ] || { echo "hardware checks C3-C8 are manual (control_cli); use --build-only" >&2; exit 2; }

OUT=$WS/builds/json/$ROW
REPORT=$OUT/report.md
PY=${PY:-$WS/.venv/bin/python}
mkdir -p "$OUT"
{ echo "# $ROW report"; echo; echo "fw: $(git -C "$FW" rev-parse --short HEAD)  date: $(date -Iseconds)"; echo
  echo "| device | C1 build | C2 devicetree |"; echo "|---|---|---|"; } > "$REPORT"
shopt -s nullglob
devs=("$DEVICES/$ROW"/*/)
[ ${#devs[@]} -gt 0 ] || { echo "no devices under $DEVICES/$ROW" >&2; echo "| (none) | SKIP | SKIP |" >> "$REPORT"; exit 1; }

rc=0
for d in "${devs[@]}"; do
  n=$(basename "$d"); b=$OUT/$n; log=$b/c1.log; mkdir -p "$b"
  c1=PASS; c2=PASS
  # lowprio wraps a single command: build_from_json prints+runs west per image
  if ! "$WS/lowprio" "$PY" "$FW/tools/recipe/build_from_json.py" "$d" --out "$b" --fw "$FW" --run >"$log" 2>&1; then
    c1=FAIL; c2=SKIP; rc=1
  else
    : > "$b/c2.log"
    pickles=("$b"/*/*/zephyr/edt.pickle "$b"/*/zephyr/edt.pickle)
    # sysbuild nests the app under <image>/<app>/; mcuboot pickles are not the product
    app=(); for p in "${pickles[@]}"; do case $p in */mcuboot/*) ;; *) app+=("$p") ;; esac; done
    if [ ${#app[@]} -eq 0 ]; then c2=FAIL; echo "no edt.pickle" >> "$b/c2.log"; rc=1
    else
      for p in "${app[@]}"; do
        "$PY" "$FW/tests/hil/json/check_edt.py" --edt "$p" --device "$d/device.json" >>"$b/c2.log" 2>&1 || { c2=FAIL; rc=1; }
      done
    fi
  fi
  echo "| $n | $c1 | $c2 |" >> "$REPORT"
done
echo >> "$REPORT"; echo "C3-C8: not run (need hardware)." >> "$REPORT"
cat "$REPORT"
exit $rc
