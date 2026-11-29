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
# Measure controller pose jitter as both the headset sends it and as SteamVR sees it.
#
# Run with the controllers awake and completely still (rest them on the desk). The point of
# comparing the two halves is that they measure different things: the raw side is the device's
# SLAM noise, the SteamVR side also includes whatever our velocity estimate lets the runtime
# predict. A large gap between them means the prediction is amplifying our noise, not that the
# tracking is bad.
set -uo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
seconds="${1:-15}"

if pgrep -x vrcompositor >/dev/null; then :; else
    echo "SteamVR does not appear to be running (no vrcompositor). Start it first." >&2
    exit 1
fi

for tool in "$here/tmp/ctrlquant" "$here/tmp/jitter"; do
    if [[ ! -x "$tool" ]]; then
        echo "missing scratch binary $tool" >&2
        echo "This script used two one-off capture programs that are not tracked in the repository." >&2
        echo "The measurements they produced are in docs/CONTROLLERS.md; rebuild the tools from that" >&2
        echo "description if the experiment needs repeating." >&2
        exit 1
    fi
done

raw="$(mktemp)"
"$here/tmp/ctrlquant" "$seconds" >"$raw" 2>/dev/null &
raw_pid=$!
"$here/tmp/jitter" 2>&1 | tail -9
wait "$raw_pid" 2>/dev/null

if [ -s "$raw" ]; then
    python3 - "$raw" "$seconds" <<'PY'
import sys
rows = [l.split() for l in open(sys.argv[1])]
def hf_rms(v, win=50):
    out = []
    for i in range(len(v)):
        seg = v[max(0, i - win // 2):i + win // 2]
        m = sum(seg) / len(seg)
        out.append(v[i] - m)
    return (sum(x * x for x in out) / len(out)) ** 0.5 if out else 0.0
print("\nraw device data (what the headset itself reports):")
for hand, label in (('0', 'left'), ('1', 'right')):
    R = [r for r in rows if r[0] == hand]
    if not R:
        print(f"  {label}: no samples")
        continue
    parts = [f"{ax} {hf_rms([float(r[i]) for r in R]):.3f} mm"
             for i, ax in zip((1, 2, 3), 'xyz')]
    hz = len(R) / float(sys.argv[2])
    print(f"  {label}: (n={len(R)}, {hz:.0f} Hz) "
          + "  ".join(parts))
PY
fi
rm -f "$raw"
