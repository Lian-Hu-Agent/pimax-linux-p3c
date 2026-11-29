#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# This source code was AI generated from reverse engineering closed production software from Pimax.
# They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
# while using this code. Use at your own risk. Any issue you might have with this software should not
# be reported back to Pimax, because they do not support or endorse this software. All source code is
# licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
# licence, and the author asks to be contacted before commercial distribution - a separate commercial
# licence is available if you need written consent.
# Restart the overlay apps without touching the runtime.
#
# Both the guide and the settings panel run from the same binary, and SteamVR launches them on its own
# schedule. Replacing that binary in a development loop means killing both, and nothing brings the guide
# back until SteamVR decides to - so the wearer is left without fit instructions and the panel is missing
# with no way to ask for it. This puts both back.
set -euo pipefail

restart() {
    local pids
    pids=$(for p in /proc/[0-9]*; do
        exe=$(readlink "$p/exe" 2>/dev/null || true)
        [[ "$exe" == *pimax-control ]] && echo "${p#/proc/}"
    done)
    if [[ -n "$pids" ]]; then
        # shellcheck disable=SC2086
        kill $pids 2>/dev/null || true
        sleep 1
    fi

    local bin="${PIMAX_CONTROL_BIN:-$HOME/.local/share/pimax/bin/pimax-control}"
    [[ -x "$bin" ]] || { echo "not installed: $bin" >&2; exit 1; }

    setsid "$bin" >/dev/null 2>&1 < /dev/null &
    sleep 1
    QT_QPA_PLATFORM=offscreen setsid "$bin" --panel >/dev/null 2>&1 < /dev/null &
    echo "guide and panel restarted"
}

case "${1:-restart}" in
    restart) restart ;;
    stop)
        for p in /proc/[0-9]*; do
            exe=$(readlink "$p/exe" 2>/dev/null || true)
            [[ "$exe" == *pimax-control ]] && kill "${p#/proc/}" 2>/dev/null || true
        done
        echo "stopped" ;;
    *) echo "usage: $0 [restart|stop]" >&2; exit 1 ;;
esac
