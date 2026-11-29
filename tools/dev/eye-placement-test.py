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
"""Wearing-position experiment: cue known placements and measure which numbers respond.

The point is not to assert thresholds - it is to find out, on this headset, which metric tracks
vertical placement, which tracks tilt, and how much each moves for a deliberate millimetre. Advice
thresholds get derived from what we measure here rather than guessed.

Sequence, one beep per change (4 s each):

    long tone -> wear it normally, look straight ahead
    beep 1    -> raise the headset about 1 cm on your face (front up)
    beep 2    -> drop it about 1 cm below normal (front down)
    beep 3    -> tilt it: one side up, the other down
    beep 4    -> back to your normal position
    end tone  -> done

Reads the driver's state region (shared memory, published a few times a second while streaming).
"""
import math
import os

import pimax_state
import struct
import subprocess
import sys
import time
import wave

BEEP = "/tmp/pimax-beep.wav"
TONE = "/tmp/pimax-tone.wav"
PHASE = 4.0

# Default: placement changes. "--eyes" instead moves only the eyes, which separates a true
# position guide (responds to placement, ignores gaze) from a duplicate gaze coordinate.
PHASES = ["normal", "raise", "lower", "tilt", "normal2"]
EYE_PHASES = ["straight", "eyes_left", "eyes_right", "eyes_up", "straight2"]


def write_wav(path, freq, ms, rate=48000):
    n = int(rate * ms / 1000)
    frames = bytearray()
    for i in range(n):
        env = min(1.0, i / (0.01 * rate), (n - i) / (0.01 * rate))
        frames += struct.pack("<h", int(12000 * env * math.sin(2 * math.pi * freq * i / rate)))
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))


def play(path):
    try:
        subprocess.Popen(["paplay", path], stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL).wait()
    except FileNotFoundError:
        pass


def read_metrics():
    """The newest driver state, or None when the driver is not publishing.

    Same keys as the text line this used to parse, now read straight out of the shared region.
    """
    return pimax_state.read_state()


def main():
    phases = EYE_PHASES if "--eyes" in sys.argv else PHASES
    write_wav(BEEP, 880, 90)
    write_wav(TONE, 440, 500)

    print("waiting for tracked eyes...")
    deadline = time.time() + 45
    while time.time() < deadline:
        m = read_metrics()
        if m and m.get("valid") == 1:
            break
        time.sleep(0.25)
    else:
        sys.exit("no tracked eyes - is the headset being worn and streaming?")

    samples = {name: [] for name in phases}
    play(TONE)
    host = time.time()
    for idx, name in enumerate(phases):
        if idx:
            play(BEEP)
        stop = host + PHASE * (idx + 1)
        while time.time() < stop:
            m = read_metrics()
            if m and m.get("valid") == 1:
                samples[name].append(m)
            time.sleep(0.1)
        print(f"  recorded {len(samples[name]):3d} samples for '{name}'")
    play(TONE)

    keys = ["gaze2dX", "gaze2dY", "guideX", "guideY", "midY", "midZ", "roll", "ipd"]
    print("\nphase      " + "".join(f"{k:>9}" for k in keys) + "   valid%")
    means = {}
    for name in phases:
        rows = samples[name]
        if not rows:
            print(f"{name:10s} no samples")
            continue
        means[name] = {k: sum(float(r[k]) for r in rows) / len(rows) for k in keys}
        v = 100.0 * sum(1 for r in rows if r.get("valid") == 1) / len(rows)
        print(f"{name:10s} " + "".join(f"{means[name][k]:9.2f}" for k in keys) + f"{v:8.0f}")

    if "--eyes" in sys.argv and "straight" in means:
        print("\nresponse to eye movement only (headset untouched):")
        for k in ("gaze2dX", "gaze2dY", "guideX", "guideY"):
            l = means["eyes_left"][k] - means["straight"][k]
            r = means["eyes_right"][k] - means["straight"][k]
            u = means["eyes_up"][k] - means["straight"][k]
            print(f"  {k:9s} left {l:+7.3f}   right {r:+7.3f}   up {u:+7.3f}")
        print("  -> a column that barely moves here but moved in the placement run is the guide;")
        print("     one that swings with the eyes is a gaze duplicate.")
        return
    if "normal" in means and "raise" in means and "lower" in means:
        print("\nresponse to a deliberate ~1 cm placement change:")
        for k in ("guideY", "guideX", "midY", "roll"):
            up = means["raise"][k] - means["normal"][k]
            dn = means["lower"][k] - means["normal"][k]
            print(f"  {k:9s} raise {up:+7.2f}   lower {dn:+7.2f}")
    if "tilt" in means and "normal" in means:
        print(f"  guideY tilt {means['tilt']['guideY'] - means['normal']['guideY']:+7.3f}")
        print(f"  guideX tilt {means['tilt']['guideX'] - means['normal']['guideX']:+7.3f}")


if __name__ == "__main__":
    main()
