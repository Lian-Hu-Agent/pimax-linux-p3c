# Controllers

Both hands track, and every input the hardware has is published. This is the reference for the report
format and for what the driver does with each field.

## Where the data comes from

The headset does all controller tracking itself and relays the result over the same HID interface as
everything else. There is no second USB device, no separate interface and no report IDs — the descriptor
declares one 1024-byte input report. The PC's job is only to decode and publish.

## Report layout (`0x72` / `0x73`)

The type byte is assembled by the producer (`uploadControlerData()` in `libVrWiredMode.so`) as
`0x40 | (hand ? 1 : 0) | mode << 4`:

- bit 0: **0 = left, 1 = right**;
- the `0x10`/`0x30` part is **pose mode** — both values appear when the controller state carries a
  pose, and `0` when it does not (`0x42`/`0x43` for a hand with no pose). That is the "`0x20`
  toggles for reasons unknown" this document used to record: it is one bit of a two-bit mode field.
  Mask with `0xDF` before comparing, as the driver does.
- The low nibble is *not* enough — `0x72 & 0x0F == 2` — and matching on the nibble silently drops
  the left hand.

| offset | type | meaning |
|---|---|---|
| 0x00 | u8 | type, as above |
| 0x01 | u64 | device timestamp, ns. The dword at `0x05` is its **high half** — an earlier note read a constant `1172` there, which no captured report contains |
| 0x09 | 3 × f32 | position, metres, in the headset's SLAM map |
| 0x15 | 4 × f32 | quaternion x, y, z, w — the IMU's attitude |
| 0x25 | 3 × f16 | a vector, from the qvr controller state at `+0x90` (`layouts::f16ToF32` in `src/transport/Layouts.h` decodes them) |
| 0x2B | 3 × f16 | a vector, from `+0x28` |
| 0x31 | 3 × f16 | a vector, from `+0x1c` |
| 0x37 | i8 | **joystick X**, 0 = centre, + = right |
| 0x38 | i8 | **joystick Y**, 0 = centre, + = up |
| 0x39 | u8 | trigger travel, analog (0..255) |
| 0x3A | u8 | grip travel, analog (0..255) |
| 0x3B | u8 | buttons: `0x01` A/X, `0x02` B/Y, `0x04` menu, `0x08` stick click, `0x40` Pimax "pi" |
| 0x3C | u8 | touch: `0x01` A/X, `0x02` B/Y, `0x08` joystick, `0x10` trigger, `0x20` grip, `0x40` pi |
| 0x3D | u8 | battery, percent |
| 0x3E | i32 | **grip force** — the measured squeeze in the low 16 bits (full scale ~32768), upper half 0 in every capture. See "Grip force" |
| 0x42 | 3 × f16 | a fourth vector, from the qvr controller state at `+0xc0` |
| 0x48 | — | last byte the producer writes; the rest of the 1024-byte report is unused |

**The three vectors at `0x25`/`0x2B`/`0x31` are IEEE 754 binary16, not integers.** The old "raw IMU:
accelerometer in Q15, angles that wrap like i16" came from reading those half-float bit patterns as
`int16`; the producer converts each with a `float -> half` routine. The sibling 59-byte uploader
(`UploadHmdData`, used in another mode) names its three half-vectors *velocity*, *acceleration* and
*angleVelocity* in the same order, which is the best available reading — but no capture of a
controller moving through known motion has been taken, so the order is not yet proved.

Every bit above was established by measurement: hold one control at a time and diff the payload against
a hands-off baseline. Moving a whole payload dump at 10 Hz to `/tmp/pimax-ctrl-full.txt` while
`/tmp/pimax-ctrl-debug` exists is built in for the next unknown field.

Two of these cost real time and are worth not re-deriving:

- **The joystick was never located**, so both axes were published as a hardcoded `0.0` — the sticks were
  dead by construction, not mis-mapped. Full right reads a steady `+127`, full down `-127`, and releasing
  returns both bytes to exactly `0`, so no deadzone is applied.
- **The trigger and grip do ramp.** An earlier note here claimed they only read 0 or 255; that was an
  artefact of the capture, not the protocol.

## What is published

The controller type is **`oculus_touch`**, which is the profile whose input set matches this hardware: A/B
on the right, X/Y on the left, joystick with click and touch, trigger and grip as value + touch. The
Index/knuckles identity used earlier had no X/Y and no thumb rest, and those inputs were simply absent
from the bindings UI.

| component | source |
|---|---|
| `/input/{a,b,x,y}/click` and `/touch` | `0x3B` / `0x3C` |
| `/input/system/click` | menu bit — this hardware has no separate system button, and without it SteamVR offers no dashboard or laser pointer |
| `/input/trigger/click` and `/value` | `0x39`, click above half travel |
| `/input/grip/click` and `/value` | `0x3A`, click above half travel |
| `/input/joystick/{x,y,click,touch}` | `0x37`, `0x38`, `0x3B`, `0x3C` |
| `/input/pimax/{click,touch}` | `0x3B` / `0x3C` bit `0x40`, **deliberately unbound** |
| `/output/haptic` | **the motor** — see Haptics below |
| battery | `0x3D`, published as a percentage when it changes |

`Prop_DeviceIsCharging_Bool` is deliberately not published — no charging bit has been identified, and
guessing would put a lightning bolt on the icon that means nothing.

The **Pimax button** (marked "pi" on the housing, bit `0x40` in both the button and touch bytes) is
registered under its own paths and no SteamVR action reads it, so pressing it does nothing. On Windows it
opens Pimax Play; here it is reserved for the settings panel. **The left hand's pi button is unmeasured** —
no change was seen in those bytes on the left during the capture.

There is no menu touch bit anywhere in the payload: a five-second touch of that button changed no byte of
the 1024 received, so nothing is published for it.

## Grip force

Bytes `0x3E`/`0x3F` are a single analog squeeze measurement of the handle — `value = 0x3E | (0x3F << 8)`,
full scale about 32768.

| stimulus | reading |
|---|---|
| at rest | `00 00` |
| one to four fingers resting on the grip, no squeeze | `00 00` (only touch bit `0x20` appears) |
| trigger pressed, grip untouched | `00 00` |
| pi button touched or pressed | `00 00` |
| grip squeezed | rises and holds, e.g. `69 6B`, falls back on release |

Correlation with the grip byte is +0.62/+0.70, with the trigger +0.10/+0.34. A graded squeeze settles the
byte order: a third of travel reads 6953 rising to 27429 when firm, where big-endian reads 8483 → 9579,
which is flat and therefore wrong. Finger counting is ruled out — four fingers on the grip produced
nothing.

It is the `GripForce` field in Pimax's own state model and the `/input/grip/force` component. **This
driver deliberately does not publish it**: nothing in the `oculus_touch` profile consumes it, so it would
add a component that changes nothing a wearer can see. It belongs with the settings panel, and the
averaging has to land in the same change — single bits toggle during a steady squeeze (`0x1B`↔`0x2B`,
`0x2B`↔`0x6B`), so raw samples would flicker between two levels with the hand motionless.

## Pose

Both controller streams are **absolute in the headset's SLAM map**, and they are published verbatim:

- `controller.frameFix = "none"` and `controller.useImuToDevice = false`. World-space quarter turns
  collapse into axis permutations, which is why rolling a controller made the model pitch.
- `tracking.deviceUpAxis = "X"` — the device's up axis, measured.
- The pose the render model sits at comes from the render model's own `tip` component, published as
  `qDriverFromHeadRotation`/`vecDriverFromHeadTranslation`.

**Sub-millimetre jitter is the device's SLAM, not this driver.** Both hands drift 2–3 mm over 10 s while
stationary, and the left hand is noisier than the right (0.28 mm raw against 0.07–0.09 mm), which is an
asymmetry in the headset's own tracking. Publishing zero velocity changes nothing measurable; a smoothed
velocity estimator bought 0.3 mm at the cost of 2 mm of lag under acceleration, which is felt. Nothing
here can remove it without adding latency, so nothing does.

`poseTimeOffset` is 0 despite the report carrying a device timestamp at offset 1.

## Haptics

The motor is driven by one HID message, type `0x1D`:

```
payload[0] = 0x1D
payload[1] = device     0 = left, 1 = right
payload[2..5] = float   amplitude 0..1 (IEEE-754, little-endian)
payload[6..9] = int32   effect time in milliseconds
```

**The amplitude really is a float.** Sending an integer there produces a denormal close to zero,
which the headset reads as amplitude 0 and the motor stays silent — hours were spent on exactly that.

The headset's own service does the rest. `libVrWiredMode.so` in `PimaxVrWiredMode.apk` exports
`handleControllerVibrate`, which reads those three fields and writes
`/sys/class/pimax_controller/controller_{left,right}/`:

| node | value |
|---|---|
| `vibrator_strength` | `amplitude * 127`, unless the device property `persist.sys.pmx.vibrator.strength` overrides it |
| `vibrator_effective_time` | the effect time, in ms |
| `vibrator_total_time` | 0 |
| `vibrator_run` | `1` — this is what starts the motor |

**There is no frequency control.** The motor is one amplitude and one duration; the "high resolution"
zaps and bumps Pimax Play produces are simply short pulses at different amplitudes arriving in quick
succession. `VREvent_Input_HapticVibration`'s `fFrequency` is therefore ignored — nothing in the
hardware or the headset's sysfs interface corresponds to it, and `wVibrate` (Pimax's own test tool
interface inside the headset) offers only `strength 0~2` plus effect/idle/total timing:

```
wVibrate deviceId 0 strengthLevel     strength 0~2
wVibrate deviceId 1 effectTimeMs      effect time in ms
wVibrate deviceId 2 idleTimeMs        idle time in ms
wVibrate deviceId 3 totalTimeMs       total time in 0.1 s
wVibrate deviceId 4                   start vibrating
wVbrCmd  deviceId level effect idle cnt
```

SteamVR delivers a pulse as `VREvent_Input_HapticVibration` on the driver's event queue, naming the
component it triggered, with `fAmplitude` (0..1) and `fDurationSeconds`. `Provider::RunFrame` matches
that component against each controller's `/output/haptic` handle and sends one message; `fAmplitude` is
scaled by `controller.hapticScale` and the duration becomes milliseconds. A pulse shorter than a
millisecond is sent as 1 ms rather than 0, because a zero-length effect leaves the strength written but
never starts the motor. An amplitude of 0 is sent as-is, which stops a running buzz.

Two ways to check it:

- `pimax-probe haptic --side 0|1 --amp 0..1 --ms N` posts the message straight at the headset.
  `--value N` sends a raw u32 instead, for checking the encoding itself. This is how the protocol was
  verified — the headset's own `vibrator_*` nodes can be read back over adb while
  it plays, which is what proved the amplitude field was a float and not an integer.
- `build/haptic_test` is an application-side check: it calls `IVRSystem::TriggerHapticPulse` while
  SteamVR runs, so vrserver routes the pulse to the driver's `/output/haptic` component. If the motors
  run, the whole chain works rather than just the wire format. `--sweep` steps the amplitude up in ten
  stages on each hand.

## Status-window icons

The SteamVR status window shows the controllers with their own icons rather than the grey generic ones,
and tells the two hands apart: `resources/driver.vrresources` declares `LeftController` and `RightController`
icon sets, which is the same structure Valve's `indexcontroller` driver uses. SteamVR picks the set from the
controller's assigned role, not from its serial number.

The art is Pimax's own (`crystal_controller_status_*` in a Pimax Play installation). Pimax itself gives both
controllers one `CrystalController` set, so a left and a right look identical in their status window. Here
the left set is that art byte for byte and the right set is the same images mirrored, following Valve's
convention that the ring sits on the outside of the hand. Provenance, the exact mirroring, and why
`DeviceStandby` maps to the `off` image are in `resources/icons/README.md`.

A driver declares these as **paths under its own `{driver}` prefix**, so the installer has to have copied
`resources/` into the driver directory — the icons are not embedded and nothing about them lives in code.

## Configuration

| key | shipped | effect |
|---|---|---|
| `typeLeft` / `typeRight` | `oculus_touch` | which SteamVR profile and bindings apply |
| `publishTouch` | `true` | touch components. **If this is false the components exist and never update** |
| `analogRateHz` | 125 | cap on analog publishes; a per-frame flood starves the compositor |
| `publishVelocity` | `true` | publish derived velocity |
| `lostMs` | 10000 | how long a silent hand stays "tracking" before SteamVR is told it is gone |
| `powerOffOnExit` / `powerOffOnStandby` | `false` | honour SteamVR's own power-off action, per hand |
| `debugPose` | `false` | per-sample raw/published pose dump, ~4 lines/s per hand |

`frameFix`, `useImuToDevice`, `hasAnchor` and the `position*` offsets remain as experimental switches and
should be considered dead: the shipped configuration publishes the device pose unchanged.

## Power

The hands are powered through the headset's radio, not by the PC. **When the headset shuts down they
switch off by themselves** — the LEDs go yellow first, while the radio link is being taken down, and then
they go out. Nothing needs to be sent for that, and pressing the Pimax button on a hand wakes it again.

`pimax-probe shutdown` still asks for an explicit power-off before shutting the headset down. That is
belt-and-braces rather than a requirement: it is immediate where the automatic path takes a few seconds.

Per-hand control exists if it is ever needed. The headset's `pictrlsvr` owns
`/sys/class/pimax_controller/controller_{left,right}/{poweroff,connect_status,battery}` as root, and its
`0x1C` ioctl dispatcher will run a shell command on request (`execShCmd`), which is what these use:

```sh
pimax-probe controllers status   # connect status and battery, read through that shell
pimax-probe controllers off      # power both hands off now
pimax-probe controllers wake     # write the controller ids to .../mgr/wakeup_dev
```

SteamVR's own "power off controller" action can be honoured too, through two config keys, **both off by
default** because a powered-off controller then needs its button pressed:

| key | effect |
|---|---|
| `controller.powerOffOnExit` | powers both hands off when SteamVR exits |
| `controller.powerOffOnStandby` | powers that hand off on SteamVR's standby request, and sets `Prop_DeviceCanPowerOff_Bool` so the action is offered |

Claiming `Prop_DeviceCanPowerOff_Bool` while ignoring `EnterStandby` would put an action in SteamVR's UI
that does nothing, which is why it is only claimed when `powerOffOnStandby` is set.

## Gotchas

- **`publishTouch` defaulted to `true` in `Config.h` and once shipped as `false`.** The code looked
  correct and the sensors looked broken. A default that disagrees with the shipped config is
  indistinguishable from a hardware fault; both are `true` today, and a mismatch here is the first thing
  to check if touch stops working.
- **HID ownership is exclusive** in practice. `pimax-probe` cannot read the device while SteamVR holds it;
  it fails to open rather than splitting the report stream.
- **Do not change the mapping to fix something visual.** If the pointer does not follow the controller,
  the answer is in the transform, not in nudging offset degrees until it looks right.
- `pkill -x` truncates names longer than 15 characters, and `pkill -f` matches the invoking shell's own
  command line.
