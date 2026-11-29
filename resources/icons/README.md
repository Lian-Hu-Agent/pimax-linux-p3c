# Status-window icons

The images the SteamVR status window shows beside each device: ready, searching, off, error and so on.
They are declared in `resources/driver.vrresources`, keyed by device class — `HMD`, `LeftController`,
`RightController` — which is the same structure Valve's `indexcontroller` driver uses for its two hands.

## Provenance

The controller art is Pimax's own, taken unmodified from a Pimax Play installation at
`SteamVRSupport/drivers/aapvr/resources/icons/` (`crystal_controller_status_*.png|gif`). It is their work,
not ours. The headset art comes from the same place.

Neither `aapvr` nor Pimax's `driver.vrresources` distinguishes the hands: both controllers alias one
`CrystalController` icon set, so a left and a right controller look identical in the status window.

## Left and right

`left_controller_status_*` are those Pimax images **byte for byte**. `right_controller_status_*` are the
same images mirrored horizontally, which follows the convention Valve uses for the Index controllers —
the ring sits on the outside of the hand, so the left icon has it on the left and the right icon on the
right. The left-handed chirality is the one Pimax drew.

To redo the mirroring if the art is ever replaced:

```python
from PIL import Image, ImageSequence
for state in ("off", "ready", "ready_alert", "ready_low", "error"):
    Image.open(f"left_controller_status_{state}.png").transpose(Image.FLIP_LEFT_RIGHT) \
        .save(f"right_controller_status_{state}.png")
for state in ("searching", "searching_alert"):
    im = Image.open(f"left_controller_status_{state}.gif")
    frames = [f.convert("RGBA") for f in ImageSequence.Iterator(im)]
    flipped = [f.transpose(Image.FLIP_LEFT_RIGHT) for f in frames]
    flipped[0].save(f"right_controller_status_{state}.gif", save_all=True,
                    append_images=flipped[1:],
                    duration=[f.info.get("duration", 100) for f in ImageSequence.Iterator(im)],
                    loop=im.info.get("loop", 0))
```

Icons are 32×32 (Valve's are the same size; SteamVR looks for a `_2x` variant first and falls back to
these). `DeviceStandby` maps to the `off` image, as Valve's own driver does — there is no separate standby
art.
