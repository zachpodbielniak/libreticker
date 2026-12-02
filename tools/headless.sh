#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# headless.sh - run a command inside a private, headless gowl compositor,
# so GTK windows (tests, screenshots) never reach the desktop.
#
# The compositor runs on wlroots' headless backend with the pixman
# renderer in a fresh, short XDG_RUNTIME_DIR, under a private D-Bus
# session. The bus itself is started without the person's display or
# runtime directory, so a service it activates cannot reach their session
# either; GTK is also told not to ask for portals, gvfs or the
# accessibility bus, so normally none is activated. Windows float, so one
# keeps the size it asks for (--size); GTK draws with its software
# renderer. Everything is torn down when the command ends; the script
# exits with the command's status.

set -euo pipefail

usage () {
	cat <<'EOF'
Usage: tools/headless.sh [--help] [--license] COMMAND [ARGS...]

Runs COMMAND inside a private, headless gowl Wayland compositor with its
own D-Bus session. Exits with COMMAND's status, or 77 when gowl (or
dbus-run-session) is not installed.

Examples:
  tools/headless.sh build/release/libreticker-gtk --demo --page dashboard:income \
      --size 1600x1000 --screenshot income.png
  tools/headless.sh build/release/tests/test-gtk
EOF
}

license () {
	cat <<'EOF'
headless.sh is part of libreticker.

This program is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License as published by
the Free Software Foundation, either version 3 of the License, or (at your
option) any later version.

This program is distributed in the hope that it will be useful, but
WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public
License for more details: <https://www.gnu.org/licenses/agpl-3.0.html>.
EOF
}

gowl_pid=""

# stops the compositor (the EXIT trap calls it)
# shellcheck disable=SC2329
stop_gowl () {
	if [[ -n "${gowl_pid}" ]]
	then
		kill "${gowl_pid}" 2>/dev/null || true
		wait "${gowl_pid}" 2>/dev/null || true
	fi
}

# inside the private bus: starts the compositor in $XDG_RUNTIME_DIR, waits
# for it, runs the command against it
inner () {
	local run="${XDG_RUNTIME_DIR}"
	local socket=""
	local status=0
	local i

	WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
		gowl --no-c-config --no-yaml-config >"${run}/gowl.log" 2>&1 &
	gowl_pid=$!
	trap stop_gowl EXIT

	# wait (up to ten seconds) for its Wayland and IPC sockets
	for (( i = 0; i < 100; i++ ))
	do
		socket="$(find "${run}" -maxdepth 1 -name 'wayland-[0-9]*' ! -name '*.lock' -printf '%f\n' | head -n 1)"
		if [[ -n "${socket}" && -S "${run}/gowl.sock" ]]
		then
			break
		fi
		if ! kill -0 "${gowl_pid}" 2>/dev/null
		then
			echo 'headless.sh: gowl did not start:' >&2
			cat "${run}/gowl.log" >&2
			exit 1
		fi
		sleep 0.1
	done
	if [[ -z "${socket}" ]]
	then
		echo 'headless.sh: gowl gave no Wayland socket in ten seconds' >&2
		exit 1
	fi

	# windows float: they keep the size they ask for
	gowl-msg -S "${run}/gowl.sock" -c layout.set name=float >/dev/null 2>&1 || true

	WAYLAND_DISPLAY="${socket}" "$@" || status=$?
	exit "${status}"
}

main () {
	local run
	local status=0

	if [[ $# -lt 1 ]]
	then
		usage >&2
		exit 2
	fi
	case "${1}" in
		-h|--help)
			usage
			exit 0
			;;
		--license)
			license
			exit 0
			;;
		--inner)
			shift
			inner "$@"
			;;
	esac

	if ! command -v gowl >/dev/null 2>&1 || ! command -v dbus-run-session >/dev/null 2>&1
	then
		echo 'headless.sh: gowl and dbus-run-session are needed to run GTK without a desktop' >&2
		exit 77
	fi

	# a short runtime directory: a Wayland socket path must fit 108 bytes
	run="$(mktemp -d /tmp/ltk-headless.XXXXXX)"
	chmod 700 "${run}"

	# the bus, and all it starts, see only the private session
	env -u WAYLAND_DISPLAY -u DISPLAY -u GOWL_SOCKET -u DBUS_SESSION_BUS_ADDRESS \
		XDG_RUNTIME_DIR="${run}" \
		GDK_BACKEND=wayland \
		GSK_RENDERER=cairo \
		GDK_DEBUG=no-portals \
		GTK_USE_PORTAL=0 \
		ADW_DISABLE_PORTAL=1 \
		GIO_USE_VFS=local \
		GTK_A11Y=none \
		NO_AT_BRIDGE=1 \
		LIBRETICKER_HEADLESS=1 \
		dbus-run-session -- "${BASH_SOURCE[0]}" --inner "$@" || status=$?
	rm -rf "${run}"
	exit "${status}"
}

main "$@"
