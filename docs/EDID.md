# The EDID override (non-desktop HMD flag)

The Crystal's EDID has no Microsoft HMD vendor block, so Linux treats the headset
as an ordinary monitor: it shows up on the desktop, and Wayland may try to drive it
as a screen. The fix is an EDID override that appends that block and clears the
YCbCr modes.

The override is written to **debugfs**, which is why it survives until the next
reboot and no longer:

```
/sys/kernel/debug/dri/<card>/<connector>/edid_override
```

## It is applied automatically

This is not something you run. `scripts/99-pimax-edid.rules` fires on the headset's USB `add` event and
asks systemd for `pimax-edid-fix.service`, which runs `pimax-probe edidfix --apply`. The tool decides
whether anything is needed - it asks the patcher for the EDID it *would* write and compares that with what
the kernel currently reports - so a correct override costs nothing and does not reset the headset.

There is deliberately **no "once per boot" marker**. The override is volatile and can be lost after it was
applied: a re-enumeration, a compositor restart, a mode reset. A marker would then leave the headset
enumerating as a plain monitor for the rest of the session with nothing willing to fix it. Re-running is
safe because the comparison gates it, and a unit that refinds nothing to do is a no-op - which is also why
it cannot loop on the reset it performs.

The unit needs one thing: the probe at `/usr/local/bin/pimax-probe`, which
`./scripts/install.sh --system` puts there. There is no other dependency - the EDID work is inside the
binary.

Check what the automation last did:

```sh
systemctl status pimax-edid-fix --no-pager
journalctl -u pimax-edid-fix -n 20
```

## What the patch actually is

Three edits, and nothing else:

| edit | bytes |
|---|---|
| append the Microsoft HMD vendor block | a CTA data block `75 5C 12 CA 02 07 00…`, appended to the data-block collection, with the block's DTD offset moved past it |
| clear the YCbCr flags | CTA extension byte 3, bits 4 (4:2:2) and 5 (4:4:4) |
| correct a DisplayID checksum | the last byte of a `0x70` extension block |

That is the whole transformation, and it is implemented in `src/edid/EdidPatch.cpp`, so **no external
patcher is needed**. It was originally written by
[edid-json-tools](https://github.com/rpavlik/edid-json-tools) as `patch_edid -d -m -y`; the C++ is a port of
that, and the two are compared against each other:

```sh
pimax-probe edidfix --selftest      # byte-identical to the reference, when it is installed
pimax-probe selftest               # offline: block added, checksums valid, idempotent
```

`--tool /path/to/patch_edid` still runs the reference implementation instead, which is how a disagreement
would be investigated. `$PIMAX_PATCH_EDID` does the same.

## Checking, or applying, by hand

```sh
# check only - no root needed, safe to run any time
pimax-probe edidfix

# apply and reset the headset so it re-reads the EDID
sudo pimax-probe edidfix --apply
```

`edidfix` exits `0` when the override is already active, `3` when it is missing
(check mode) and `2` when applying was requested without root. That makes it
usable from scripts.

## How the check works

It runs the patch to produce the EDID it *would* write - entirely in memory, no output file and no root -
and compares it byte for byte with what the kernel currently reports in
`/sys/class/drm/<card>-<connector>/edid`. That comparison is what decides whether anything is applied, so
an already-correct EDID costs nothing and is never re-written.

This has three useful properties:

- it inherits the patcher's own logic, so if the fix set changes the check follows
  automatically;
- it distinguishes "no override" from "override applied but not yet re-read";
- the comparison direction is safe - writing our own EDID rewriting code would put
  a display-mode bug between us and a working tool.

## Only a Pimax headset is ever touched

The override is per **connector**, and the connector suffix is not stable across boots - it follows whatever
port the headset is on. Two things follow from that, and both are enforced:

- **The display is identified by its own EDID, never by port or name.** A candidate is accepted only when
  its EDID declares vendor `'PVR'` (PNP id `0x42D2`, Pimax VR's own registration) **and** a monitor name
  beginning `Pimax`. Both are read from the display, so a different monitor plugged into the port the
  headset used last time is simply not a candidate. `edidfix` prints the identity it found:
  `vendor 'PVR' (PNP 0x42D2), monitor 'Pimax', product 0x1019`.
- **The write re-checks immediately before touching debugfs.** Between the scan and the write the headset
  can be unplugged and something else attached to the same port, at which point the override would land on
  that other display. The command re-reads the connector, requires it to still identify as a Pimax headset,
  and requires its EDID to be byte-identical to the one the patch was computed from. Otherwise it refuses:
  `refusing to write: ... the display was replaced`.

### Moving the headset to another port

Nothing breaks and nothing needs configuring: the connector is found by the display's identity, so the
next plug-in discovers the new port and the udev rule re-applies the override there.

What does need attention is the **old** port. The override is per connector and stays installed until
reboot or until it is reset, so a different monitor plugged into the port the headset used to occupy would
inherit the patched EDID, show the wrong modes, and - because `sysfs` reports the overridden EDID - even
claim to be a Pimax headset. Two things follow:

- `pimax-probe edidfix --clear` (root) removes the override from every connector that reports one, so the
  displays go back to their own EDIDs. Run it after moving the headset, or before plugging anything else
  into the old port.
- The apply path refuses to write unless the headset is **on USB** (`34a4:0012`). A connector reporting a
  Pimax EDID is not evidence of a headset, precisely because a leftover override produces exactly that.

The self-test covers the identification rules: vendor `PVR` with monitor `Pimax` is accepted; a `Pimax`
name from another vendor, another `PVR` display, and a blob without an EDID header are all rejected. `--wait N` retries for N seconds, because the EDID is not
readable the instant the device appears.

## Why the headset has to be reset

Linux can be asked to re-read an EDID through `trigger_hotplug`, but NVIDIA's KMS does not provide that
node. The headset is therefore reset instead (HID feature report `0xFA`), which drops and re-enumerates the
display. `--no-reset` skips
that step if you would rather power-cycle by hand.

## Re-applying when the headset appears

`scripts/pimax-edid-fix.service` and `scripts/99-pimax-edid.rules` do this automatically, and
`./scripts/install.sh --system` installs both of them along with the probe they point at, then reloads udev
and systemd. One command, and the paths in the unit are the paths that were just installed:

```sh
./scripts/install.sh --system      # prompts for sudo
```

The service runs as root only because the debugfs write is root-only. It needs no external tool.

The udev rule does the triggering: on `ACTION=="add"` for this device it asks systemd for the unit, so the
fix runs when the headset enumerates — the first time it appears after a reboot, or whenever it is plugged
in later — rather than on a boot timer. The unit decides whether anything is needed, so an already-correct
EDID costs nothing and does not reset the headset.

There is no `ConditionPathExists=!/run/...` marker. The unit re-runs whenever the device enumerates,
because the override can be lost after it was applied; `pimax-probe edidfix` compares the kernel's
current EDID with the patched one and only resets the headset when they differ, which also breaks the
re-enumerate -> trigger -> re-enumerate loop a marker was meant to prevent.

## Known limits

- The patch is a port of edid-json-tools' `patch_edid -d -m -y`, not an independent interpretation of the
  EDID spec. If that project changes what it writes, this will not follow it - which is what `edidfix
  --selftest` is for: it compares the two and reports the first differing byte.
- The override is per-connector. Moving the headset to another port re-does the
  detection, which is fine, but the debugfs override does not follow it.
