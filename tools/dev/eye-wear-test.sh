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
# One-shot eye tracking wear test: make sure the tracker is exposed and streaming, then report what
# the driver publishes over the next N seconds. Run it, then put the headset on.
#
#   ./scripts/eye-wear-test.sh [seconds]
set -u
cd "$(dirname "$0")/../.."
secs=${1:-20}

echo "1. asking the headset to expose the eye tracker"
./build/pimax-probe ioctl setTobiiEyeDeviceEnable 1 >/dev/null 2>&1 || true
for _ in $(seq 1 10); do
    lsusb | grep -qi 2104 && break
    sleep 1
done
lsusb | grep -i 2104 || echo "   (tracker not on the bus - is the headset plugged in?)"

echo "2. watching the driver log for ${secs}s"
log="${XDG_CONFIG_HOME:-$HOME/.local/share}/Steam/logs/vrserver.txt"
end=$(( $(date +%s) + secs ))
start_line=$(wc -l < "$log" 2>/dev/null || echo 0)
while [ "$(date +%s)" -lt "$end" ]; do sleep 1; done
tail -n +$((start_line + 1)) "$log" | grep -i "eye tracking: valid" | tail -40

echo "3. summary"
tail -n +$((start_line + 1)) "$log" | grep -i "eye tracking: valid" | awk '
    /valid=1/ {v++}
    {n++}
    END { if (n) printf "   %d of %d samples tracked\n", v+0, n; else print "   no samples seen" }'
