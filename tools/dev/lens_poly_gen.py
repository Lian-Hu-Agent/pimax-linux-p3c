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
"""Derive the driver's radial lens curve from Pimax's own lens polynomial.

The polynomial and the normalisation are not guesses. They are read straight out
of `libpxrcore.pi.so` (svrApiTimeWarp.cpp / svrApiCore.cpp):

    L_DoLensDistortion(float r):   return r * (K0 + K1 r + ... + K6 r^6)
    L_GetLensPolyUnitRadius():     step r from 0 in 0.01 increments until
                                   r * poly(r) >= 1.0, and return that r

so the mapping from a display radius s (0..1 across the panel's half-width) to a
view angle is

    r = s * u            u = the unit radius from the search above
    t = r * poly(r)      the sampling radius, 1.0 at the panel edge
    theta = atan(t * tan(theta_edge))

with theta_edge taken from the frustum QVR renders the same content into
(48.00 degrees horizontal for the P3B configuration).

The chromatic polynomials multiply the same radius, one per channel, with green
exactly 1.0.

This prints the `distortion` block the driver consumes, either as JSON or as a
ready-to-paste fragment, plus a short table for eyeballing.
"""

import argparse
import json
import math
import sys

LENS_K = [1.008, -0.4523, 6.69, -35.17, 93.56, -116.4, 55.93]
CHROMA = {
    "red": [0.9955, -0.0001375, -0.004346, 0.02629, -0.1252, 0.2271, -0.1474],
    "green": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
    "blue": [1.005, -0.01262, 0.1761, -0.9584, 2.504, -3.07, 1.432],
}


def poly(coeffs, r):
    return sum(k * r ** i for i, k in enumerate(coeffs))


def unit_radius(step=0.01, limit=1.49):
    """Reproduce L_GetLensPolyUnitRadius exactly, quantisation included."""
    r = 0.0
    while r <= limit:
        if r * poly(LENS_K, r) >= 1.0:
            return r
        r += step
    raise SystemExit("unit radius not found")


def angle_at(s, u, edge_deg):
    r = s * u
    return math.degrees(math.atan(r * poly(LENS_K, r) * math.tan(math.radians(edge_deg))))


def curve_points(u, edge_deg, max_s, count):
    """Angle -> percent radius, sampled evenly in screen radius.

    Up to the panel edge (s = 1) this is Pimax's polynomial exactly. Past it the
    polynomial is outside the range it was fitted for and rises so steeply that the
    warp mesh ends up sampling several times the texture radius in the corners, so
    the tail continues the slope at the edge instead - the same effect as QVR's
    L_ClampBarrelMesh, which pulls vertices back rather than trusting the curve.
    """
    points = []
    for i in range(count + 1):
        s = max_s * i / count
        if s <= 1.0:
            deg = angle_at(s, u, edge_deg)
        else:
            a1, a0 = angle_at(1.0, u, edge_deg), angle_at(1.0 - 1.0 / count, u, edge_deg)
            slope = (a1 - a0) * count
            deg = a1 + (s - 1.0) * slope
        points.append([round(deg, 4), round(100.0 * s, 4)])
    return points


def chroma_points(u, channel, edge_deg, max_s, count):
    """Percent scale on the radius, sampled at the same screen radii."""
    coeffs = CHROMA[channel]
    points = []
    for i in range(count + 1):
        s = max_s * i / count
        # Clamp at the unit radius: the chromatic polynomials are fitted over the
        # same range as the lens polynomial, and evaluating them past it turns a
        # sub-percent fringe into tens of pixels.
        r = min(s, 1.0) * u
        scale = poly(coeffs, r)
        points.append([round(angle_at(s, u, edge_deg), 4), round((scale - 1.0) * 100.0, 5)])
    return points


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--edge-deg", type=float, default=48.0,
                    help="half-FOV at the panel edge (default 48.00, from the P3B frustum)")
    ap.add_argument("--max-s", type=float, default=1.45,
                    help="farthest screen radius to tabulate; 1.414 is the panel corner")
    ap.add_argument("--points", type=int, default=24, help="samples across the curve")
    ap.add_argument("--offset-y", type=float, default=7.0,
                    help="vertical lens offset in percent (QVR gLensOffsetLeftY = 0.07)")
    ap.add_argument("--indent", type=int, default=2)
    args = ap.parse_args()

    u = unit_radius()
    green = curve_points(u, args.edge_deg, args.max_s, args.points)
    red = chroma_points(u, "red", args.edge_deg, args.max_s, args.points)
    blue = chroma_points(u, "blue", args.edge_deg, args.max_s, args.points)

    block = {
        "maxFovX": 100.0,
        "maxFovY": 100.0,
        "fovClamping": True,
        "fovZoom": 1.0,
        "flatFovZoom": 1.0,
        "offsetX": 0.0,
        "offsetY": args.offset_y,
        "chromaScale": 1.0,
        "mapSize": 2048,
        "points": green,
        "pointsRed": red,
        "pointsBlue": blue,
    }

    tan = math.tan(math.radians(args.edge_deg))
    print(f"// unit radius u = {u:.6f} (r*poly(r)=1, quantised to 0.01 as QVR does)")
    print(f"// panel edge {args.edge_deg:.2f} deg half-FOV -> {2*args.edge_deg:.2f} deg horizontal")
    print("// screen s   angle     texture radius")
    for s in (0.25, 0.5, 0.75, 1.0, 1.4142):
        r = s * u
        print(f"//   {s:6.3f}  {angle_at(s, u, args.edge_deg):7.2f}   {r*poly(LENS_K, r):8.4f}")
    if args.indent <= 0:
        print(json.dumps(block))
    else:
        print(json.dumps(block, indent=args.indent))
    return 0


if __name__ == "__main__":
    sys.exit(main())
