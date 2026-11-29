# Tools

Standalone programs that support the driver. Everything here is either built by CMake or is a file the
guide's build needs; there are no loose scripts that must be compiled by hand.

| Tool | Purpose |
|---|---|
| `eye_placement_overlay.cpp` | **Pimax Control** - the wearing guide and the settings panel. Built as `build/pimax-control`; SteamVR launches it (see `resources/pimax-control.vrmanifest`). `--dump-art DIR` renders every composite layer and the IPD card through the app's own path, `--panel-preview FILE` paints one panel page to raw RGBA without a runtime (`PIMAX_STATUS` overrides the status file), and `--log PATH` redirects the log. There is no metrics file. |
| `guide_art.h` | The guide's state enum and layer names. The images themselves are `resources/guide/*.svg`; there is no built-in pixel fallback. |
| `svg_raster.h` | SVG to RGBA through librsvg + cairo. Note cairo's ARGB32 is premultiplied - un-premultiply on the way out or the cards come out dark. |
| `warp_compare.cpp` | Scores two distortion configurations against each other in degrees and pixels at panel resolution. The gate for every optics change, and needs no hardware. |
| `probe_distort.cpp` | Prints the warp at the centre and the four edges; the centre must land on exactly (0.5, 0.5). |
| `vr_pose_probe.cpp` | Reads the pose SteamVR believes, without needing to be worn. |
| `eye_target.cpp` | A fixation target for eye measurements: something fixed to look at while captures are taken. |
| `tobii_probe.cpp` | Speaks the eye tracker's TTP protocol directly, independent of the driver. |
| `tobii_frames.h` | Decodes the tracker's gaze frames. |
| `lens_poly_gen.py` | Regenerates the distortion polynomial samples used in `config/pimax.json`. |

## Verifying without wearing the headset

```bash
./build/pimax-control --dump-art tmp/art        # every guide layer, through the real code path
PIMAX_STATUS=stale.txt ./build/pimax-control --panel-preview tmp/page.rgba   # one panel page, offscreen
magick -size 512x512 -depth 8 rgba:tmp/art/correct.rgba tmp/art/correct.png
./build/warp_compare config/pimax.json config/pimax.json   # reports 0.000 against itself
./build/probe_distort
./build/vr_pose_probe
```

The wearing guide's own log is the fastest way to see what it decided and why:

```bash
tail -f ~/.local/share/pimax/control.log
```
