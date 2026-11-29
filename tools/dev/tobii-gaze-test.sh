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
# Bring the eye tracker up and capture gaze, surviving unplug/replug of the headset cable.
#
# The headset's USB cable has to be unplugged to put the headset on, which removes the tracker
# from the bus. This loop keeps re-enabling it and re-subscribing whenever it appears, so a
# wearing session is captured whenever it happens.
#
#   ./scripts/tobii-gaze-test.sh [per-attempt-seconds] [total-seconds]
set -u
cd "$(dirname "$0")/../.."
per=${1:-3}
total=${2:-900}
end=$(( $(date +%s) + total ))
attempt=0

tracker_present() {
    for d in /sys/bus/usb/devices/*; do
        [ -r "$d/idVendor" ] || continue
        [ "$(cat "$d/idVendor" 2>/dev/null)" = "2104" ] && return 0
    done
    return 1
}

echo "watching for the headset + tracker for ${total}s"
while [ "$(date +%s)" -lt "$end" ]; do
    if ! ./build/pimax-probe info >/dev/null 2>&1; then
        sleep 2
        continue
    fi
    if ! tracker_present; then
        ./build/pimax-probe ioctl setTobiiEyeDeviceEnable 1 >/dev/null 2>&1
        for _ in $(seq 1 10); do
            tracker_present && break
            sleep 1
        done
    fi
    if tracker_present; then
        attempt=$((attempt + 1))
        echo "=== attempt $attempt at $(date +%H:%M:%S) ==="
        ./build/tobii_probe subs "$per" 0x505 0x509 0x50b 0x511
    fi
    sleep 1
done
echo "done after $attempt attempts"
