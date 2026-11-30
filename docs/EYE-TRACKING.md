# Eye tracking

The Crystal's integrated Tobii tracker works. The driver brings it onto the PC's USB bus, runs a full TTP
session against it, publishes gaze to SteamVR at the tracker's 120 Hz, and uses it to drive the wearing
guide and automatic IPD.

Getting there was not straightforward — the tracker is invisible until the headset is asked to expose it,
the stream does not start until a specific sequence of subscriptions is sent, and two of those commands
silently do nothing in the obvious-but-wrong form. This document records the working protocol and the
measurements behind the axis mapping and the acceptance criterion, so none of it has to be re-derived.

## 1. Getting the tracker onto the bus

The tracker is **not** a permanent USB function of the headset. It appears only when the headset is
asked, over the ordinary `0x1C` HID ioctl channel:

```
pimax-probe ioctl setTobiiEyeDeviceEnable 1      -> reply 'true'
```

It then enumerates as:

```
2104:0220  Tobii AB  EyeChip  serial VRD02-P30100P201380XXXXXX
```

The serial embeds the headset's own serial, so the tracker is bound to the headset it was sold with.
Disabling with `... 0` removes it again.

**The enable is re-asserted whenever the device is missing.** A headset reset clears the USB mux, so
the tracker detaches - and the driver's reader thread stays "running" throughout, retrying an absent
device, which is why nothing used to notice. Eye tracking then stayed dead until someone sent the ioctl
by hand. The driver now treats the tracker's presence as its own signal: if the device has not been seen
for two seconds, it re-sends the enable, starting at the configured `retryMs` and backing off to 30 s
while it stays away, so a headset without eye-tracking hardware does not collect an ioctl for the life
of the session.

What counts as presence took two corrections, both found on hardware:

- **An open link is not evidence.** The reader thread loops while attached, and an idle tracker (streaming
  suspended because the headset is not worn) times out forever - so refreshing the timestamp in the loop
  marked a detached device as present, and the re-assert never fired.
- **A timeout is not an error.** `USBDEVFS_BULK` reports `ETIMEDOUT` as `-1`, exactly like a dead
  descriptor. Only `errno` separates them; treating every `-1` as a fault made the reader tear down a
  healthy idle link about once a second.

So presence comes from actual traffic, or - while nothing is arriving - from a sysfs enumeration check at a
walking pace (every 2 s). `ENODEV`/`ENXIO`/`ESHUTDOWN` clear it immediately; a stalled endpoint does not,
because the device is still there. Verified by turning the mux off under a running driver (`setTobiiEyeDeviceEnable 0`):
`read failed (Cannot send after transport endpoint shutdown)` → `device absent, re-asserted the enable` →
`session up` 3.0 s later, with nobody sending the ioctl by hand, and again through a real `0xFA` headset reset.

Specs: vendor class interface with three bulk endpoints (`0x04` and `0x05` out, `0x83` in). Only
`0x05` accepts writes; `0x04` returns an error. High speed, 512-byte packets.

Note it appears on the *USB 2.0 hub* (bus 003) rather than the headset's own bus (004), so the
headset stays fully functional while the tracker is exposed — this is a mux of the tracker's own USB
lines, not a takeover of the headset link.

## 2. How Pimax does it (from the Windows stack)

- Pimax Play's eye-tracking checkbox writes config `piplay_enable_eye_tracking` and calls
  `launcher.exe PiServiceLauncher sendCommand active_tobii_runtime`.
- `PiPlayService.exe` translates an `eye_tracking` config write into exactly the HID ioctl above
  (`FUN_1401c5610` in `PiPlayService.exe`). Nothing more is sent to the headset.
- `PiServiceLauncher.exe` installs and starts a Windows service: *Tobii VR4PIMAXP3B Platform
  Runtime*, from `Runtime/EyeTrackingServer/platform_runtime/platform_runtime_VR4PIMAXP3B_service.exe`.
- That service is Tobii's own engine ("castor"). It opens the device over WinUSB, and serves gaze to
  clients (`tobii_stream_engine.dll` inside `pi_server.exe`) over named pipes.
- `pi_server.exe` exposes it as an eye-tracking component; `driver_aapvr.dll` only calls
  `CreateEyeTrackingComponent`, so the driver itself does no tracking work.

The engine carries an embedded algorithm image: `$ALGOBOX_VERSION 591247cca8-QuietOarfis$`.

### Confirmed from a real Windows session log

`C:\ProgramData\Tobii\Tobii Platform Runtime\VR4PIMAXP3B\pr_log0.txt` (on the Windows partition)
shows a working session against a headset of this model:

```
Embedded version: 591247cca8, device version: 591247cca8     <- versions match: no firmware upload
Using new (ctrl1) timestamp method                           <- timestamps come from a control transfer
castor_t2srv_instance_create exit                            <- device-side algorithm service starts
Found unmapped stream 15                                     <- device advertises a stream the host does not map
Device subscribed to PRP_COMPOUND_STREAM_ENUM_WEARABLE_CONSUMER
Set current advanced gaze output frequency as 120 Hz
Commited new calibration with ID 1534607249, size 65241
```

Two important consequences: the tracker's firmware already matches the engine's embedded version, so
**no DFU is involved** in getting gaze; and the device **does** send unsolicited notifications
(those device log lines arrive before any client connects).

## 3. What the device answers

Wire framing is TTP: an 8-byte envelope `[0][0][0][0][len u32 LE]` followed by a 24-byte header
`[magic u32 BE][seq u32 BE][0][op u32 BE][0][payload len u32 BE]`, then the payload. Replies use
magic `0x52`, notifications would use `0x53`. Session open/close are vendor control requests `0x41`
and `0x42`.

Working today:

| step | op | result |
| --- | --- | --- |
| hello | `0x3e8` (1000) | 43-byte reply; selects protocol option 1.8 |
| query realm | `0x640` (1600) | 61-byte reply |
| open realm | `0x76c` (1900) | bare ack |
| get display area | `0x596` (1430) | 196-byte reply, three `point3d` corners |
| set display area | `0x5a0` (1440) | bare ack |
| subscribe | `0x4c4` (1220) | bare ack, **no data ever follows** |

Not implemented by this device: property get (`0xc08`), calibration ops, and every other op in the
engine's table returns the same bare ack, including deliberately invalid ones — so the ack is not a
useful signal.

Encoding rules, taken from the engine's writers (not guessed):

| TLV type | meaning | body |
| --- | --- | --- |
| `0x02` | u32 | `[02][size=4][value u32 BE]` |
| `0x14` | string | `[14][size = len+4][count = len+1][bytes + NUL]` |
| `0x17` | u32 array | `[17][size = 4*n+4][count = n][n u32 BE]` |

The 24-byte header fields are also big-endian. A subscribe payload is therefore
`02 00 00 00 04 <id BE>` — nine bytes.

Two bugs in our own probing were found and fixed this way:

- early subscribe frames wrote the id one byte off, asking for `0x0050900` instead of `0x0509`;
- `get_configuration_key` was driven with a numeric key, but it takes a *string* key with
  `size = len+4` and `count = len+1`, and the writer emits the terminating NUL as part of the body.

`0x51e` is `tracker_usb_ttp_t::get_configuration_key` and returns a 256-byte blob. The engine asks it
for keys including `/fw/fwversion`, `/fw/t2serverversion`, "sub platform type", "lot id" and
"integration id" — and on this device it logs "Could not get …" for the last three. Querying those
keys by name with the corrected string encoding still returns a bare ack, so the key interface is not
usable here either.

## 3a. The bug that blocked everything: TTP header layout

Our own frame builder wrote the operation at header bytes 19–22. The header is:

| offset | field |
| --- | --- |
| 8 | magic `0x51` request / `0x52` response / `0x53` notification |
| 12 | sequence |
| 16 | status |
| 20 | **operation** |
| 24 | reserved (carries the device's status word in replies) |
| 28 | payload length |

With the operation one byte early, the device received `op << 8` — it echoed exactly that
(`0x4b0` came back as `0x0004b000`) and acknowledged every request as an unknown operation. Every
custom-op experiment in this document before this fix was therefore talking to nothing: subscribe,
property, frequency and configuration-key probes all sent malformed operations.

After the fix the device answers for real. `0x4b0` (enumerate stream types) returns 575 bytes, and
`0xc62` (get enabled eye) returns a value.

### The device's actual streams

`0x4b0` lists these; the name is in the reply, so nothing is guessed:

| wire id | name |
| --- | --- |
| `0x0501` | `image` |
| `0x0505` | `wearable` |
| `0x0508` | `image_collection` |
| `0x0509` | `wearable_foveated` |
| `0x050b` | `wearable_limited_image` |
| `0x050d` | `diagnostics_image_extended` |
| `0x0511` | `wearable_image` |
| `0x1770` | `algodb` (truncated in capture) |
| `0x1772` | `log` (truncated in capture) |

The engine's subscription set (`0x505`, `0x509`, `0x50b`, `0x511`) is therefore correct, and it is
exactly the four `wearable*` streams.

### Status word

Data-bearing replies set the reserved field to zero. Acknowledged-but-empty replies carry
`0x20000500`; rejected parameters carry `0x20000503`. Queries such as `0xc62`, `0x4b0`, `0x596` and
`0x640` succeed, while setters (`0xd21` algo-box mode, `0xc76`) return `0x20000503` — consistent with
the tracker reporting its eyes as disabled (`0xc62` = 3) while the headset is powered off.

### Verified on hardware, headset powered and displaying

With the operation offset fixed and the headset running:

| op | result |
| --- | --- |
| `0x640` query realm | 29 bytes: three u32s, all zero — **no realms exist**, so realm auth is not the gate |
| `0x4b0` enumerate stream types | 543-byte payload, the nine streams named above |
| `0x596` get display area | 164 bytes, three `point3d`s, all zero (unconfigured) |
| `0xc62` get enabled eye | 11 bytes, value **3** |
| `0x44c` calibration retrieve | announces an 873-byte payload |
| `0x5a0` set display area | rejected `0x20000501`, even when echoing the device's own payload back verbatim |
| `0x4c4` subscribe | rejected `0x20000503` for every encoding tried |
| `0x76c` open realm | rejected `0x20000503` for ids 0–3 and 0x500 |
| `0xd21` algo-box mode | rejected `0x20000503` for values 0–3 |
| `0x64a` / `0x65e` output frequency | rejected `0x20000500` |
| control-IN `bRequest` 1–8 | all stall |

Subscribe encodings tried on hardware: single u32 TLV; one-element u32 array; two u32 TLVs; a u32
TLV followed by an empty array TLV (which is what the engine's builder actually emits); empty array
alone; the stream's name as a string TLV; and logical indices 0–9.

The pattern is stark: **every query succeeds and every setter is refused**, including a byte-for-byte
echo of the device's own display-area payload. That is not a payload-format problem, it is a
permission/state problem — a locked or uninitialised device. The device API includes `unlock_ppu`,
`write_prot_data`, `open_realm_salt` and `pause_device`/`resume_device`, any of which could gate
writes.

## 3b. The working sequence, from a Windows USBPcap session

A capture of Pimax Play streaming gaze (`pimax_eye_track.pcapng`, two calibration runs, one of which
succeeded) contains the complete host sequence. Device is bus 5 address 24, 2104:0220; the host
writes on endpoint `0x05` and reads on `0x83`.

Every session begins with the same chain, and **subscription is the last step of it**:

```
0x3e8  hello (79-byte frame, 47-byte payload)
0x640  query realm
0x58c  0x532  0x546  0x547   0x5d2  0x686  0x4b0  0x596  0x578  0x672     (all empty payloads)
0x4c4  subscribe   payload: 00 00 02 00 00 00 04 00 00 05 05 17 00 00 00 04 00 00 00 00
```

The subscribe payload is 20 bytes: two zero bytes, then a type-2 u32 TLV holding the stream id
(`0x0505` here, big-endian so the id sits in bytes 9-10), then an empty type-`0x17` array. The
`tobiifree` ET5 template was correct after all — it only ever failed because of the operation-offset
bug.

Streaming starts immediately after that chain: 1242-byte notifications (magic `0x53`) at roughly 90 Hz,
plus 290-byte and 16384-byte frames. Calibration follows the subscribe, not the other way round:
`0x3f2` start, `0x407` add point (five times), `0x42e` points apply, `0x44c` retrieve, `0x3fc` stop,
then `0x456` applies the 65-75 KB calibration blob in 4095-byte transfers. The session ends with
`0x4ce` unsubscribe (11-byte payload).

### The gaze frame format

Notifications are column-oriented tables, the same shape `tobiifree` decodes:

- `0x020bb8` prolog = row record, count in `(tag >> 16) & 0xfff` (4 rows in the observed frames)
- `0x020bb9` prolog = column record, followed by a type-2 u32 column id
- subsequent TLVs (types `0x02` u32, `0x04` Q42, `0x06`/`0x07` 64-bit) are that column's values

Observed columns: `0x01-0x0f`, `0x10-0x23` — 35 columns in a 1242-byte frame.

### Confirmed working on Linux

Replaying the captured chain (`tobii_probe winsession`) against the tracker on this machine streams
immediately: **1780 frames in 15 s, every one 1242 bytes**, magic `0x53`, stream `0x0505`. Nothing in
the sequence requires Windows, the platform runtime, or SteamVR.

Decoded column meanings for the `0x0505` (wearable) notification, verified against a frame captured
with nobody wearing the headset, so every field reads its "invalid" sentinel:

| column | meaning | invalid value |
| --- | --- | --- |
| `0x01` | device timestamp, µs (increments per frame) | — |
| `0x06`, `0x07` | left pupil diameter / validity | `-1.0` |
| `0x0c`, `0x0d` | right pupil diameter / validity | `-1.0` |
| `0x0e` | validity mask | `0xFFFFF` (all 20 bits set) |
| `0x0f` | frame counter | — |
| `0x1d`, `0x22` | gaze coordinates | `-1.0` |

Point columns use prologs `0x021f40` (`point2d`, Q42), `0x021f43` (`point2d_f`, fixed 16.16) and
`0x031f42` (`point3d_f`), matching `tobiifree`'s TLV table.

### Column map, verified with a wearer

Captured over 1,765 frames with the headset worn: 1,255 frames tracked (the rest are blinks and
look-aways), left pupil 3.98 mm ± 0.28, right 3.96 mm ± 0.44, and **IPD 60.06 mm ± 0.37** computed
from the two eye origins. That last number is exactly what Pimax's auto-IPD feature needs, and it
comes straight out of the stream.

| column | type | meaning |
| --- | --- | --- |
| `0x01` | s64 | device timestamp, µs |
| `0x02` | point3d (f16.16) | **left eye origin, mm** (tracker space) |
| `0x04` | point3d (f16.16) | **left gaze direction**, unit vector |
| `0x06` | f16.16 | **left pupil diameter, mm** (`-1.0` = not tracked) |
| `0x08` | point3d (f16.16) | **right eye origin, mm** |
| `0x0a` | point3d (f16.16) | **right gaze direction**, unit vector |
| `0x0c` | f16.16 | **right pupil diameter, mm** |
| `0x0e` | u32 | all-ones while streaming (`0xFFFFF`) |
| `0x0f` | u32 | frame counter |
| `0x10` | point2d (Q42) | left gaze point, normalised 2D |
| `0x11` | point2d (Q42) | right gaze point, normalised 2D |
| `0x12` | point3d (f16.16) | **combined gaze direction**, unit vector |
| `0x14` | point3d (f16.16) | gaze ray/plane intersection, mm |
| `0x17`, `0x19` | point2d (f16.16) | further 2D gaze representations |
| `0x1d` | f16.16 | distance to gaze point |

Gaze directions are unit vectors in the tracker's frame; mapping them into headset space needs one
fixed rotation, which can be calibrated once.

### Published to SteamVR, verified with a wearer

The driver now owns the tracker and publishes gaze through `IVRDriverInput`'s eye tracking
component. A wear test through SteamVR produced:

```
valid=1 pupils 3.59/3.43 mm ipd 60.2 mm dir (0.62 0.22 0.76)
valid=1 pupils 3.94/3.67 mm ipd 60.2 mm dir (-0.10 0.65 0.75)
valid=1 pupils 4.07/3.78 mm ipd 60.5 mm dir (0.05 -0.24 0.97)
valid=1 pupils 4.15/4.01 mm ipd 60.7 mm dir (0.14 0.13 0.98)
```

Pupils 3.4-4.2 mm and IPD 60.2-61.1 mm, consistent with the standalone measurements. The direction
vector follows the wearer.

**Rate.** Published once per sample, from the tracker's own reader thread - the device delivers 120 Hz and the
driver publishes at 120 Hz. Two wrong versions came before this one and are worth knowing about, because both
looked plausible:

- It went out from the monitor loop, whose period is `display.ipdPollMs` (~4.5 Hz), with a comment claiming the
  cadence had to match the IPD poll. The lens-separation poll has nothing to do with how often a gaze sample is
  worth publishing; eye data arrived twenty times slower than the pose it belongs with.
- It then went out once per frame from `RunFrame`, which is the documented contract and reached ~100 Hz - but the
  frame loop runs at SteamVR's pace, not the hardware's, so a fifth of the samples were spent for nothing. A
  compositor that foveates or reprojects between application frames wants the freshest ray it can get.

The tracker now calls back after every sample it decodes, outside its sample mutex, and the driver publishes
there. The publish is gated on the wear latch (a ray from an empty headset means nothing) and carries the
sample's true age as `flGazeSampleTime` - it passed `0.0` before, which claimed every sample was brand new. The
monitor loop keeps what belongs to it: attach/enable/suspend, logging, auto IPD.

Samples skipped by that gate are counted, not silently dropped: the startup line quotes them, because a publish
rate gated on wear otherwise reads like a broken path ("device 113.6 Hz, published 9.1 Hz") when in fact nobody
was wearing it.

**A deadlock this exposed.** The wear latch needs the sensor *and* fresh eyes; the tracker's stand-down rule
originally used the latch itself, so once the latch was waiting for eyes the tracker switched off the only thing
that could produce them - resume, grace, stand-down, sensor blip, resume, every dozen seconds. Standing down now
requires *no* wear evidence, the device's own on-head byte included. Measured after the fix: sensor high to latch
worn in 411 ms, with the tracker already streaming.

Measured with a wearer, one line at startup and then only a warning if it degrades:

```
eye: device 120.0 Hz, gaze published 120.0 Hz (1201 with a new sample), sample 0.0 ms old
```

Every sample the device produced was published (1 201 in ten seconds), so the rate is the hardware's and nothing
of ours sits in the path. The earlier frame-capped version read `device 120.0 Hz, gaze published 100.5 Hz
(98.1 Hz with a new sample)`, which is the number that showed the frame loop was the cap.

**Frame mapping.** The tracker puts X to the wearer's left and Z forward; OpenVR wants X right, Y up,
Z back. The published ray is therefore `(-x, +y, -z)` from the tracker, with the origin at the
midpoint of the two eyes converted from millimetres to metres and the target placed
`eyeTracking.targetMeters` along the direction. The signs live in config
(`eyeTracking.signX/signY/signZ`) because a flipped axis is invisible except to the wearer.

**Two implementation notes worth keeping:**

- The reader is process-wide. SteamVR can activate more than one `HeadsetDevice` in a session, and
  two readers on the same bulk endpoint steal each other's URBs: the second session opens and then
  delivers nothing.
- `Prop_SupportsXrEyeGazeInteraction_Bool` is the property that advertises gaze support. OpenVR has
  no "has eye tracker" property.

### Power management: on when worn, off when not

The tracker runs only while the headset is being worn. Taking it off sends the device's unsubscribe,
which stops the stream and its illumination while the USB link stays up; putting it back on sends a
fresh subscribe. The device is attached once when the headset appears and only detached when SteamVR
shuts down, so the link never bounces as the headset is picked up and put down.

Measured facts behind the implementation:

- **Unsubscribe is op `0x4ce` with the *same* 20-byte payload as subscribe.** Pimax's own runtime
  sends an 11-byte form at session end; the device acknowledges it and keeps streaming at ~120 Hz.
  With the 20-byte form, frames stop immediately.
- **Eyes appear ~2.3 s after a fresh subscribe** (19:18:05 resume, 19:18:07 first tracked frame), so
  a 5 s grace before declaring "nobody is there" is safe.
- **The nose-cavity sensor is noisy.** On a desk it reports "worn" for stretches of ~30 s, in
  ~8-second false windows, and it dips for ~0.6 s in the middle of a real wear. It is not debounced as
  a byte any more - the wear latch in "The wear state machine" absorbs all of that, because entering
  the latch needs eyes as well and leaving it needs both inputs clear for three seconds. What remains
  for the sensor alone is the re-arm rule: a suspended tracker restarts on a claim held for 1.5 s, so
  a false window costs one grace period of streaming rather than a loop.
- The wear state and power state are process-wide. SteamVR holds more than one `HeadsetDevice`, and
  per-instance state had two of them flipping the tracker on and off every few seconds.

### A suspended stream must not be read, and the endpoint lock must not be waited on

Measured the hard way. After an unsubscribe the device has nothing to send, and a bulk read issued into
that silence did not come back: the `pimax-eye` thread sat in `D` inside `do_proc_bulk` for minutes with a
300 ms timeout requested, holding the IN-endpoint lock. The monitor thread was at the same moment in
`EyeTracker::setStreaming(true)` waiting for that lock - so the wear state machine, presence, the shared
state region and SteamVR's standby all froze together. From the outside the headset "did not wake": the
panels never came back because nothing was left running to notice it had been put on.

Two rules follow, and both are in the code:

- **While nothing is subscribed, the reader does not touch the IN endpoint.** Presence during a suspension
  comes from the sysfs enumeration check every 2 s, which is enough - and a pending read on a silent
  endpoint is the thing that wedges.
- **Nothing waits for the endpoint without a bound.** `setStreaming()` records the desire and asks for the
  endpoint with a 200 ms cap; if it is busy, the reader applies the change at the top of its loop. A
  stalled USB transfer can then cost eye tracking, never the wear path. A read that takes longer than 1.5 s
  says so (`a N.N s bulk read ignored its 300 ms timeout`) instead of hanging silently.

Resting the headset so nothing sits close to the nose cavity keeps the sensor honest and the tracker
fully idle.

### Axis mapping, measured (beep-cued test)

A wearer looked at six labelled directions while the driver logged the raw tracker-frame vector. Mean
per phase:

| phase | mean raw direction (x, y, z) |
| --- | --- |
| centre | (-0.025, +0.140, +0.977) |
| left | (-0.298, +0.103, +0.855) |
| right | (+0.497, +0.136, +0.832) |
| up | (+0.021, +0.314, +0.911) |
| down | (+0.037, -0.106, +0.983) |
| centre | (+0.032, +0.176, +0.984) |

So the tracker's frame is **+X to the wearer's right, +Y up, +Z forward** — the opposite X of what the
eye origins first suggested. Published mapping is therefore `(+x, +y, -z)`: only Z is flipped.
`eyeTracking.signX` default is `+1`.

This also corrects the column labels: `0x02` sits at +X, so it is the **right** eye, and `0x08` the
left. Interpupillary distance is unaffected (it is a distance between the two).

Measured with a beep-cued phase test (raise / lower / tilt while a tone marks each phase), whose harness read the
driver's raw-frame trace. That trace was a debug channel keyed on a file's existence and has been removed - the
mapping below is the result, and re-measuring would mean re-exposing it deliberately. The harness itself
(`scripts/eye-axis-test.py`, `scripts/eye-axis-report.py`) went with it.

### Wearing position

Cueing a wearer through known placements (normal / raised ~1 cm / lowered / tilted / normal again,
4 s each) showed which numbers respond, and by how much:

| phase | midY | midZ | IPD | roll |
| --- | --- | --- | --- | --- |
| normal | -0.89 | -18.9 | 60.3 | +1.3 |
| raised ~1 cm | -6.44 | -13.8 | 47.9 | -13.0 |
| lowered ~1 cm | +2.60 | -13.7 | 43.0 | -17.5 |
| tilted | -2.42 | -19.6 | 58.9 | +9.0 |
| normal again | -0.54 | -18.8 | 60.6 | +3.0 |

- **`midY` (mean eye height in the tracker frame) is the vertical placement signal**: a headset
  sitting high makes it negative, one sitting low makes it positive, and the response is roughly
  5 mm per deliberate centimetre.
- **IPD collapses when the eyes leave the eyebox** (60 mm -> 43-48 mm). That is the tracker's own
  estimate degrading, and it is the most reliable "this is wrong" indicator we have.
- **Roll** moves ~8-14 degrees on a tilt, and the neutral position repeats within a couple of
  degrees.

`tools/dev/eye-placement-guide.py` turns this into an audible guide, because a wearer cannot read a
terminal: two rising tones when the fit is good, a low tone when the headset sits too high, a high
tone when too low, alternating tones when tilted, and a buzz when the eyes are outside the eyebox.
`--report` prints the numbers afterwards, and `--learn` stores the wearer's own neutral position in
`~/.config/pimax/eye-placement.json`, after which advice is expressed relative to that head rather
than to absolute zero.

### How Pimax's wear-position reminder and auto-IPD actually work

Found in `EyeTrackingGuide_Data/Managed/Assembly-CSharp.dll` (Unity, readable IL; decompiled with
`tools/dotnet_il.py`, no .NET tooling required).

Both features are driven by **`eye_position_in_track_box_normalized`** - each eye's position inside
the tracker's capture volume, normalised 0..1 - not by gaze, not by IPD, and not by eye origins.

**`HeadsetPositionAdjustment`** compares each eye's Y against a fixed window:

```
both eyes inside [0.4, 0.6]  -> good placement
both above 0.6               -> one arrow (headset too low)
both below 0.4               -> the other arrow (headset too high)
```

The window is absolute; no calibration or learned baseline. It matches our measurements exactly:
settled wear read 0.45-0.57, a raised headset 0.15, a lowered one 0.12, a tilt left one eye out.

**`AutoTuneIPD`** sweeps the lens motors and settles on symmetry of the same field's X:

```
step IPD by 1.0 mm, one step per 0.1 s, bounded to [58.0, 72.0]
stop when |(leftX - 0.5) - (rightX - 0.5)| <= 0.1   -> autoIpdComplete
```

That is the behaviour a wearer sees as "the motors move up and down and settle in the middle": it is
not measuring a distance, it is centring each pupil in its own sensor image.

### What the eye tracker does not tell us (measured, not assumed)

- **The eye-origin separation is not IPD.** On a wearer whose headset lens position reads 69.27 mm
  (set by hand, so not a measurement either), the tracker reports its two eye origins 60 mm apart.
  The ratio (0.87) says the origin frame is scaled, so it must never be used as a distance. IPD comes
  from the lens motors; the *reference* for auto-IPD is the pupil symmetry above.
- **Columns `0x02`/`0x08` are eye origins, `0x17`/`0x19` are the normalised track-box positions**
  used by both features. They move with gaze as well as placement, which is why an eye-only test
  shows movement - but the placement classification against 0.4..0.6 holds, because a settled wearer
  sits near the centre while a raised or lowered headset does not.
- Pimax's runtime additionally exposes `USER_POSITION_GUIDE_XY/_Z` compound streams with a
  vendor-tuned `WEARABLE_IMPROVE_USER_POSITION_HMD` variant; the device's enumerated streams do not
  include them, so those are computed by the vendor runtime. The criteria above are what their own
  guide app applies on top of the same device data.

### Auto IPD, implemented and converged on hardware

The guide asks the driver for one tune (`ipd-tune` over the control socket) once the wearer has fixated the
centre for about a second, and watches the state region for the outcome (`ipdTune`, `ipdTuneMessage`). The driver
nudges the lens motors, averages five samples before each decision, and stops when the pupils are inside the
configured tolerance, when it reaches a bound, or when the wearer looks away for long enough.

Two properties worth keeping: it skips the tune entirely when the hardware still reports the separation the last
tune measured (the lenses do not drift on their own, and a fresh measurement would only re-derive the same
number), and the result is a statement about the *lenses*, not about the fit - the guide still confirms the fit
on every wear.

Three rules that came out of watching it run, each after it went wrong:

- **A result belongs to a tune id.** `ipdTune` is a level (idle/running/finished), so a watcher that asked for a
  tune and then read the region could pick up the *previous* tune's `finished` and conclude it was done. That is
  what happened on the first guided run: the guide hid its card five seconds before the lenses had finished
  moving. `ipdTuneId` now increments on every request and cancel, and a watcher accepts a result only when the id
  has moved since it asked.
- **"Converged at X mm" waits for the lens to arrive.** The pupils can balance while a step from the previous
  round is still slewing; publishing then names a position the lens has not reached. The decision is held until
  the hardware reports the commanded separation (within 0.1 mm), and no new step is issued on top of a slew.
- **A cancel reports what it did.** `ipd-tune stop` on a tune that has already finished answers `nothing to
  cancel`; claiming `cancelled` while leaving the previous result in place would be a reply that describes work
  it did not do.


### Visual wearing-position guide

`tools/eye_placement_overlay.cpp` draws Pimax's own criterion in VR: a head-locked panel with a
vertical gauge whose green band is the 0.4..0.6 window, a bright marker at the current mean height, a
smaller marker per eye (so left/right asymmetry is visible), the numeric value, and a large arrow
saying which way to move the headset - up when the eyes read below 0.4, down when above 0.6, and a
filled green badge when both eyes are inside the window.

It reads the driver's state region (shared memory, see `ARCHITECTURE.md`), which the driver republishes a few
times a second, and it
hides itself whenever no eyes are tracked. That means it appears when the headset is put on and
disappears when it comes off, with no trigger to remember.

Only vertical placement is shown, because that is all the vendor criterion measures - horizontal fit
has never been part of it.

### Launching it: Pimax Control

SteamVR owns the process, not a shell loop. `resources/pimax-control.vrmanifest` registers an
application:

- app key `pimax.linux.control`, name **Pimax Control**
- `is_dashboard_overlay: true` and `is_autolaunch: true`, so it may be auto-launched with the runtime
- `binary_path_linux` relative to the manifest, installed as `~/.local/share/pimax/bin/pimax-control`

`scripts/install.sh` copies the binary and the OpenVR client library next to it (so the app does not
depend on whichever `libopenvr_api.so` is in the system library path), then appends the manifest to
`~/.local/share/Steam/config/appconfig.json`'s `manifest_paths`. That file is the runtime's own list
of application manifests - the mechanism behind SteamVR Settings -> Startup/Shutdown -> *Choose
Startup Overlay Apps*, which is why the app now appears there and can be toggled.

Two files matter and they are not the same file. `config/vrappconfig/<appkey>.vrappconfig` holds this app's own
`autolaunch` flag and `last_launch_time`; `config/appconfig.json` holds `manifest_paths` plus an `apps` map of
per-app overrides. When the runtime dies while an app is loaded it removes that app from the `apps` map and stops
autolaunching it until the user re-enables it in Settings -> Startup/Shutdown - which is why a missing entry there
is a record of a crash, not a loss of configuration. `last_launch_time` stays `"0"` in that case for the same
reason: the runtime died before it could write it.

Verified end to end: starting SteamVR launches the app, and shutting SteamVR down removes it within
about six seconds. The app also exits by itself if the runtime disappears - five consecutive failed
overlay calls, a watchdog that exists because a dead connection otherwise looks like a healthy one.

Because SteamVR starts it, stdout goes nowhere. Flow events are mirrored to
`~/.local/share/pimax/control.log`, which is appended to and rotated at 4 MiB rather than truncated on
every launch - the session that failed is the one a fault report needs. `tools/dev/eye-placement-overlay.sh` still exists for running the guide by
hand while developing, but nothing depends on it now.

### Presentation

The guide is a composite of layers in front of the wearer: a head/headset base, a status ring, an arrow
or overlay for the instruction, and the IPD slider. The ring colour carries the message; the overlay
carries the direction. The layers are rasterised from SVG with librsvg and composited into one RGBA
frame, so a change is one texture upload of the finished page rather than one per layer.

| card | when | ring |
|---|---|---|
| waiting | worn, no eyes yet | pale - persists if the tracker never finds eyes |
| correct | both eyes inside the window | green, with a check |
| move up / move down | more than 0.12 from centre | amber, large arrow, dashed reference line |
| nudge up / nudge down | outside the window but close | amber, small arrow inside the lens |
| ipd | tuning | blue, both lenses lit, slider |

The waiting card is deliberately persistent when the wear sensor still reports worn: a tracker that
never produces eyes - broken, or lenses too dirty to see through - would otherwise leave the wearer
with no explanation at all.

"IPD in progress" replaces the green fixation dot entirely. The card is head-locked and centred, so
its middle is the fixation point the gaze gate checks for.

The twelve layers are uploaded once at startup. At runtime the app only fades, shows and hides them;
each state is fade-crossed in about 0.11 s. Nothing uploads pixels after startup - that rule is what
keeps the compositor alive.

The window has hysteresis: entered at `0.5 +/- 0.045`, left at `0.5 +/- 0.055`, so a reading sitting
on the boundary does not chatter the card.

Because a SteamVR-launched app has no readable stdout, every state change is logged with the
measurements that caused it, which is how the placement mapping was verified without wearing the
headset:

```
state: move up (left 0.30 right 0.28)
state: nudge down (left 0.57 right 0.58)
```

`--log <path>` exists for exactly that kind of offline test; there is no metrics file, because the
placement sample is published in the state region and the log already carries the numbers that changed
the card.

### The card artwork is SVG

`resources/guide/*.svg` is the source of truth for the composite (SteamVR has no vector toolkit for
overlay content - an overlay is a flat RGBA buffer - so the vectors are rasterised on our side with
librsvg and cairo, which every GTK desktop already has).

| file | layer |
|---|---|
| `head.svg`, `headset.svg` | the base: a head and the headset outline |
| `waiting-ring.svg` | worn, no eyes yet |
| `correct-ring.svg` | inside the window |
| `move-ring.svg` | far off, with `move-up-overlay.svg` / `move-down-overlay.svg` |
| `correct-overlay.svg` | the check and the reference lines |
| `nudge-up-overlay.svg` / `nudge-down-overlay.svg` | close, small arrow |
| `waiting-overlay.svg` | the "finding eyes" overlay |
| `ipd.svg` | tuning, also the fixation target |

Contract for editing:

- **512 x 512**, `viewBox="0 0 512 512"`, transparent background
- keep content inside the card area (roughly 12..500), because the overlay is exactly that square
- no external references; text should be converted to paths so rendering does not depend on fonts
- the app renders the file it finds, so a change takes effect on the next launch

Authoring loop, which does not touch SteamVR and works while the headset is in use:

```
./build/pimax-control --dump-art tmp/art
magick -size 512x512 -depth 8 rgba:tmp/art/correct.rgba tmp/art/correct.png
```

`--dump-art` goes through exactly the same load path as the app and writes every layer, so it cannot
disagree with what the headset shows.

Search order is `--guide-dir`, then `$PIMAX_GUIDE_DIR`, then `resources/guide` **relative to the
working directory**, then `~/.local/share/pimax/guide` (where the installer puts them), then the
directories next to the executable. Running from the repository therefore always finds the
repository's art - to check what a wearer will see, launch from a directory that is not the checkout.
There is **no built-in fallback**: without librsvg, or with a missing file, the layer is a red
placeholder and the log says `MISSING: <name>`.

### Not tuning when there is nothing to tune

A converged run records the lens separation it measured in `~/.config/pimax/eye-ipd.txt`. The next
request compares that against what the hardware reports: if the lenses are still within
`autoIpdSkipIfUnchanged` tolerance (`autoIpdSkipToleranceMm`, default 0.2 mm) of the remembered
value, the sweep is skipped and the result says so -

```
already at 68.2 mm (unchanged since the last tune)
```

This is safe because lenses do not drift on their own: the only things that move them are the motors
and the wearer's hand, and both show up in the hardware reading. What it deliberately does *not*
claim is that the fit is good - that is the placement guide's job, and it still runs on every wear.
If the wearer turns the knob, the reading no longer matches and the sweep runs as usual.

There is no trigger file. A run is requested with the `ipd-tune` socket verb (the panel's Auto-IPD
button) or by the guide's own wear event, and the outcome is published in the state region. A new
request after a skipped or failed run starts fresh; nothing is left behind for the next session to
misread.

### Presence inputs

Two only, and neither is movement: eyes, and the on-head flag at byte `0x6e` of the telemetry record.
Movement was tried and rejected - taking the headset off and carrying it around is not wearing it,
and a wearer sitting perfectly still is not absence. A blink costs nothing either, because the eyes
count as present for five seconds after they were last seen.

The guide believes the headset is off only when the eyes have been gone for fifteen seconds **and**
the on-head flag says not worn.

That flag was worth the trouble: byte `0x89`, once thought to be the sensor behind it, is the
headset's Android **screen state** - so watching it made the headset look worn long after it was set
down, and the tracker churned through a resume/suspend cycle on the desk. `0x6e` is the headset's own
P-sensor conclusion, written by `notifyPsensorChange` in `libVrWiredMode.so`. See `docs/PROTOCOL.md`.

The flag is trusted as-is, including when it says worn with the headset set down - because that case
turned out to be a headset resting on a shirt with the sensor covered, which is exactly what a
nose-cavity sensor should report. It measures proximity, not presence, so no software can tell the
difference.

### Lifecycle: SteamVR owns it completely

The app is a registered startup overlay application (`pimax.linux.control`), so SteamVR launches it when
the runtime starts and it is listed under Settings -> Startup/Shutdown -> Choose Startup Overlay Apps.
It is never started by hand.

SteamVR launches it through `steam-runtime-launch-client`, inside Steam's Linux Runtime container. That
is fine: overlays created from there composite normally. For a while it was believed they did not, and
the app was made to re-exec itself into the user's session through `systemd-run` to work around it - that
workaround has been removed, because the real cause was the argument below.

**SteamVR passes arguments when it launches from the manifest**, and the positional parser used `atof`,
which turns any string into a number: `atof("pimax.linux.control")` is `0.0`. The card distance became
zero, so every overlay was placed at the headset's origin - inside the wearer's face, behind the near
plane - while every log line still reported the card as shown and visible. Positional arguments are now
accepted only if the whole string parses as a number, and the effective geometry is logged at startup.

The app exits when the runtime does. A hidden 1x1 overlay is created at startup purely as a liveness
handle: when SteamVR exits its handles stop answering and the app leaves, rather than lingering with a
connection that looks healthy. It shows nothing while the headset is off, and nothing after a completed
cycle until the wear latch rises again.

### The wear state machine

**Power-on starts at "worn".** The latch has no evidence either way until the sensor and the eye tracker
have both reported, and starting at "unworn" made the driver freeze its pose and report nobody present
exactly while SteamVR was deciding what the headset was doing - which SteamVR showed as "Searching..."
instead of "standby". The ordinary unwear path clears it seconds later if the headset really is on a desk,
because both inputs have to stay clear for `proximity.unwearSeconds`.

Presence is a latch, not a vote between two sensors. Both inputs are unreliable in opposite
directions - the sensor reads worn on fabric and dips mid-wear, the tracker loses eyes on every blink
and fails entirely when it breaks - so the state is defined by what each input can prove:

| state | event | next state |
|---|---|---|
| unworn | sensor says on-head **and** eyes are valid | **worn** (and this transition is the guide's cue) |
| unworn | sensor says on-head, no eyes | unworn - not sure: could be closed eyes, a blink, or a headset on a shirt |
| unworn | sensor clear, eyes valid | unworn |
| worn | sensor clears but eyes valid | worn - not a valid combination, almost always debounce |
| worn | both clear, continuously, for 3 s (`proximity.unwearSeconds`) | **unworn** |

There is no debounce on the sensor byte itself: every consumer above already demands persistence, so
a second filter in front of a state machine would only add a place for the two to disagree. Both must
be clear for the full unwear window because either alone is routinely absent during a normal
wear: a blink costs the eyes, and the flag dips for half a second at a time.

The latch is what is published to SteamVR as user presence, so the runtime's standby follows it, and
its `unworn -> worn` edge is what starts a placement cycle in the guide. The guide therefore contains
no presence logic of its own: it reacts to `worn` changing in the shared state region and nothing else.

### Overlays are depth-sorted against the dashboard

The guide appeared to not start at all when SteamVR was launched from Steam, while working when it was
launched from a bare `vrmonitor.sh`. The overlays were identical in both cases - created, textured,
shown, `IsOverlayVisible` true - because the difference was never in the overlay. It was in the depth
in front of it.

Overlay quads and the SteamVR dashboard are **depth sorted together**. A card at 1.2 m sits beyond the
dashboard plane, so it is drawn behind the dashboard and can only be found by moving the head to peek
around its edge. A probe card placed at 0.6 m rendered in front of everything, dashboard included,
which is what identified the mechanism.

The launch path difference follows: launching through Steam runs `vrstartup` with a startup app and
brings the dashboard up; launching from a bare `vrmonitor.sh` does not, so there was nothing at 1.2 m to
occlude the card. Same binary, same overlays, different world.

The guide therefore lives at **0.70 m** with a 0.26 m card - inside the dashboard plane, about 21
degrees on the eye. Anything that needs to outrank the dashboard has to be nearer than it, because
sort order does not come into it.

### SteamVR API trap: IsDashboardVisible()

`IVROverlay::IsDashboardVisible()` returns **true permanently** from a background application, even
with the dashboard closed - measured directly, five samples, dashboard shut. Two designs were broken
by it before that was known: hiding the guide whenever the dashboard was "visible" (so it was never
shown at all), and resetting the fixation counter while it was "visible" (so the IPD card could never
advance and sat on screen forever).

The guide therefore does no dashboard handling at all. Anything that genuinely needs to cooperate
with the dashboard has to be a dashboard overlay (`CreateDashboardOverlay`), not a scene overlay
asking the API questions it does not answer.

### The wear flow, end to end

`tools/eye_placement_overlay.cpp` now owns the whole sequence, one cycle per wear session:

```
headset put on        -> placement panel appears (gauge + direction arrow)
fit inside 0.4..0.6
and steady for 3 s    -> panel hides, fixation dot appears, auto IPD starts
auto IPD converges    -> dot hides, everything is quiet until the headset comes off
headset taken off     -> re-arms for the next wear
```

A real run, unattended:

```
wear detected
placement stable, starting auto ipd
ipd: guided auto tune started - look straight ahead
ipd: auto tune step 61.9 -> 62.9 -> 63.9 -> 64.9 -> 65.9 mm
ipd: guided auto tune finished: converged at 65.9 mm (pupils 0.56 / 0.48)
```

The order matters: the IPD tuner reads the same capture-volume positions the placement check
validates, so a fit that is not settled first would make the tuner chase a moving error.

Two implementation details that were bugs first, and why they matter:

- The overlay redrew 8 times a second; each `SetOverlayRaw` allocates a shared memory block inside
  vrserver, and exhausting its 201-block budget crashed the runtime. The texture is now rebuilt only
  when the drawn content changes.
- One cycle per wear session needs an explicit latch, otherwise finishing the flow immediately
  restarts it - hiding and re-showing the panel and re-running the tuner in a loop.

### Two corrections from wearer observation

- **A reading of 72 mm was the wearer turning the IPD knob, not the tuner running to a stop.** The
  tuner follows the motors it finds; when a hand moves the knob mid-procedure, the sweep continues
  from wherever it lands. Guards were still worth adding (tolerance 0.05, a mechanical limit is
  reported as a limit, and two direction reversals stop with "no stable minimum"), but the original
  interpretation of that run was wrong.
- **The IPD sweep must not start before the wearer is looking at the target.** Starting it the moment
  the placement panel hid measured whatever the wearer happened to be looking at, and the pupil's
  position in its sensor image depends on gaze direction. The flow now shows the dot, waits for the
  gaze to sit near the centre of the display area (|gaze2d - 0.5| < 0.18) for about a second, and
  only then asks the driver to begin. The log line is "fixation acquired, starting auto ipd".

The general lesson, twice over: the eye tracker measures the eye *as it is behaving*, so anything
derived from it needs to know what the wearer is doing at that moment - looking at a target, holding
still, or turning a knob.

## 4. Stream ids

The engine maps logical stream indices to wire ids (`FUN_140118500`):

| logical | wire | logical | wire |
| --- | --- | --- | --- |
| 1 | `0x500` | 12 | `0x507` |
| 2 | `0x501` | 13 | `0x508` |
| 3 | `0x502` | 14 | `0x509` |
| 4 | `0x503` | 15 | `0x50b` |
| 5 | `0x504` | 16 | `0x50c` |
| 6 | `0x505` | 17 | `0x50e` |
| 7 | `0x50a` | 18 | `0x50f` |
| 8 | `0x1770` | 19 | `0x511` |
| 9 | `0x1772` | 20 | `0x1774` |
| 10 | `0x506` | 21 | `0x1771` |
| 11 | `0x50d` | | |

The engine subscribes with logical 6/14/15/19, i.e. **`0x505`, `0x509`, `0x50b`, `0x511`**. Note
these are *not* multiples of 0x10, which is why an early grid sweep stepped straight past all of them.

## 5. Open questions

**Calibration is not implemented yet.** The device's only calibration is the one Windows left on it, and
this driver uses whatever is there. The host sequence is now recovered in full from Pimax's own Unity app
(`EyeTrackingGuide`, decompiled) and from a USBPcap capture, and the device is reachable, but one
prerequisite is missing — see the last part of this section.

### What the reference app actually does

Nine points, not ten. Five on a black background, then apply, then **four** more on white:

| # | point (panel-local metres, plane at z = 2.0) |
|---|---|
| 0 | centre `(0, 0)` |
| 1 | `(+0.536, +0.536)` top right |
| 2 | `(-0.536, -0.536)` bottom left |
| 3 | `(-0.536, +0.536)` top left |
| 4 | `(+0.536, -0.536)` bottom right |
| — | apply, stop, fade the background to white over 2 s, start again |
| 5 | `(+0.932, 0)` |
| 6 | `(-0.932, 0)` |
| 7 | `(0, +0.840)` |
| 8 | `(0, -0.932)` |
| — | apply, stop |

The points are sent in millimetres after `TransformPoint`, and **x is negated** before sending
(`position.x = 0 - position.x`), which is why the wire order looks mirrored. With that sign accounted for,
the order matches the wearer's view exactly: centre, top right, bottom left, top left, bottom right.

Timing per point: 0.5 s eased move, a 0.3 s scale-up / 0.3 s scale-down pulse on the dot, then the collect
call, then 0.6 s of dwell — about 1.7 s per point. The background is a full-screen quad faded
`Color.black → Color.white` over 2 s, and the skybox material is swapped to match so no light leaks in
(reflections would constrict the pupils the calibration is trying to measure).

The API is Tobii Stream Engine: `tobii_calibration_start(TOBII_ENABLED_EYE_BOTH)`,
`tobii_calibration_collect_data_3d(x, y, z)` per point (the device collects internally at 3D coordinates —
the host sends no gaze samples), `tobii_calibration_compute_and_apply()`, `tobii_calibration_stop()`. On
success the app sets the PVR int config `eyetracking_calibrated = 1`; before starting it sets
`disable_hmd_ipd_auto_adjust = 1`.

It also sets a **lens configuration**: `ipd - 3` mm split as `±(ipd-3)/2` along x, y = z = 0 — but only
if `tobii_lens_configuration_writable` reports the device as writable. That is the whole of Pimax's lens
correction: the wearer's IPD, minus 3 mm, halved. There is no per-lens model, no eye-specific data, and
nothing about eye colour or pupil size — it is two numbers along x.

Note what the app does **not** set: the display area. It relies on whatever the device already has, which
means the three zero `point3d` our unit reports are the device's own default rather than a value Pimax
supplies at calibration time.

### What the device's codes mean, measured

With nobody wearing the headset every add-point is refused with `0x20000502`. With a wearer in front of
the tracker the same request returns `0x00000000` — but only sometimes, because the probe sends points
with no visual target, so the eyes are not where the point says they are. That identifies `0x502` as
**no usable eye data for that point**, not a protocol or parameter error: collecting a point requires both
eyes detected while the device samples. A run with a wearer produced three accepted points out of five,
and `0x42e` apply then answered `0x502` because the set was incomplete.

The other code seen in this work, `0x20000508`, was our own gaze *stream*: it appears while the driver is
subscribed and vanishes as soon as the stream is suspended. So calibration and streaming cannot overlap, but
they can share the device: the driver unsubscribes, runs the calibration itself on request over the control
socket, and resubscribes afterwards. Verified — with SteamVR running and the driver owning the tracker,
`calib-point3d` answers `0x20000502` (no eye data) rather than `0x20000508`, so no hand-off of the USB device
is needed at all.

### Where this stops

On hardware, from Linux: `0x3f2` start, `0x44c` retrieve and `0x3fc` stop are answered without an error code.
Every `0x407` collect and `0x42e` apply answers `0x20000508`, and `0x456` with an empty payload answers
`0x20000503`.

Read the reply header correctly — this cost time once already. Bytes 16-19 are not a status (they read `1`
for every reply); **bytes 24-27 carry the code** (`0x20000500` ok, `0x20000503` rejected, `0x20000508` the
calibration state error) and bytes 28-31 announce the payload length. That is why `0x44c` reports `len 873`:
a calibration blob *is* stored on the device, in contrast to every earlier attempt to read one.

The **display area is not the blocker**: the reference app never writes it either, so the zeros are the
device's default, and the 2D add-point form (`0x406`, which needs no plane at all) is refused the same way.
`tobii_probe stimulus` (op `0x460`) answers before a session with only a small descriptor (tag `0x010100`,
u32 `13200`), so the device does not publish its expected point set either.

`0x407` is the add-point op on this firmware. `0x408` — tobiifree's number, from a different firmware —
answers `0x20000503`, "unknown parameter". Their `0x424` clear is not available here either.

### What works today, and what is parked

**Working, on hardware:** the device's factory calibration (excellent: 0.3° residual), a per-wearer mapping
from its 2D gaze to an angle, saved to `~/.local/share/pimax/gaze-map.json` and applied by the driver where the
value is produced. Measured properties, all fitted with `pimax-control --measure`:

| | |
|---|---|
| residual (linearity) | 0.0020–0.0035 over ±15° |
| spread (steadiness) | 0.0024–0.0060 |
| straight-ahead reading after correction | 0.498–0.500 in x, 0.506 in y |

The correction is a constant shift per axis, because the device's 2D gaze does not put straight-ahead at 0.5
(it reads about 0.49 x, 0.44 y here, since the display area is not configured). SteamVR itself receives a 3D
gaze *ray*, whose angle is already zero at straight ahead, so it is deliberately not shifted.

**Parked:** writing a calibration model to the device. Four theories were tested and falsified on hardware -
realm open, keeping the gaze stream subscribed, an unset display area, and a missing lens configuration. The
finding that closed the investigation for now: five collected points and an acked `apply` produce **no model**
here, while the same ops in the same order on the same device under Windows produce 74,353 bytes on
`retrieve`. Framing and init are byte-identical to that capture, so the difference is state we cannot see, and
every remaining candidate op (`0x456`, `0x5be`, `0x5a0`) answers us with silence. The evidence that would
close it is a capture of Pimax Play on Windows performing a calibration, including replies.

### What applications receive

The driver creates an eye tracking component on the HMD (`CreateEyeTrackingComponent`) and updates it every
frame with `VREyeTrackingData_t` - origin and gaze target, per eye - so gaze reaches vrserver as a normal device
input. Applications consume it in two ways:

- **Actions** - `GetEyeTrackingDataRelativeToNow` / `GetEyeTrackingDataForNextFrame`.
- **Foveation** - `IVRSystem::GetEyeTrackedFoveationCenter`, which returns per-eye NDC centres for the current
  projection matrices, and `GetEyeTrackedFoveationCenterForProjection` for a matrix of the caller's choosing.
  The header states it returns false on a system without an eye tracker, and may return false transiently while
  the tracker reports invalid gaze - which is what our `valid` flag drives.

**SteamVR does not apply dynamic foveated rendering by itself.** What it provides is the API above; an
application that implements variable rate shading (Vulkan `VK_KHR_fragment_shading_rate`, or the vendor
equivalents) has to ask for the centre each frame. Two different things are easily confused here:

| | centre is | who does it |
|---|---|---|
| fixed foveated rendering | always the screen centre | available regardless of eye tracking |
| dynamic (gaze-driven) | wherever the wearer looks | the application, using the API above |

The compositor does contain gaze-related strings (`allowEyeTracking`, `gazeDepMipgenEnable`,
`gazeDepReprojectEnable`) but they are vendor integrations and are not a general gaze-driven path on Linux.
So: correct gaze is published end to end, and whether anything foveates is the application's decision.

There is also **no status icon for eye tracking in SteamVR**, and nowhere to put one: the status row lists
tracked devices, while eye tracking is a component of the HMD. The built-in icon sets are `Default`, `HMD`,
`Controller`, `Tracker` and `TrackingReference` - no eye set, and no eye artwork outside the dashboard's own
settings glyph. Adding a row would mean registering a synthetic `Tracker` device, which every application
enumerating trackers would then see; that was judged not worth it.

### Tools for this

`pimax-control --measure` fits the mapping (five targets, ~10 s), saves it and tells the driver to reload.
`--gaze` draws a ring that follows the reported gaze, which is how the mapping was judged in the end: by eye,
in ten seconds, instead of by argument. `--calibrate` runs the nine-point sequence (five dark, four white) with
a visible animated target and a driver-held wear latch. The driver side is the control socket described in
ARCHITECTURE.md.

### Prior art

[tobiifree](https://github.com/Aetherall/tobiifree) implements this for the standalone ET5, and settles two
questions that would otherwise be guesswork:

- **The device fits and commits the model.** `CALIBRATE_POINTS_APPLY` is "fits and commits the model" — so
  the 74 KB blob is device output that the host stores, not host math from a proprietary SDK. That was the
  single biggest risk in this feature and it is gone.
- **Op numbers differ per firmware.** Their add-point is `0x408` where this unit answers to `0x407`, and they
  list ops not tried here: `0x424` clear, `0x406` add 2D, `0x42F` eye apply, `0x460` stimulus. Their note
  that points are *silently discarded* without `CALIBRATE_START` matches this unit only in spirit — here
  they are rejected with `0x20000508` instead of acked.

Their `0x5a0` display-area payload, if it ever is needed, is `00 00`, then three point TLVs (top-left,
top-right, bottom-left, in mm), then tag `0x10100` and u32 `0x3039`.

Smaller unknowns, none of which block anything:

- The device advertises stream type **15**, which the Pimax runtime logs as unmapped. Device stream
  *types* are small integers (3, 4, 5, 7, 8, 0x10, 0x11, 0x17, 0x1d, 0x21) while `0x5xx` are the PRP
  layer ids; how the two numberings relate is not established.
- Ops `0x51e`, `0xc58`, `0x3f3`, `0x4ba`, `0x4ce` and `5000` remain unidentified.
- The control-transfer timestamp method ("ctrl1") suggests the transport uses control requests beyond
  `0x41`/`0x42`.
- **Gaze accuracy has never been validated against a known target.** The published axes were measured
  with a beep-cued test and are correct in direction and sign, but nobody has scored the error in
  degrees, because doing so needs a calibration that the device does not have.

## 6. Tools

- `build/tobii_probe` (`tools/tobii_probe.cpp`) — raw usbfs, no libusb:
  `info`, `listen`, `session`, `subs [secs] [ids...]`, `variants`, `full`, `sweep`, `ops`,
  `getprop <lo> <hi>`, `trystart`, `idle`, `helloep <ep>`, `send`.
- `tools/tobii_frames.h` — the handshake frames captured from `tobiifree`, which the device accepts.
- `scripts/99-pimax-tobii.rules` — udev rule for `2104:0220` / `2104:0102`, scoped so a standalone
  Tobii device is unaffected.
- `tools/dev/tobii-gaze-test.sh` — re-arms the tracker and re-subscribes across unplug/replug, so a
  wearing session is captured whenever it happens (the headset cable has to be unplugged to don it).
