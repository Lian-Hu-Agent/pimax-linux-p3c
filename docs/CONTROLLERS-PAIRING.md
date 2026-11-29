# Controller pairing and unpairing

The panel draws one action per controller slot: **Unpair** while a controller is present, **Pair** while it
is not. This document records the investigation that established the protocol, written so the difference
between "decoded from the shipped software" and "tested against the headset" stays visible per claim.

Status: **implemented and verified on hardware 2026-11-15** - protocol confirmed with `pimax-probe rawcmd`, then
wired into the driver (`pair`/`unpair` verbs), the probe and the settings panel.

## Where it comes from

Pimax Play is an Electron shell around a native service pair. Following one press of "pair" through the shipped
software, without guessing:

| layer | artefact | evidence |
|---|---|---|
| Renderer | `app.asar/out/renderer/.../H1ControllerPairingView-*.js` | calls `pairH1(index)` / `unPairH1(index)` |
| IPC | same bundle | channels `device:pairH1`, `device:unpairH1`, arg `number().int()` |
| Main process | `app.asar/out/main/index.js` | binds `int PiService_PairH1(int key)` through koffi and calls it |
| Native API | `Runtime/PiPlayService.dll` | exports `PiService_PairH1`, `PiService_UnPairH1` |
| Device layer | `Runtime/PiPlayService.exe` | `P3BHmdDevice::PairController`, `P3BHmdDevice::UnPairController` |
| Wire | same binary | `P3BHmdDevice::SendPairCommand` → `BaseHmdDevice::SendHidPacket` |

The symbol names, parameter names and the enum below come from `PiPlayService.pdb`, which ships with the runtime:
`syms` give function names, `types` give the enum. Offsets in that PDB are relative to the first section, so a
function's RVA is `offset + 0x1000`; the mapping is confirmed by `.pdata` (the PE exception directory) agreeing
with the symbol's declared code size exactly - `SendPairCommand` 639 bytes, `PairController` 1178, `SendCmd` 358.

## The command set

`enum P3BHmdDevice::PairCmdType` (underlying `int`), straight out of the type table:

| value | name |
|---|---|
| 0 | `BothPair` |
| 1 | `LeftUnPair` |
| 2 | `RightUnPair` |
| 3 | `BothUnPair` |
| 4 | `LeftPair` |
| 5 | `RightPair` |

`PairController` and `UnPairController` take a `DeviceIndex`; the renderer's `index` (0/1) is that index, and the
pair/unpair distinction plus which index produces one of the six values above. `PairController` logs
`PairController not implemented for index: {0}` for an index it does not handle, and both log
`call SendPairCommand({0}) failed` when the send fails - so the enum is what reaches the wire.

## The packet

`SendPairCommand` is 639 bytes and ends in this shape (annotated from the disassembly at RVA `0x1cd2a0`):

```
zero 1024 bytes                                   ; rep stos, count 0x400
buffer[0]      = 0xEA
buffer[1..4]   = pairCmdType  (4 bytes, little endian)
SendHidPacket(this->..., buffer, 1024)            ; return value > 0 counts as success
```

`SendHidPacket` is `BaseHmdDevice`'s, i.e. the same transport every other command uses, and 1024 bytes is the
report size this device uses everywhere (`kReportSize` in our transport). So this is not a special channel: it is
a HID output report with opcode `0xEA` and a 4-byte argument.

**What is certain:** opcode `0xEA`, argument width 4 bytes, little endian, 1024-byte report, sent through
`SendHidPacket`, success = a positive return.

**What was inferred, and is now confirmed:** that the 4-byte argument is the `PairCmdType` value. Sending arg `1`
took the **left** controller only and left the right one connected, which is `LeftUnPair` and not any other value in
the table.

`0xEA` does not appear anywhere in `docs/PROTOCOL.md`, so this is an opcode we had not seen. That is a reason to
send it once and watch the headset's reply and telemetry rather than to build a panel control on the strength of
it.

## How it would be implemented

Implemented as:

- `DirectXR2::sendPairCommand(PairCmd)` sends the report; `PairCmd` carries the six values and their names.
- Socket verbs `pair left|right|both`, `unpair left|right|both` and `controllers` (`Provider`), with
  `pimax-probe pair|unpair` for the same thing without SteamVR, and the panel's per-column Pair/Unpair and its
  Serial row wired to them.
- **The panel reports the result honestly.** The device does not acknowledge `0xEA`, so success is only ever "a
  controller that was not connected now is". The panel remembers which hands were connected when the request went
  out, waits up to 60 s for one of the *missing* ones to appear, and otherwise says "no controller appeared - is it
  awake with a blue LED?". Pairing with both controllers already connected is refused before sending, because there
  is no slot for a third and a spinner would only lie for a minute.

## What the ask spacing turned out to be

The identity question only gets an answer **while the headset is being worn**. Idle on a desk it does not answer at
all: the Android side that runs `execShCmd` is not up, so every ask is a 1.5 s timeout. The panel was asking anyway,
retrying, and the resulting spacing was its own retry loop - which is what the "about every 25 s" number was.

Three things came out of chasing it:

- The ask is now gated on the **wear latch**, the same signal the guide uses, and a fresh wearer drops the cached
  answer because pairing can happen while the headset is off. Measured with the headset on a desk: **0 asks in
  60 s**, where the previous build asked twice at startup and then retried.
- The retry now **backs off** (1 s doubling to 30 s) instead of asking a silent device every 1.5 s.
- The reason travels with the question and lands in the driver's log as `controllers: asked (<reason>)`, so a repeat
  names its own trigger: `start`, `worn`, `click`, `verify-paired`, `verify-unpaired`, `verify-retry`, `retry`.

The two startup asks that remain are the wear latch's own doing and not the panel's: the latch is initialised to
worn, so for the first three seconds the driver reports a wearer it has no evidence for, and the panel believes it.
That initial value is deliberate - SteamVR needs a pose before it will detect the headset at all - and must not be
"fixed"; see "The wear latch starts *worn*, on purpose" in `TRACKING-6DOF.md`. The panel could gate on the sensor
and the eyes instead, and that is the change to make if those two asks ever matter; at two per session they do not.

## What happened on hardware

Unpair, `0xEA` + `LeftUnPair` (arg 1), sent while both controllers were connected:

| t | observation |
|---|---|
| +0 s | report sent, no reply (the device does not acknowledge `0xEA`) |
| ~+1 s | controller LED turns **blue**, two haptic pulses - the controller is now in pairing mode |
| ~+4 s | controller state `Sleeping` (battery reads 0), then `Disconnect`; `tracking L` falls to 0, `R` stays 1 |
| +24 s | still disconnected; report types seen during the window were only `0x73`, `0x72`, `0x1B` - no new type |

Pair, `0xEA` + `LeftPair` (arg 4):

| attempt | result |
|---|---|
| controller **asleep** (LED off) | no effect, twice, including one `BothPair` - a sleeping controller is not beaconing, so there is nothing to pair with. This looks identical to "the opcode does nothing". |
| controller **awake and in pairing mode** (blue LED) | `Connect` and `tracking L=1` within ~6 s; battery back to 97% |

So the two directions are not symmetric: unpair acts on a controller that is already connected, pair only works
into a controller that is awake and advertising. That is the whole reason the first two pair attempts read as
no-ops, and it is the behaviour a panel control has to explain to the wearer ("press the controller's button")
rather than hide.

The listen window on the headset is not unbounded: two pair requests sent minutes apart did nothing until one was
sent while the controller was actually advertising. Whether the headset times out its own window is untested - what
is known is that the request is cheap to repeat.

**The panel shows one action per controller**, not both: Unpair where a controller is present, Pair where it is not,
in the same slot. Rendering both states was checked from fixtures (`PIMAX_STATUS`, `--panel-preview`), because a
button offering an action that cannot apply is a control that teaches nothing.

### Identity: asked, not polled

The headset exposes the controller's serial at
`/sys/class/pimax_controller/controller_<side>/sn_2` - not `serialnum` or `sn_1`, which are empty - alongside a
`present` node. Reading both through `pimax-probe ioctl execShCmd` while the driver runs gives:

| | paired, connected | after unpair |
|---|---|---|
| `sn_2` | `H10100P211380XXXXXXX` | **unchanged** - the headset keeps the last serial it knew |
| `present` | 1 | 0 |
| `connect_status` | `Connect` | `Disconnect` |
| `battery` | 97 | 0 |

So the serial is *identity*, not state: it survives an unpair, which is why `present` decides whether the dashboard
offers Pair or Unpair, and the serial is shown only while the controller is present.

This is **asked for over the control socket** (`controllers`) and not polled. The state region reserves
`ctrlSerialL`/`ctrlSerialR`, but nothing fills them today: the serial is only valid while a hand is present,
and the dashboard already gets it in the reply to the question it just asked. Treat those fields as reserved
rather than stale.
The panel asks once when it starts, once per click on the page (at most once a second), and then repeatedly but
bounded after a pair or unpair until the change it asked for appears. Measured: **zero asks in twenty seconds with
nobody touching the page**, and one per click while it is being used.

Three triggers were tried and rejected, each of them a way to ask far more often than anybody wants:

| trigger | what actually happened |
|---|---|
| a five-second timer | a shell command on the headset every five seconds, forever |
| tracking/battery changes | idle controllers flicker those flags, so this fired several times a minute on its own |
| mouse movement | SteamVR emits mouse-move events continuously, so "contact" was every second without anyone touching it |

And two visibility APIs, `IsDashboardVisible()` and `IsOverlayVisible()`, both reported visible with the dashboard
closed; the overlay shown/hidden events are not delivered to this app at all, so a first version that required one
never asked anything and left the serials blank. A click is the signal that actually exists.

Two things that were tried and did not work, recorded so they are not tried again:

- **Polling on a timer** put a shell command on the headset every few seconds. The host-side HID stream is not
  disturbed by it - measured at 83-86 controller reports per 250 ms per hand, steady through a burst of queries -
  but the command runs on the headset's own CPU, which is also where the controllers are posed, so it is the wrong
  place to spend cycles for a number nobody is reading.
- **Gating on overlay visibility** (`IsDashboardVisible()`, then `IsOverlayVisible(our overlay)`) both reported
  visible with the dashboard closed, so the gate never fired. Contact is the signal that exists.

One round trip now, both hands in a single command (31 ms measured), instead of one per hand.

Two bugs in the request/response path had to be fixed first, and both were visible as nonsense rather than as
errors:

- **Replies were matched to the wrong request.** `query()` read the device directly while the relay thread read it
  too, so an answer could be collected by either. The first version published the *left* controller's serial under
  the right hand.
- **Replies were lost.** The same race, the other way: a reply consumed by the relay was seen by nobody, which is
  why `execShCmd` answered "no reply" intermittently. Replies are now captured by the one thread that reads the
  device and handed to the waiting caller, and each identity question carries a tag so a stale answer cannot be
  mistaken for the current one.

### Putting a controller into pairing mode

There is **no pairing button on the controller**. The combination is what starts discovery, and it differs per hand:

| controller | hold | until |
|---|---|---|
| left | **Menu + Y** | the LED flashes blue |
| right | **Menu + B** | the LED flashes blue |

The LED is the indicator, not a stopwatch: hold the combination until it flashes blue and no longer.

The dashboard's Pair button says this on its own face, per column, because a wearer who presses the wrong thing gets
exactly the same result as a broken button: `0xEA` is sent, nothing answers, and no controller appears.

**The panel path is verified too** (2026-11-15): Unpair on the left column released the left controller, and
"Pair left controller" brought it back with the LED blue.

**`BothPair` (0) does not appear to work.** The first panel build sent it on a single "Pair new controller" button;
four sends against an advertising controller produced nothing, while `LeftPair` (4) worked. It is possible that it
means something else (pairing *both* at once, into both slots advertising at the same time) rather than that it is
broken, but there is no evidence for that, so the panel asks per side with the values that were seen to work.

`RightUnPair` (2) and `RightPair` (5) are verified too (tested from the dashboard, 2026-11-16). Untested:
`BothUnPair` (3) and `BothPair` (0) - both are "both hands at once", and there is no reason to use them while the
dashboard offers per-side controls.
