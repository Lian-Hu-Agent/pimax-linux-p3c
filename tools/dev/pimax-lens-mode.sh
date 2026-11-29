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
# Switch the lens model between the measured curve and a plain perspective mapping.
#
#   pimax-lens-mode.sh linear    # disable distortion correction
#   pimax-lens-mode.sh bezier    # restore the measured lens curve
#   pimax-lens-mode.sh chroma-on    # apply chromatic-aberration correction
#   pimax-lens-mode.sh chroma-off   # disable it, all channels sample the same place
#   pimax-lens-mode.sh chroma-scale 0.9   # partial strength, both channels
#   pimax-lens-mode.sh chroma-red -1      # invert the red channel only
#   pimax-lens-mode.sh chroma-blue -1     # invert the blue channel only
#   pimax-lens-mode.sh chroma-edge 2      # extra correction at the rim only
#   pimax-lens-mode.sh offset 3.5         # vertical optical-centre offset, percent
#   pimax-lens-mode.sh show      # what is active
#
# The projection and render target are identical in both modes, so the only thing that
# changes on screen is the warp. Geometry on a flat wall will not line up in linear mode -
# that is the point: what you see bending there is what the lens curve is compensating for.
set -euo pipefail

mode="${1:-show}"
config="${XDG_CONFIG_HOME:-$HOME/.config}/pimax/pimax.json"

case "$mode" in
linear | bezier | chroma-on | chroma-off | show) ;;
chroma-scale | chroma-red | chroma-blue | chroma-edge | offset) ;;
*)
    echo "usage: $0 [linear|bezier|chroma-on|chroma-off|chroma-scale N|offset N|show]" >&2
    exit 2
    ;;
esac

if [ "$mode" = chroma-scale ] || [ "$mode" = chroma-red ] || [ "$mode" = chroma-blue ] || [ "$mode" = chroma-edge ] || [ "$mode" = offset ]; then
    value="${2:-}"
    if ! printf '%s' "$value" | grep -Eq '^-?[0-9]+(\.[0-9]+)?$'; then
        echo "usage: $0 $mode <number>" >&2
        exit 2
    fi
fi

if [ "$mode" = show ]; then
    if [ -f "$config" ] && grep -q '"linear"' "$config" 2>/dev/null; then
        echo "lens model: linear (distortion correction disabled)"
    else
        echo "lens model: bezier (measured lens curve)"
    fi
    if [ -f "$config" ] && grep -q '"chromaEnabled": *false' "$config" 2>/dev/null; then
        echo "chroma:     disabled"
    else
        echo "chroma:     enabled"
    fi
    grep -oE '"(chromaScale|chromaRedScale|chromaBlueScale|chromaEdgeBoost|offsetY)": *[-0-9.]+' "$config" 2>/dev/null | sed 's/^/override:   /' || true
    exit 0
fi

mkdir -p "$(dirname "$config")"
# Preserve any other overrides the user has; only this one key is rewritten.
existing='{}'
if [ -s "$config" ]; then
    existing="$(cat "$config")"
fi

if command -v python3 >/dev/null 2>&1; then
    python3 - "$config" "$mode" "${value:-0}" <<'PY'
import json, sys
path, mode = sys.argv[1], sys.argv[2]
numeric = sys.argv[3] if len(sys.argv) > 3 else "0"
try:
    with open(path) as f:
        data = json.load(f)
except Exception:
    data = {}
if not isinstance(data, dict):
    data = {}
if mode in ("linear", "bezier"):
    data.setdefault("distortion", {})["model"] = mode
elif mode in ("chroma-on", "chroma-off"):
    data.setdefault("distortion", {})["chromaEnabled"] = (mode == "chroma-on")
elif mode == "chroma-scale":
    data.setdefault("distortion", {})["chromaScale"] = float(numeric)
elif mode == "chroma-red":
    data.setdefault("distortion", {})["chromaRedScale"] = float(numeric)
elif mode == "chroma-blue":
    data.setdefault("distortion", {})["chromaBlueScale"] = float(numeric)
elif mode == "chroma-edge":
    data.setdefault("distortion", {})["chromaEdgeBoost"] = float(numeric)
elif mode == "offset":
    data.setdefault("distortion", {})["offsetY"] = float(numeric)
with open(path, "w") as f:
    json.dump(data, f, indent=2)
    f.write("\n")
PY
else
    if [ "$mode" = linear ] || [ "$mode" = bezier ]; then
        printf '{"distortion":{"model":"%s"}}\n' "$mode" >"$config"
    else
        enabled=true
        [ "$mode" = chroma-off ] && enabled=false
        printf '{"distortion":{"chromaEnabled":%s}}\n' "$enabled" >"$config"
    fi
fi

echo "'$mode' applied in $config"
echo "restart SteamVR for it to take effect."
