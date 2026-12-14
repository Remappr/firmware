#!/usr/bin/env bash
# The whole Nucleo-U5A5ZJ-Q bench rig in one command: the keyboard image
# (bench14 14-key matrix + WS2812 strip, node-bus main to the U575 follower,
# 2.4 GHz over the SPI radio coprocessor, onboard B1, the A5 fader and the
# OLED + EC11 module) and, with --coproc, the nRF52840 DK radio coprocessor.
#
#   tests/hil/rig_nucleo_u5a5zj_q.sh build            # build both images
#   tests/hil/rig_nucleo_u5a5zj_q.sh flash            # flash the keyboard (ST-LINK)
#   tests/hil/rig_nucleo_u5a5zj_q.sh all              # build + flash the keyboard
#   tests/hil/rig_nucleo_u5a5zj_q.sh all --coproc     # ... and the coprocessor DK
#
# Run from the west workspace with its Python venv active and ZEPHYR_BASE set.
# Environment: OUT (build root, default <workspace>/builds/rig), COPROC_SN (the
# coprocessor DK's J-Link serial, default 1050222954), KB_EXTRA_CONF and
# KB_EXTRA_DTC (more ;-separated .conf / overlay files for the keyboard image,
# e.g. tests/hil/power/bench_off*).
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

HIL=$(cd "$(dirname "$0")" && pwd)
FW=$(cd "$HIL/../.." && pwd)
WS=$(cd "$FW/.." && pwd)
OUT=${OUT:-$WS/builds/rig}
COPROC_SN=${COPROC_SN:-1050222954}
KB_HIL=$HIL/keyboard_node

cmd=${1:-all}
coproc=0
[[ ${2:-} == --coproc ]] && coproc=1

build_keyboard() {
	west build -p auto -b nucleo_u5a5zj_q --sysbuild -d "$OUT/keyboard" "$FW/app/remappr" \
		-S remappr-node-bus-main -S remappr-radio-spi -S remappr-onboard-btn -- \
		-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_bench14 \
		-DREMAPPR_FLASHMAP=boards/flashmap/nucleo_u5a5zj_q.overlay \
		"-Dremappr_EXTRA_CONF_FILE=$KB_HIL/tier1.conf;$KB_HIL/oled_enc.conf;$KB_HIL/autocorrect.conf${KB_EXTRA_CONF:+;$KB_EXTRA_CONF}" \
		"-Dremappr_EXTRA_DTC_OVERLAY_FILE=$KB_HIL/tier1_adc_fader_nucleo_u5a5zj_q.overlay;$KB_HIL/oled_enc_nucleo_u5a5zj_q.overlay${KB_EXTRA_DTC:+;$KB_EXTRA_DTC}"
}

build_coproc() {
	west build -p auto -b nrf52840dk/nrf52840 --sysbuild -d "$OUT/coproc" "$FW/app/remappr" -- -DFILE_SUFFIX=coproc \
		-DREMAPPR_FLASHMAP=boards/flashmap/nrf52840dk.overlay \
		"-Dremappr_EXTRA_DTC_OVERLAY_FILE=$FW/tests/rigs/coproc/nrf52840dk.overlay" \
		"-Dremappr_EXTRA_CONF_FILE=$HIL/coproc/bench.conf"
}

# openocd cannot flash the U5; st-flash can. MCUboot first, then the signed app.
flash_keyboard() {
	st-flash --connect-under-reset --format ihex write "$OUT/keyboard/mcuboot/zephyr/zephyr.hex"
	st-flash --connect-under-reset --format ihex write \
		"$OUT/keyboard/remappr/zephyr/zephyr.signed.hex"
	st-flash --connect-under-reset reset
}

# JLinkExe by serial (nrfjprog -s is unreliable with two J-Links attached).
# loadfile leaves UICR.APPROTECT blank, which this nRF52840 reads as secured,
# so write the "debug allowed" value back before the reset.
flash_coproc() {
	local hex=$OUT/coproc/merged.hex
	[[ -f $hex ]] || hex=$OUT/coproc/remappr/zephyr/zephyr.hex
	local jcmd
	jcmd=$(mktemp --suffix=.jlink) # JLinkExe reads its commands from a file only
	printf 'si SWD\nspeed 4000\nconnect\nloadfile %s\nw4 0x10001208 0xFFFFFF5A\nr\ng\nq\n' \
		"$hex" >"$jcmd"
	JLinkExe -SelectEmuBySN "$COPROC_SN" -device nRF52840_xxAA -if SWD -speed 4000 \
		-autoconnect 1 -CommandFile "$jcmd"
	rm -f "$jcmd"
}

case $cmd in
build)
	build_keyboard
	build_coproc
	;;
flash)
	flash_keyboard
	if ((coproc)); then flash_coproc; fi
	;;
all)
	build_keyboard
	if ((coproc)); then build_coproc; fi
	flash_keyboard
	if ((coproc)); then flash_coproc; fi
	;;
*)
	echo "usage: $0 build|flash|all [--coproc]" >&2
	exit 2
	;;
esac
