#!/usr/bin/env bash
# Negative checks for the remappr-release profile (snippets/remappr-release).
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# Each case configures a release build that breaks one rule of the profile and
# expects CMake to stop with that rule's message from
# subsys/remappr/release/CMakeLists.txt. A first, unbroken case must configure,
# so a case cannot pass by failing for an unrelated reason. Configure only
# (west build --cmake-only), no compile.
#
# Usage: tests/release_profile/check_guards.sh [build-root]
#   build-root  default: <west topdir>/build_release_guards
# Needs west and ZEPHYR_BASE in the environment. Extra CMake arguments for every
# case (for example -DZEPHYR_MODULES=... in a git worktree) go in
# RELEASE_GUARDS_CMAKE_ARGS, one argument.

set -u

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
root=${1:-$(west topdir)/build_release_guards}
mkdir -p "$root"

extra=()
if [ -n "${RELEASE_GUARDS_CMAKE_ARGS:-}" ]; then
	extra=("$RELEASE_GUARDS_CMAKE_ARGS")
fi

# promicro: control + auth wired, no MCUboot (fast to configure).
kbd=(-b promicro_nrf52840/nrf52840/uf2 "$repo/app/remappr")
kbd_args=(-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=nrf52840_test -DREMAPPR_FLASHMAP=promicro_nrf52840
	-DSB_CONFIG_REMAPPR_MCUBOOT=n)
# Mouse and joystick: the shared device runtime wires auth for them too.
mouse=(-b nrf52840dk/nrf52840 "$repo/app/remappr")
mouse_args=(-DFILE_SUFFIX=mouse -DREMAPPR_FLASHMAP=nrf52840dk
	-Dremappr_CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY=y -Dremappr_EXTRA_DTC_OVERLAY_FILE="$repo/tests/rigs/mouse/nrf52840dk.overlay")
joy=(-b nrf52840dk/nrf52840 "$repo/app/remappr")
joy_args=(-DFILE_SUFFIX=joystick -DREMAPPR_FLASHMAP=nrf52840dk
	-Dremappr_CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY=y -Dremappr_EXTRA_DTC_OVERLAY_FILE="$repo/tests/rigs/joystick/nrf52840dk.overlay")
# U5A5: MCUboot with an RSA-2048 signature, for the key checks.
u5=(-b nucleo_u5a5zj_q "$repo/app/remappr")
u5_args=(-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_u5a5
	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q)

wdt_off="$root/wdt0_disabled.overlay"
printf '&wdt0 {\n\tstatus = "disabled";\n};\n' > "$wdt_off"

pass=0
fail=0

# run <name> <expect: ok | message regex> <west args...> -- <cmake args...>
run() {
	local name=$1 expect=$2
	shift 2
	local dir="$root/$name" log="$root/$name.log" rc
	nice -n 10 west build -p always --cmake-only -d "$dir" "$@" "${extra[@]}" \
		> "$log" 2>&1
	rc=$?
	if [ "$expect" = ok ]; then
		if [ $rc -eq 0 ]; then
			echo "PASS $name (configures)"; pass=$((pass + 1))
		else
			echo "FAIL $name: expected to configure, rc=$rc ($log)"; fail=$((fail + 1))
		fi
		return
	fi
	# CMake wraps message() text, so match against the log with each run of
	# whitespace, line breaks included, folded into one space.
	if [ $rc -ne 0 ] && tr -s ' \n' '  ' < "$log" | grep -Eq "$expect"; then
		echo "PASS $name (stopped: $expect)"; pass=$((pass + 1))
		return
	fi
	echo "FAIL $name: expected to stop with /$expect/, rc=$rc ($log)"
	fail=$((fail + 1))
}

run baseline ok \
	"${kbd[@]}" -S remappr-release -- "${kbd_args[@]}"
run legacy_pairing "BT_SMP_SC_PAIR_ONLY is off" \
	"${kbd[@]}" -S remappr-ble -S remappr-release -- "${kbd_args[@]}" \
	-Dremappr_CONFIG_BT_SMP_SC_PAIR_ONLY=n
run watchdog_node_disabled "CONFIG_REMAPPR_WATCHDOG is off" \
	"${kbd[@]}" -S remappr-release -- "${kbd_args[@]}" \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE="$wdt_off"
run watchdog_off "CONFIG_REMAPPR_WATCHDOG is off" \
	"${kbd[@]}" -S remappr-release -- "${kbd_args[@]}" \
	-Dremappr_CONFIG_REMAPPR_WATCHDOG=n
run shell_on "CONFIG_SHELL is on" \
	"${kbd[@]}" -S remappr-release -- "${kbd_args[@]}" \
	-Dremappr_CONFIG_SHELL=y
run auth_off "CONFIG_REMAPPR_CONTROL_AUTH_WIRED" \
	"${kbd[@]}" -S remappr-release -- "${kbd_args[@]}" \
	-Dremappr_CONFIG_REMAPPR_CONTROL_AUTH_SVC=n
run mouse_baseline ok \
	"${mouse[@]}" -S remappr-release -- "${mouse_args[@]}"
run mouse_auth_off "CONFIG_REMAPPR_CONTROL_AUTH_WIRED" \
	"${mouse[@]}" -S remappr-release -- "${mouse_args[@]}" \
	-Dremappr_CONFIG_REMAPPR_CONTROL_AUTH_SVC=n
run joystick_baseline ok \
	"${joy[@]}" -S remappr-release -- "${joy_args[@]}"
run joystick_auth_off "CONFIG_REMAPPR_CONTROL_AUTH_WIRED" \
	"${joy[@]}" -S remappr-release -- "${joy_args[@]}" \
	-Dremappr_CONFIG_REMAPPR_CONTROL_AUTH_SVC=n
run dev_key "is the development key" \
	"${u5[@]}" -S remappr-release -- "${u5_args[@]}"
run key_in_repo "inside the firmware repository" \
	"${u5[@]}" -S remappr-release -- "${u5_args[@]}" \
	-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\""$repo/README.md"\"
run key_missing "does not exist" \
	"${u5[@]}" -S remappr-release -- "${u5_args[@]}" \
	-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\""$root/no-such-key.pem"\"

echo "$pass passed, $fail failed"
[ $fail -eq 0 ]
