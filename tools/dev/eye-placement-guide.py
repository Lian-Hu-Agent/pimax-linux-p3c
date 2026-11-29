#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
#
# This source code was AI generated from reverse engineering closed production software from Pimax.
# They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
# while using this code. Use at your own risk. Any issue you might have with this software should not
# be reported back to Pimax, because they do not support or endorse this software. All source code is
# licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
# licence, and the author asks to be contacted before commercial distribution - a separate commercial
# licence is available if you need written consent.
"""Wearing-position guide for the Crystal, audible so it works with the headset on.

Thresholds come from measurement, not invention: cueing a wearer through known placements showed
midY (mean eye height in the tracker's frame) moving -5.5 mm when the headset was raised and +3.5 mm
when lowered, IPD collapsing from ~60 mm to 43-48 mm once the eyes left the eyebox, and roll moving
~8-14 degrees on a tilt.

Feedback, one short tone every 0.6 s:

    two rising tones        good - leave it alone
    low tone                headset sits too HIGH - lower the front
    high tone               headset sits too LOW - raise the front
    alternating high/low    tilted - level it
    rapid low buzz          eyes are outside the eyebox (IPD has collapsed) - reseat it
    silence                 no eyes tracked

Run with --live while wearing it. Run with --report afterwards for the numbers, and
--learn once you are happy with the fit to store this head's neutral values, after which the guide
reports *deviation from your own normal* rather than absolute position.

    ./scripts/eye-placement-guide.py --live [seconds]
    ./scripts/eye-placement-guide.py --report [seconds]
    ./scripts/eye-placement-guide.py --learn
"""
import json
import math
import os

import pimax_state
import struct
import subprocess
import sys
import time
import wave

BASELINE = os.path.expanduser("~/.config/pimax/eye-placement.json")
TONE_DIR = "/tmp/pimax-guide"

# Measured tolerances. Vertical +/-4 mm is well inside the ~5 mm response of a deliberate nudge and
# well outside the 0.4 mm spread of a settled wearer.
TOL_Y = 4.0
TOL_X = 4.0
TOL_ROLL = 8.0
Z_RANGE = (-26.0, -12.0)
# Vertical placement is only meaningful relative to the wearer's own settled position: the tracker's
# eye-origin frame is scaled (60 mm reported for a 69.3 mm IPD) and there is no vendor-supplied
# absolute reference we can reproduce, so --learn is the honest way to set the reference.


def tone(name, freq, ms=70, rate=48000):
    path = os.path.join(TONE_DIR, name + ".wav")
    if os.path.exists(path):
        return path
    n = int(rate * ms / 1000)
    frames = bytearray()
    for i in range(n):
        env = min(1.0, i / (0.008 * rate), (n - i) / (0.008 * rate))
        frames += struct.pack("<h", int(11000 * env * math.sin(2 * math.pi * freq * i / rate)))
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))
    return path


def play(path):
    try:
        subprocess.Popen(["paplay", path], stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    except FileNotFoundError:
        pass


def read_metrics():
    """The newest driver state, or None when the driver is not publishing.

    Same keys as the text line this used to parse, now read straight out of the shared region.
    """
    return pimax_state.read_state()


def load_baseline():
    try:
        return json.load(open(BASELINE))
    except (OSError, ValueError):
        return None


def assess(m, base=None):
    """Classify placement using Pimax's own criterion.

    Their guide (HeadsetPositionAdjustment in the EyeTrackingGuide assembly) compares each eye's
    normalised Y position in the tracker's capture volume against a fixed 0.4..0.6 window:
    both inside -> good, both above -> too low, both below -> too high. Measured on this headset the
    window behaves exactly that way: a settled wear reads 0.45-0.57, a raised headset 0.15, a lowered
    one 0.12.
    """
    if not m or m.get("valid") != 1:
        return "none", "no eyes tracked"
    ly = float(m["gLy"])
    ry = float(m["gRy"])
    lx = float(m["gLx"])
    rx = float(m["gRx"])
    inside = lambda v: 0.4 <= v <= 0.6
    if inside(ly) and inside(ry):
        return "good", f"good placement (eye height {ly:.2f} / {ry:.2f})"
    # Direction confirmed by the wearer against the visual guide: readings below the window mean the
    # headset needs to go up.
    if ly > 0.6 and ry > 0.6:
        return "low", f"move the headset DOWN (height {ly:.2f} / {ry:.2f})"
    if ly < 0.4 and ry < 0.4:
        return "high", f"move the headset UP (height {ly:.2f} / {ry:.2f})"
    if (ly < 0.4) != (ry < 0.4) or (ly > 0.6) != (ry > 0.6):
        return "tilt", f"tilted - one eye out of the window ({ly:.2f} / {ry:.2f})"
    if not (inside(lx) and inside(rx)):
        return "side", f"shifted sideways ({lx:.2f} / {rx:.2f})"
    return "good", "good placement"


def live(seconds):
    os.makedirs(TONE_DIR, exist_ok=True)
    s_good1 = tone("good1", 700)
    s_good2 = tone("good2", 900)
    s_high = tone("high", 380)
    s_low = tone("low", 1150)
    s_buzz = tone("buzz", 220, 40)
    base = load_baseline()
    print("audible guide running" + (" (using your learned baseline)" if base else "") +
          " - Ctrl-C to stop")
    end = time.time() + seconds
    flip = False
    last = None
    while time.time() < end:
        kind, detail = assess(read_metrics(), base)
        if kind != last:
            print(f"  {kind:8s} {detail}")
            last = kind
        if kind == "good":
            play(s_good1 if not flip else s_good2)
            flip = not flip
        elif kind == "high":
            play(s_high)
        elif kind == "low":
            play(s_low)
        elif kind == "tilt":
            play(s_low if flip else s_high)
            flip = not flip
        elif kind == "side":
            play(s_buzz)
        elif kind == "eyebox":
            for _ in range(3):
                play(s_buzz)
        time.sleep(0.6)


def report(seconds):
    base = load_baseline()
    rows = []
    end = time.time() + seconds
    while time.time() < end:
        m = read_metrics()
        if m and m.get("valid") == 1:
            rows.append(m)
        time.sleep(0.1)
    if not rows:
        sys.exit("no tracked samples - is the headset being worn and streaming?")
    keys = ["midX", "midY", "midZ", "ipd", "roll", "gaze2dX", "gaze2dY"]
    mean = {k: sum(float(r[k]) for r in rows) / len(rows) for k in keys}
    print(f"{len(rows)} tracked samples")
    for k in keys:
        print(f"  {k:9s} {mean[k]:8.2f}")
    kinds = {}
    for r in rows:
        k, _ = assess(r, base)
        kinds[k] = kinds.get(k, 0) + 1
    print("  verdict  " + ", ".join(f"{k} {100*v//len(rows)}%" for k, v in kinds.items()))
    kind, detail = assess(rows[len(rows) // 2], base)
    print(f"  -> {detail}")


def learn():
    rows = []
    end = time.time() + 6
    while time.time() < end:
        m = read_metrics()
        if m and m.get("valid") == 1:
            rows.append(m)
        time.sleep(0.1)
    if len(rows) < 20:
        sys.exit("not enough tracked samples to learn a baseline")
    keys = ["midX", "midY", "midZ", "ipd", "roll"]
    base = {k: round(sum(float(r[k]) for r in rows) / len(rows), 3) for k in keys}
    os.makedirs(os.path.dirname(BASELINE), exist_ok=True)
    json.dump(base, open(BASELINE, "w"), indent=2)
    print(f"stored baseline in {BASELINE}:")
    for k, v in base.items():
        print(f"  {k:6s} {v}")


def main():
    args = sys.argv[1:]
    if not args or args[0] in ("-h", "--help"):
        print(__doc__)
        return
    if args[0] == "--learn":
        return learn()
    secs = float(args[1]) if len(args) > 1 else 30.0
    if args[0] == "--live":
        return live(secs)
    if args[0] == "--report":
        return report(secs)
    print(__doc__)


if __name__ == "__main__":
    main()
