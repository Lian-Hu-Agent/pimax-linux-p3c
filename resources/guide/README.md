# Guide art

Hand-drawn SVG, 512x512, rendered with librsvg at startup. The card is a **composite** built from layers, and
the files are named by layer rather than by message:

| layer | files | moves? |
|---|---|---|
| backdrop | `head.svg` | no |
| element | `headset.svg` | **yes** - travels with the measured position |
| ring | `correct-ring.svg`, `move-ring.svg`, `waiting-ring.svg` | no |
| overlay | `correct-overlay.svg`, `nudge-up-overlay.svg`, `nudge-down-overlay.svg`, `move-up-overlay.svg`, `move-down-overlay.svg`, `waiting-overlay.svg` | yes, except waiting |

The headset and the stage overlay share one offset, so they always agree. The waiting overlay is anchored at
zero on purpose: with no eyes there is no position to follow, and following the last known one makes the
indicator twitch on noise.

`-ring` and `-overlay` are separate files because they belong to different stages: the ring says *whether* the
fit is right, the overlay says *what to do about it*.

**A missing graphic draws a red box.** There is no built-in fallback art on purpose: a card that quietly shows
the previous design is worse than one that says, visibly, that its file is gone. The log names the file, and
`--dump-art` renders exactly what the wearer would see, placeholders included.
