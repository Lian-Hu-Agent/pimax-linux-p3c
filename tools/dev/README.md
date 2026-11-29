# Developer-only tools

None of these are installed by `scripts/install.sh`, built by CMake, or needed by a wearer. They are
kept because each one produced a measurement recorded in `docs/`, and re-running it is faster than
re-deriving the method.

| file | what it is for |
|---|---|
| `eye-placement-guide.py` | audible wearing-position guide, for cueing known placements |
| `eye-placement-test.py` | the cue/measure experiment behind the placement thresholds |
| `eye-placement-overlay.sh` | restarts the guide across SteamVR restarts during development |
| `eye-wear-test.sh` | logs wear-latch transitions over a timed session |
| `measure-jitter.sh` | controller pose jitter, raw from the headset against what SteamVR sees |
| `tobii-gaze-test.sh` | re-arms and re-subscribes the tracker across unplug/replug |
| `trace-compositor.sh` | attaches the compositor upload tracer to a running SteamVR (needs root) |
| `pimax-lens-mode.sh` | flips distortion/chroma/offset keys while tuning optics |
| `lens_poly_gen.py` | regenerates the polynomial samples that became `config/pimax.json` |

They assume they are run from the repository root (`./tools/dev/<name>`), because that is where
`build/` and `config/` are.
