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
# Attach the compositor upload tracer to a *running* SteamVR.
#
# This does not start SteamVR: vrcompositor is launched by SteamVR itself, and starting SteamVR as
# root would leave root-owned processes behind. Start SteamVR normally, then run this.
#
#   # terminal 1 (as you): start SteamVR if it is not up
#   ~/.steam/steam/steamapps/common/SteamVR/bin/vrmonitor.sh &
#
#   # terminal 2: attach and watch (Ctrl-C detaches without killing SteamVR)
#   sudo ./scripts/trace-compositor.sh
set -uo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
script="$here/tools/trace_compositor_uploads.gdb"
if [[ ! -f "$script" ]]; then
    echo "missing $script" >&2
    echo "The gdb trace script was a one-off and is not tracked; docs/DISPLAY.md records what it found." >&2
    exit 1
fi

pid="$(pgrep -x vrcompositor | head -1)"
if [[ -z "$pid" ]]; then
    echo "SteamVR's compositor is not running."
    echo
    echo "Start SteamVR first, as your normal user (not root):"
    echo "  ~/.steam/steam/steamapps/common/SteamVR/bin/vrmonitor.sh >/dev/null 2>&1 &"
    echo
    echo "Give it ~30 seconds to bring up the headset, then run this again."
    exit 1
fi

if [[ $EUID -ne 0 ]]; then
    echo "Attaching needs ptrace, so this part needs root:"
    echo "  sudo $0 $*"
    exit 1
fi

[[ -f "$script" ]] || { echo "missing $script"; exit 1; }

echo "attaching to vrcompositor pid $pid"
echo "the trace file is worth keeping: redirect with > tmp/upload_trace.txt if you want a copy"
exec gdb -p "$pid" -x "$script" -batch
