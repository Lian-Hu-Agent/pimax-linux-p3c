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
# Keep the wearing-position overlay alive across SteamVR restarts.
#
# The overlay hides itself when no eyes are tracked, so this can simply run all the time: it appears
# when the headset is put on and disappears when it comes off. Restarting it whenever vrserver goes
# away keeps the overlay handle valid across SteamVR sessions.
set -u
cd "$(dirname "$0")/../.."
while true; do
    if ! pgrep -x vrserver >/dev/null 2>&1; then
        sleep 2
        continue
    fi
    # Arguments pass straight through, so --window / --stable / --no-ipd can be used here.
    if [[ -x ./build/pimax-control ]]; then
        ./build/pimax-control "$@"
    else
        ./build/eye_placement_overlay "$@"
    fi || true
    sleep 2
done
