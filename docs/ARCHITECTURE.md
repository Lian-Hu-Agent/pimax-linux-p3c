# Architecture

The driver is a single OpenVR server-side plugin loaded into `vrserver`, plus one separate application
that SteamVR launches. There is no daemon and no host-side estimator: everything the driver needs arrives
on two USB channels, and everything it computes happens in-process. The apps talk to it over a small local
control socket (below), but no part of the pose or display path depends on that socket.

## The Windows stack, mapped

| Windows component | Role | Here |
|---|---|---|
| `PiPlayService.exe` / `pi_server.exe` | device service: HID, SLAM driver, controller driver, property broker | the driver itself — `DirectXR2` owns the HID interface |
| `driver_aapvr.dll` | SteamVR driver: HMD, display component, controller input | `driver_pimax.so` |
| `pimax_slam.pi.dll` | visual-inertial 6DoF on the PC | **nothing** — see below |
| `LibMagicD3D1164.dll` / D3D11 compositor | lens warp, hidden-area stencil, presentation | SteamVR's Vulkan compositor + the driver's distortion mesh |
| `driver_lighthouse.dll` | base-station tracking for the lighthouse faceplate | SteamVR's own `lighthouse` driver |
| `tobii_stream_engine.dll` | eye tracking | `EyeTracker` — TTP over HID, see [EYE-TRACKING.md](EYE-TRACKING.md) |
| D3D11 pipeline | VST passthrough | not implemented: enabling the VST stream stops the headset's SLAM |

The one structural difference that matters: **on Windows the PC does the VIO and on Linux the headset
does.** The XR2 module runs its own SLAM and reports the result over HID, so the tracking cameras are
never opened by this driver. Publishing that result is the whole of 6DoF here — see
[TRACKING-6DOF.md](TRACKING-6DOF.md).

Pimax's `aapvr` driver implements `IVRDisplayComponent_003`, `IVRVirtualDisplay_002`,
`IVRDriverDirectModeComponent_009`, `IVRCameraComponent_003` and `IVRCompositorPluginProvider_001`. This
driver implements `IVRDisplayComponent_003` only. The headset is a DisplayPort monitor, SteamVR's
Vulkan compositor applies the warp. The only presentation path that has been built and tested is KWin on
Wayland leasing the output (`wp_drm_lease_device_v1`); X11 and other compositors are untested, see
[DISPLAY.md](DISPLAY.md#display-server-support).

## Process and thread layout

```
vrserver
 └── driver_pimax.so
      Provider ............... IServerTrackedDeviceProvider
        HeadsetDevice ........ ITrackedDeviceServerDriver + IVRDisplayComponent
          HeadsetDisplay ..... pure geometry and distortion (no OpenVR types)
          OrientationTracker . quaternion maths, recentre, prediction
          DirectXR2 .......... HID owner: handshake, telemetry, controller relay
        ControllerDevice x 2 . poses, buttons, touch, joystick, battery
        EyeTracker ........... Tobii TTP session, gaze, auto-IPD
        AudioRouter .......... PipeWire: finds the headset's DisplayPort sink and microphone

Pimax Control (separate process, launched and stopped by SteamVR)
          maps the driver's state region, draws the wearing guide
```

### Who owns the HID interface

hidraw gives each open descriptor reports in a round-robin fashion: two processes reading the same node
split the stream and both lose data. Ownership is exclusive and implicit — whoever opened it owns it:

- `vrserver` loads the driver, which opens the headset's HID interface, and holds it for the session.
- `pimax-probe` therefore **cannot run at the same time as SteamVR**. It fails to open the device rather
  than silently stealing half the reports.

The eye tracker is a separate USB device on a separate node, so it is unaffected; it only enumerates once
the driver asks the headset to expose it (`setTobiiEyeDeviceEnable 1`).

### Reading the wire: one layout declaration, not offsets at the use site

`src/transport/Layouts.h` holds a packed view of every report the transport decodes (`Stream31`,
`Controller72`, `SecondStream3`, `Status19`, `Ipd1B`, `Announce06`, `ReplyHeader`, `Property0C`,
`RequestHeader`, `TextHeader`) with a `static_assert` on each documented offset. `dispatch()` casts the
read thread's buffer once with `layouts::wireView<T>()` and reads named fields; nothing is copied out of
the packet, and the guards (`size >= sizeof(layouts::Stream31)`) cannot drift from the struct they guard.
The document stays the authority: `pimax-probe selftest` decodes a synthetic record through both the
layout and `readLE`, and the two must agree field by field.

Each field is named for what the producer puts there, not for what the bytes looked like: `0x6D` is one
byte of battery, `0x6E` the wear flag, `0x89` the headset's Android screen state, and `Controller72`'s
timestamp owns the dword at `0x05` (an earlier note called that a 1172-byte declared length; 26 986
captured reports disagree). The offsets and names come from decompiling the APK that is installed on
the headset — `uploadHead()` and `uploadControlerData()` in `libVrWiredMode.so`, the same SHA-256 as
the copy in `tmp/device` — and each one that was touched on hardware says so where it is defined.
See [PROTOCOL.md](PROTOCOL.md) and [CONTROLLERS.md](CONTROLLERS.md).

Reads are unaligned, which is why the views carry `[[gnu::may_alias]]` and the header refuses to compile
on a big-endian host. `src/common/Bytes.h` still provides `readLE`/`readF32` for anything that is not a
view — the layout header's own tests, and callers that genuinely want a value copied out.

### The eye tracker is a shared device layer

`src/eyetrack/TobiiLink.{h,cpp}` owns the Tobii tracker (2104:0220): frame and TLV building, the session
handshake and init chain, subscribe, request/response with the gaze stream drained around it, and the
calibration ops. The driver's `EyeTracker` uses it for streaming and keeps only policy (retry, wear gating,
publishing); `tobii_probe` and the calibration UI use the same class.

This exists because the wire format punishes guessing, and every mistake was made at least once: replies
carry magic `0x52` (not `0x51`, which is a request, nor `0x53`, the gaze stream), bytes 16-19 of a reply
read `1` regardless of what happened, the real code is in bytes 24-27, and a response payload arrives as
bare chunks after the header that must be reassembled by the announced length.

### The wearing guide

The guide is one overlay, not a set of cards. Its texture is composited each time something changes, from
layers that answer different questions:

| layer | what it is | moves |
|---|---|---|
| backdrop | the head and its neutral ring (`head.svg`) | no |
| element | the headset (`headset.svg`) | with the measured position |
| ring | `correct-ring`, `move-ring`, `waiting-ring` | no |
| overlay | arrows for each stage (`*-overlay.svg`) | with the headset, except waiting |

The offset comes from the eyes' height in the capture volume: `0.5 - mean(left, right)`, scaled by 0.4 of the
card per unit of error. It is smoothed with the same filter the old card switching used, so the element follows
the real position rather than the sensor's noise. A centred element in the correct ring *is* the success
message - there is no separate "correct" card any more, which is why the guide no longer pops between states
while the wearer adjusts.

The frame is recomposed and uploaded only when the offset, the ring, the overlay or the overlay's offset
changes: a settled headset costs nothing, and an adjusting one costs one texture update per changed pixel.
Uploads go through GL (see the panel section) rather than the compositor's shared-memory pool.

Layers are composited on the CPU in straight (non-premultiplied) RGBA. The stage overlay is drawn last so the
instruction is never covered by the thing it is describing.

Every layer is loaded from SVG into a red placeholder box if its file cannot be read, and there is deliberately
no built-in fallback art: a guide that silently shows an older design hides the very fault it should announce.
The log names each file it loaded, so the placeholder is never the only evidence.

## The settings panel

`pimax-control --panel` is a second application entry in the driver manifest, launched by SteamVR like the
guide. It creates a SteamVR **dashboard overlay** (`CreateDashboardOverlay`) and draws a 1280x1080 page with Qt
offscreen. It owns no state of its own: everything it shows is read from the driver's **state region** (shared
memory - see below), and everything it does goes over the control socket or runs a tool as a child process.

The page is three blocks - headset, controllers, eye tracking - because those are the three questions a wearer
has. Each block holds its own state *and* the controls that respond to it, so a fault and the control that acts
on it are never in different parts of the page.

| block | shows | controls |
|---|---|---|
| Headset | device type, serial, protocol version, refresh rate, battery, worn | auto audio-switch, shut down |
| Controllers | per column: type, serial, battery, tracking | haptic test, unpair, pair |
| Eye tracking | tracker type and serial, tracking state, calibration hold, IPD | auto-IPD, calibrate gaze, measure mapping |

**There is no recentre control.** SteamVR owns the seated pose and offers recentre in its own dashboard, always
available; a second copy here would duplicate a control that already exists, in a place nobody looks for it.

**Unpair and pair are real controls**, over the headset's own `0xEA` command (`docs/CONTROLLERS-PAIRING.md`).
They are deliberately not symmetric in the interface: unpair acts on a connected controller and its text says what
the wearer will see (the LED turns blue), while pairing can only work into a controller that is already awake and
advertising, so its hint says *press its button first* - and a pair request against a sleeping controller is
reported as "no controller appeared", never as success. The device does not acknowledge either command.

**Shutting the headset down takes two presses.** It is the only control here that cannot be undone from here -
the headset has to be switched on by hand - so the first press arms it for eight seconds (the button turns bright
red and says so), and the second within that window commits. The first press asks the driver to arm, which
returns a token valid for eight seconds; the second press sends that token, so a bare `shutdown-headset`
line from anything else is refused. The driver then powers the controllers off, blanks the panels, then
sends the device's own `shutDown` ioctl. Verified from the dashboard on
2026-11-15: armed, committed, and the headset went down with it.

### Settings live in the config file

A dashboard choice is stored in the config file - the user layer `~/.config/pimax/pimax.json`, which the loader
already reads over the shipped default. Anywhere else is a second place to look, and nobody expects their choice
to be somewhere they never put it.

| control | what it changes | where the state lives |
|---|---|---|
| Auto-IPD: on/off | `eyeTracking.autoIpd` | **user config file** - written on every change |
| Calibrate gaze | the tracker's own model | committed by the device |
| Measure mapping | the per-wearer gaze fit | `~/.local/share/pimax/gaze-map.json` (a measurement) |
| Auto audio-switch | `audio.autoSwitch` | **user config file** |
| Shut down, haptics, pairing | nothing persistent | - |

`config::setUserBool` / `setUserNumber` / `setUserString` are the driver's only writers of user config, so a new
control cannot end up memory-only by accident. The write edits one key and preserves every other key in the file
- a rewrite from the parsed struct would drop anything the driver does not model - and goes through a temporary
file and a rename, so a failed write leaves the old config rather than half of one. `Provider::Init` logs every
dashboard setting and the file it resolved from, so a control that forgot to persist shows up as `not stored` at
the next start; `pimax-probe selftest` round-trips one through a scratch config home.

Only the auto-IPD toggle is a *setting*. The other controls produce results, which belong where they are
produced: the calibration is committed by the tracker itself and the mapping is a measurement.

### The surface

Two things about it are load-bearing. Pointer events need `VROverlayFlags_MakeOverlaysInteractiveIfVisible`,
without which a third-party dashboard page is visible and completely dead to the laser. And the page reaches the
compositor as a **GL texture** through `SetOverlayTexture`, never as a repeated `SetOverlayRaw`, which exhausts
vrserver's shared-memory blocks and takes the compositor down with it. Uploads happen on a state change, a press
and a release - nothing on the page changes continuously, deliberately.

**Numbers that arrive as text are parsed with `pimax::parseDouble`, never `atof`.** `atof`/`strtod` obey
`LC_NUMERIC`, and a desktop set to a comma decimal separator turns `69.1234` into `69` - silently, because
parsing simply stops at the point. Qt adopts the environment locale for the whole process, so a tool linked
against it is exposed even if its own code never touches the locale. This was found when the panel's state came
through a text file and *every* decimal in it was truncated (IPD, gaze, pupils) while the headset reported them
correctly - the visible symptom was only "the IPD looks rounded". That is one reason the state is binary now;
`from_chars` stays for the text that remains (arguments, sysfs, fixtures), and `pimax-probe selftest` parses a
value under a forced comma locale so the trap cannot come back quietly.

**The page says when the driver is not talking.** A state region that stops being published to leaves the last
snapshot in place forever, which looks exactly like a working headset that has not moved. So silence draws one
line, only while it is true: no region at all, or nothing published for three seconds. Absent values render as
`-` rather than a confident zero, and so do the identity fields the protocol does not report (controller
serials). A mapping also outlives the driver that made it, so a stale read detaches and re-attaches - that is how
the page picks up a *new* driver's region after a SteamVR restart instead of showing frozen numbers.

`--panel-preview FILE` paints one page from a **text fixture** and writes it as raw RGBA without touching the
runtime, so the layout and the warnings can be exercised without a driver or a headset. (`PIMAX_STATUS` points it
at the fixture.) That is how the block layout was checked before it ever ran in the headset, and the fixture
parser in the panel exists only for it - the live path reads the binary region.

Both entries are dashboard applications in the manifest, because SteamVR's autolaunch path covers only those:
the guide draws in world space, but registering it as a plain application meant it was never started at all.
SteamVR launches these apps when the dashboard opens, so killing either of them removes it until the dashboard
is opened again - which is why a manual `kill` of `pimax-control` leaves the wearer without a guide.

## The control socket

The apps cannot open the tracker, because the driver owns it. They ask the driver instead, over
`/tmp/pimax-<uid>/control.sock` (`ControlSocket`), one line per request and one per reply:

```
calib-start                    open a calibration session, pausing the gaze stream
calib-point3d <x> <y> <z>      one fixation, in the device's display units
calib-apply | calib-stop       fit and commit, then close the session
calib-retrieve <path>          save the stored calibration blob
calib-write-blob <path> [stream]  write a saved model back (0x456)
calib-open-realm               open the calibration realm (0x76c)
controllers <reason>           read both hands' serial and presence from the device
pair|unpair left|right|both    send the headset's 0xEA pairing request (no acknowledgement)
lens-config <halfIpdMm>        eye positions (0x5be), +/- half the IPD
display-area | set-display-area <hw> <hh> <z>   the plane calibration fits against
reload-gaze-map                re-read ~/.local/share/pimax/gaze-map.json
auto-ipd [on|off|toggle]       allow the guided lens tune to run, stored in the user config
audio-auto [on|off|toggle]     whether SteamVR may make the headset the default output/input, stored
                               in the user config (audio.autoSwitch); the device is brought up either way
haptic <side> <amp> <ms>       test pulse through the driver
shutdown-headset-arm           arm the one-way shutdown for 8 s and return a token
shutdown-headset <token>       power the headset off - not reversible from the host
calib-end                      resume the gaze stream
status                         what the driver is doing
ipd-tune | ipd-tune stop       request a guided auto-IPD tune, or abandon it; the outcome arrives in the
                               state region
wear-override                  hold the wear override while this connection stays open (advisory: presence
                               and a live pose, the latch untouched)
calib-lock                     hold the wear latch while this connection stays open (authoritative: the latch
                               is forced worn, the panel is woken, calib=1 is published)
subscribe                      hand over the state region (one descriptor, then no more traffic)
```

Three commands are **leases**: `wear-override`, `calib-lock` and a calibration session hold no state beyond the
connection. `wear-override` and `calib-lock` are the two ways to keep the pose live and they are deliberately
different - see "Two ways to say someone is there" in `TRACKING-6DOF.md`. A third case sits underneath both: the
latch **starts worn** so that SteamVR has a pose to detect at startup; see "The wear latch starts *worn*, on purpose"
in the same document before changing that initial value.

Two decisions worth keeping:

- **A socket, not a request file.** The connection is the lifetime: when the client dies the read returns
  zero and the driver resumes streaming immediately. A stale request file would leave the tracker paused and
  gaze dark until somebody noticed, which is the same failure the wear lock exists to prevent.
- **In `/tmp/pimax-<uid>/`, not `$XDG_RUNTIME_DIR`.** vrserver runs inside Steam's pressure-vessel container
  in its own mount namespace, so a socket under `/run/user/<uid>` exists only inside that namespace — it was
  visible under `/proc/<pid>/root/run/user/1000/` and absent from the host. `/tmp` is shared with the
  container, which is also why the driver's other IPC files work. The directory is mode 0700 and owned by the
  driver's uid; the socket is 0600, and every accepted connection is checked with `SO_PEERCRED` so another
  local uid is refused even if it can reach the path.

## Hot paths never ask the filesystem

An audit of every filesystem probe the driver makes, because a query that is harmless once becomes a problem at
stream rates - telemetry arrives at ~340 Hz and the eye stream at ~120 Hz:

| probe | was | now |
|---|---|---|
| `/tmp/pimax-presence-dump` (diagnostic dump) | `access()` per telemetry report, ~340/s | **deleted** |
| `/tmp/pimax-eye-debug` (raw gaze trace) | `access()` per eye frame, ~120/s | **deleted** |
| `/tmp/pimax-ctrl-debug` (controller dump) | `access()` every 0.5 s | **deleted** |
| `/sys/class/drm` connector scan + EDID reads | per monitor iteration and per 50 ms link poll | path cached 2 s, invalidated if it disappears |
| `~/.config/pimax/relevel` (level request) | `access()` per monitor iteration | **deleted** - recentring is SteamVR's |
| `/tmp/pimax-wear-override`, `/tmp/pimax-calibration-lock` | heartbeat files, re-read 2-4x/s | **socket leases**: held while the app's connection is open |
| ipd cache, calibration blob, config, driver root | touched per event, not polled at all | unchanged |

"Per event" is worth being concrete about, because it is the reason none of those need a watcher: the ipd cache is
read when a tune starts and written when it finishes (once per tune, minutes apart, started by a person); the
calibration blob is read or written only during a calibration; the config is read once at driver start and written
only when a dashboard setting changes; the driver root is resolved once at start. The driver never asks about any
of them in a loop, so there is nothing here for `inotify` to improve. The one thing a watcher *would* add is
hot-reloading the config, so a hand edit took effect without restarting SteamVR - a convenience, not a fix, and
not implemented.

Caching a probe is a way of hiding it. The debug flags were deleted rather than throttled: they answered a
question that has been answered (the protocols are documented in `PROTOCOL.md` and `CONTROLLERS.md`), and a
debug channel can come back deliberately if it is ever needed again, as a socket command rather than a file
existence check. The same goes for the level-request file: recentring is SteamVR's, and this driver does not
level twice.

Measured with `strace -c -f` on `vrserver` over ten seconds, before and after deleting the flag probes. The
intermediate step - throttling them to 0.5-1 s - is recorded because it is what showed the probes were the
problem: the count fell from 900 `access()` calls a second to 21, and 8 884 of the original calls were *failing*,
i.e. asking whether debug files existed, hundreds of times a second, for files that were not there. With the
probes deleted there is nothing left to measure; what remains in that count belongs to SteamVR itself.

The rule that follows: **a filesystem probe in a per-report or per-frame path is a bug**, however cheap it looks.
Event-driven beats polling everywhere else in this driver; the remaining flags are polling only because their
writer is a shell command rather than a protocol message.

## The state region

Everything the apps *display* comes from one shared memory region, and the socket is used only to hand its
descriptor over.

```
driver (vrserver)                      apps (guide, panel, pimax-probe, scripts/pimax_state.py)
  memfd_create("pimax-state")            subscribe over the control socket
  ftruncate(sizeof(Header))    <--fd--  recvmsg + SCM_RIGHTS
  F_ADD_SEALS(SHRINK|GROW|SEAL)          mmap(MAP_SHARED, PROT_READ)
  publish(state)                         read(slot) -> State          (no socket traffic at all)
```

`src/common/StateShm.h` owns the layout and both sides use it, so there is nothing to serialise: a field added
there is visible to everything built from the same header, at full precision, in native byte order.

- **Two slots, not a ring.** A ring buffer carries a *stream*: every item delivered once, a capacity, and a
  decision about what to drop when a consumer falls behind. The apps need a *snapshot* - "what is the headset
  doing now" - so the second slot exists only to be written while the first is readable, and the sequence's low
  bit decides which. Any number of readers, none of them able to affect the writer, and a stalled reader simply
  sees the newest state when it comes back. A ring becomes the right structure the day we need samples rather
  than state (gaze at 120 Hz, controller traces); the header carries its own size and version so a second
  channel can be added then.
- **A seqlock, not a lock.** The single writer bumps `seq` to odd, fills a slot, bumps it to even; readers copy a
  slot and prove `seq` did not change, retrying if it did. That is one producer and any number of independent
  readers with no locks and no allocation - and a reader always gets the *newest* state, which is what an overlay
  wants: a queue would deliver stale positions after a stall.
- **The sequence is the liveness signal.** It moves on every publish, content or not, which is exactly what a
  file's mtime used to provide: an app that sees no new generation for three seconds says the driver is not
  talking, rather than displaying last night's wear.
- **No name, no path.** `memfd_create` gives an anonymous descriptor; `F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL`
  stops either side resizing it under the other (which is the `SIGBUS` a shared file allows), and because it has
  no name it is not readable by another user the way a `/dev/shm` file can be.
### Adding to the state

The region will grow - gaze samples, controller traces, tune progress. The rules make that a procedure rather
than a trap:

1. **Append fields at the end of `State`.** Never insert: every offset after an insertion shifts, and a stale
   reader would keep parsing values out of the wrong fields without noticing.
2. **Bump `kVersion`** in `src/common/StateShm.h`.
3. **Rebuild the driver and the apps together.** They come from one tree, so a difference means one binary was
   not rebuilt - which is the only way this can happen.

Growth is a new region, not a bigger old one: the driver creates it per session and seals it against resizing, so
there is nothing to migrate. A mismatch is refused rather than misread - `Client::attach` compares `version` and
`bytes` and logs *"layout mismatch: the driver publishes version N (M bytes), this build speaks ..."* - and
`pimax-probe selftest` checks that a header with a different version or a short length is rejected. Before that
the symptom was the panel's "no state from the driver", which reads as "the driver is not loaded" and sends
anyone looking in the wrong place.

The Python reader (`scripts/pimax_state.py`) mirrors the offsets by hand, so a layout change means editing it too;
its version/size check makes it fail loudly instead of decoding garbage.

### The guided auto-IPD tune

The guide asks for a tune with `ipd-tune` and then watches the published result, rather than leaving a trigger
file for the driver to notice and a result file for the guide to poll:

```
guide:  gaze centred for ~1 s  →  ipd-tune            (socket, one request)
driver: sample, nudge the lenses, converge or give up
        publishes  ipdTune = 1 (running) → 2 (finished)
                   ipdTuneMessage = "converged at 69.2 mm" / "already at 69.1 mm (unchanged ...)"
guide:  sees ipdTune == 2       →  logs the message, ends the cycle
```

The request is a command (it must be acted on once); the outcome is state (the guide polls nothing and the driver
does not need to know who asked). Cancelling - turning auto-IPD off mid-tune - clears the request and the state.
This replaced `/tmp/pimax-autoipd` and `/tmp/pimax-autoipd-result.txt`, the last file-based exchange between the
apps and the driver.

- **A mapping outlives its driver.** The region stays readable after vrserver exits, so a stale generation is
  also the signal to detach and re-`subscribe` - otherwise a restart would leave the apps showing frozen numbers
  from a region nobody is writing any more.

**One process owns the device at a time.** Calibration and gaze streaming cannot overlap: while the driver
holds the tracker, calibration ops answer `0x20000508`. Whatever runs a calibration has to be the owner for
its duration.

## Threading

- `DirectXR2` runs one read thread. The handshake happens synchronously before it starts, so replies are
  never stolen by telemetry.
- IMU samples are fed to `OrientationTracker` **from the read thread**, at the full 700–950 Hz rather than
  the frame rate. The tracker is mutex-guarded; `poseAt()` reads it from the frame thread.
- `HeadsetDevice` runs one monitor thread (reconnect, panel state) and publishes poses on SteamVR's
  `RunFrame` thread.
- `EyeTracker` runs its own session thread and hands the latest placement sample to `HeadsetDevice`, which
  copies it into the shared state region once per frame. The guide and the panel read that region; they do
  not poll a file and they never share the tracker's memory.
- `AudioRouter` runs one thread that opens a short-lived PipeWire connection every `audio.pollMs` and
  inspects the sound cards' routes. It hands the node ids to `RunFrame` under a mutex; nothing in it
  touches SteamVR. See [AUDIO.md](AUDIO.md).
- No lock is held across a HID write or a blocking read on the run-frame path.

### Data flow

| source | path | consumer |
|---|---|---|
| `0x31` telemetry | read thread → pose state → `RunFrame` | SteamVR: pose, velocities, presence |
| `0x72`/`0x73` relay | read thread → `ControllerSample` → `updateInput` | SteamVR: controller inputs, battery |
| eye tracker | own thread → the state region (shared memory) | Pimax Control, and the IPD tuner |
| PipeWire graph | audio thread → `Endpoint` → `RunFrame` | SteamVR: `Prop_Audio_Pipewire{Playback,Recording}Node_Int32`, default sink and source |
| SteamVR events | by the guide's event loop | room setup, which drives the wear override |

Publishing is deliberately sparse: a controller input component is only sent when its value changes, and
analog values are rate-limited, because a per-frame flood of identical updates is what starves the
compositor.

### Failure behaviour

- **No headset**: the device stays registered with `deviceIsConnected = false` and reconnects every 2 s.
  SteamVR shows a disconnected headset instead of a failed driver.
- **Lost device mid-session**: the read thread exits, the monitor reconnects, the pose goes invalid until
  reports resume, and the panel is re-asserted on reconnect when the sink is dark.
- **Malformed samples**: dropped and counted, not published. Bad quaternions (norm outside 0.5–1.5) and
  impossible positions fail the same way.
- **Eye tracker silence**: two watchdogs — nothing received for 2.5 s while subscribed, or frames received
  but none decoded for 3.0 s — tear down and re-establish the TTP session. A stream that arrives but
  cannot be decoded otherwise passes a silence test forever.
- **The guide**: a hidden 1×1 overlay is created at startup purely as a liveness handle, so it can tell
  when the runtime has gone and exit rather than linger on a connection that looks healthy.
