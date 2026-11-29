# 6DoF tracking

Positional tracking is real and working, and the PC does almost none of it. The headset runs its own
visual-inertial SLAM on the XR2; what arrives over HID is the result, and the driver's job is to get it
out of the device intact and publish it honestly.

This replaces the original plan - a host-side Basalt VIO backend fed by the two tracking cameras. That
work was written, never needed, and has been deleted. The cameras are never opened on the PC.

## What the headset sends

Three fields matter, all in the `0x31` telemetry record (see [PROTOCOL.md](PROTOCOL.md) for the full
layout):

| field | contents |
|---|---|
| quaternion at `0x15` | the headset's own attitude, from QVR's Mahony AHRS — already gravity-referenced |
| gyro at `0x35` | body angular rate, the source of the published angular velocity |
| triple at `0x31` | **velocity**, metres per second, in the SLAM map |
| triple at `0x09` / `0x25` | **polymorphic**: gravity direction when VST is on, the headset's **position** in the SLAM map when SLAM is running |

The polymorphic triple is the trap that cost the most time. Read as a position while VST is on, it is a
unit gravity vector; read as gravity while SLAM runs, it is a position. Which one it is depends on the
stream state, not on the offset.

## VST must be off

`vstEnable 0` (`tracking.clearVst`, on by default) is what starts SLAM. With the passthrough stream
enabled the headset keeps the cameras for video, does not run SLAM, and never reports a position. This is
why VST passthrough is not a feature of this driver: turning it on takes 6DoF away. That is a hardware
constraint, not an unimplemented feature.

The driver sends `vstEnable 0` once, as soon as the device is up, and logs it.

## Position: the device's, not ours

Two sources exist and the device's map position wins wherever it is available:

1. **`mapX/Y/Z` from `0x09`** — the headset's position in the *same map the controllers report in*. This
   is preferred because controller poses are absolute in that map, so headset and hands agree without any
   calibration step. It is latched as soon as SLAM is running — `vstCleared_`, not "once velocity has
   been seen": gating on velocity meant the anchor, and therefore the controllers, only appeared after
   the wearer happened to move.
2. **Integrated velocity** — the fallback. The `0x31` triple is a velocity, not a position: it spikes
   while the head moves and returns to zero when it stops, and publishing it directly makes the wearer
   snap back to the origin every time they stand still. Integrating it gives position, with:

   - `deviceVelocityDeadband` (0.008 m/s) below which nothing integrates, because the device's velocity
     is not exactly zero at rest;
   - `integrateOffHead` (off): nothing integrates while the headset is unworn. Handling a headset makes
     its SLAM hallucinate motion, and one session of putting it on and taking it off accumulated 0.9 m of
     false displacement — which reads as the controllers being in the wrong place, because they carry an
     absolute pose while the headset does not;
   - `deviceVelocityLeakPerSecond` (0): an optional bleed, available because a slow bias still
     accumulates when the wearer is merely sitting still.

**The anchor is latched once and never re-latched.** On the first trustworthy sample the map position
becomes `mapAnchor_`, and the published position is `mapPos - anchor`, so the wearer starts at the world
origin. A moving anchor would drag the controllers around with the wearer.

## What is published

`tracking.passThroughDevicePose = true` (shipped default) publishes the device's pose rather than a
reconstruction:

- **rotation**: the headset's own quaternion, extrapolated forward over the display horizon by the
  measured body rate. Not integrated, so there is no second integrator to drift or lag.
- **position**: as above, plus `eyeHeightMeters` (1.6 m by default) so the world is at a sensible height.
- **angular velocity**: the body-frame gyro rate, published directly; SteamVR applies its own
  tracking-space conversion.
- **acceleration**: zero, always. This headset exposes no accelerometer — the `0x31` packet's
  acceleration field reads zero in every sample, and the gravity triple is a *direction*, so feeding it
  into `vecAcceleration` would tell SteamVR the head is accelerating at 9.8 m/s².
- `deviceUpAxis = "X"` — the device's up axis, measured, not assumed.

There is a 3DoF fallback path (orientation tracker with no position) which is kept out of the way
whenever the device is tracking: it would otherwise overwrite a real device position with eye height.

## Prediction and timing

The horizon is QVR's own budget rather than a guess: the sample refers to a point 0.5 ms before its
timestamp (`imuSensorDelayMs`), the displayed frame represents the middle of a 10 ms exposure 5 ms later
(`halfExposureMs`), plus the configured `predictionMs` — all clamped to `maxPredictionMs` (30 ms). Mean
applied prediction at runtime has been measured at 6.2 ms.

## While nobody is wearing it

The pose is published **frozen**, with linear and angular velocity zeroed. SteamVR treats pose motion as
activity and wakes the display for it, so a headset carried across a room would otherwise wake the
runtime: the wear signal says "unworn", the motion says "active", and motion wins. Freezing keeps the
device tracking as far as the runtime is concerned — frames still arrive — while removing the only signal
it wakes on.

The wear latch starts at "worn" for the same reason, so the very first frames after SteamVR starts are
published live rather than frozen; it clears to "unworn" through the normal path if the headset is in fact
on a desk.

The pose stays **valid** rather than being marked out of range. "Out of range" is a lie when the headset
is tracking perfectly and simply is not being worn; presence is the truthful channel and is driven by the
wear latch (see [EYE-TRACKING.md](EYE-TRACKING.md)).

## Recentring

**SteamVR's own recentre button, with no driver involvement.** The driver declares which universe exists
(`Prop_CurrentUniverseId_Uint64`) and deliberately does *not* supply the chaperone geometry, so SteamVR
owns the play space: it can run Room Setup, its commit has somewhere to land, and its recentre rewrites
the standing zero pose that the runtime then applies.

The two wrong arrangements, both tried:

- **Driver supplies the chaperone** (`chaperone.provide = true`): SteamVR has a play space immediately and
  never prompts for setup, but it then hides Room Setup, and recentre updates a zero pose belonging to a
  universe it believes the driver owns - so nothing moves.
- **Driver supplies nothing**: Room Setup appears, but there is no universe, and committing fails with
  `Failed to commit chaperone working set because no universe was set`. The play space can never be saved.

### The pose has to stay live while setup is incomplete

Room setup asks the wearer to put the headset down, which collides with the rule that the pose is frozen
while unworn - setup then has nothing to track. The one thing in SteamVR that says "the play space is not
usable yet" is `VRChaperone::GetCalibrationState()`, and any value in the error range means room setup
cannot complete. The guide polls it once a second and, while it reads as uncalibrated *or* the setup app is
running, holds a **wear-override lease** on the driver.

Two signals rather than one, because they answer different questions: the calibration state covers a fresh
install, a wiped chaperone or a new universe, and the running setup app covers redoing a setup that is already
valid.

### Room setup crashes the runtime *after* committing - SteamVR's bug, not ours

Measured twice, on 2026-11-15: completing room setup commits the play space
(`VREvent_ChaperoneRoomSetupCommitted`), and then SteamVR's own setup tool dies of `__stack_chk_fail` - stack
smashing detected - inside its bundled Mono runtime (`steamvr_room_setup_Data/Mono/x86_64/libmono.so`). Because
it dies *while holding* one of the runtime's IPC mutexes, the compositor logs `IPC: recovering abandoned mutex`,
then `Destroying a held mutex`, then aborts on:

```
ASSERT: "pthreads futex robust_list is corrupt" at vrcore/src/ipcposix.cpp:217
```

and vrserver follows. The play space **is** committed before this happens, so a SteamVR restart comes back with
the setup intact; nothing in the driver needs undoing.

What the driver did at that moment, from the log, was ordinary: the guide released its wear-override lease on the
commit event, presence went absent, the panel went to standby 7 s later, and the headset was put back on. There is
no driver call in the crash path.

Two things were fixed on our side as a result, both about how the apps behave when the runtime disappears:

- **Pimax Control aborted inside `vrclient.so`** when any OpenVR call was made after vrserver died - SteamVR's
  client library asserts rather than returning an error, so the crash took our process with it. The overlay probe
  was not enough (it only proves the *compositor* is answering, while the event pump talks to vrserver), so the
  app now asks the kernel once a second: `pimax::processRunning("vrserver")`.
- **Textures were released after the GL context was gone**, a segfault during static destruction at exit; see
  `AGENTS.md`.

### The wear latch starts *worn*, on purpose

`gWearState` is initialised to 1, not 0. That is deliberate and it is load-bearing: **SteamVR only recognises an HMD
that is sending a pose**. A driver that reports "nobody is wearing this" from its first frame withholds the pose, the
runtime has nothing to detect, and the headset does not appear - and later evidence does not bring it back without a
restart. So the driver claims a wearer from the start and lets the evidence take it away: the first reading with the
sensor and the eyes both clear for three seconds drops the latch, which on a headset sitting on a desk happens about
three seconds after startup.

The cost is a real one, and worth knowing rather than "fixing": for those first seconds the log says

    presence: present (wear 1, sensor 0, eyes 0)

which is a wearer the driver has no evidence for, and anything that trusts the latch in that window acts on it. The
dashboard did exactly that - it asked the headset for controller identity on the strength of it - and got silence,
because an idle headset does not answer its own shell. **If something must not act on an unverified wearer, gate it on
the sensor and the eye samples, not on the latch.**

### Two ways to say someone is there: override and lock

The driver has two conditions that keep the pose live, and they are deliberately not the same one.

| | **wear-override** | **wear-lock** (calibration lock) |
|---|---|---|
| question | "someone is here, even though the headset is on the desk" | "the headset is being worn - do not decide otherwise" |
| the wear latch | **untouched**: sensors and eyes still decide | **forced worn**: the latch makes no transitions of its own |
| wakes the panel | no | yes, with the same side effects as a natural wear transition |
| presence reported to SteamVR | true | true |
| pose frozen while off-head | no | no |
| `calib=1` in the state region | no | yes |
| held by | the guide while setup is incomplete; `pimax-probe wear-override [secs]` | the calibration run; `pimax-probe wear-lock [secs]` |

**Override is advisory, lock is authoritative.** During room setup the headset really is off the head, and the
latch is right to keep saying so - what setup needs is a live pose and a present wearer, not a lie about the
latch. During a calibration the opposite is true: the tracker has been handed to the calibration session, so the
eyes *cannot* arrive, and the evidence that normally proves wearing is switched off by design. The lock suspends
transitions and forces "worn" (waking the panel on the way), because a wearer looking at the calibration target
is not a claim that has to be re-derived from a device that is busy.

Merging them would break both. Override would then force a worn latch - leaving the headset "worn" after setup,
and suppressing the wearing guide through `calib=1`. And the lock cannot be softened to advisory-only: with the
tracker released there is no eye evidence to keep the latch alive.

Both are **leases over the control socket**: the app asks for one and holds the connection. The connection is
the lifetime - a guide or calibration run that dies closes its socket, and the condition ends with it. That is
what the heartbeat files these replaced were emulating: they carried an expiry timestamp, were re-read and
re-written a few times a second, and existed mainly so that a dead writer could not leave the headset stuck
claiming to be worn.

The driver publishes `calib=1` in the shared state region while the lock is held, which is how the guide knows
not to appear over the calibration target even though the headset reports itself as worn.

A driver cannot apply the recentre itself: `openvr_driver.h` exposes no chaperone API, so there is no way
to read the zero pose and rotate the pose we publish. The runtime has to own it.

Pitch and roll are never touched by a recentre; only the heading, because the device's attitude is already
gravity-referenced and resetting the vertical would be a lie.

## What is honestly unknown

- **Drift and scale are the vendor's.** The SLAM is Pimax's; this driver neither improves nor measures
  it. No independent figure for drift over distance has been taken.
- **Recovery from SLAM loss** is the device's behaviour, not ours. If it loses the map, the position
  jumps; the anchor makes that a jump within our world rather than a re-calibration.
- **The 3DoF fallback is untested on hardware** in the shipped configuration, because pass-through has
  worked since bring-up.
