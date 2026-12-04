# P3C support

This fork adds support for the P3C headset family — Crystal Light, Crystal Super and
Dream Air (K10/K11) — to a driver that was written for the Crystal OG. Upstream states
that the P3C 65-byte protocol is out of scope; this fork takes it on because the hardware
is here and the protocol is documented.

The work is staged, and **only stage 1 is in the tree today**. This file records what is
implemented, what the hardware actually does, and what the remaining stages need, so the
boundary is visible rather than discovered.

## Status

| Stage | Content | State |
|---|---|---|
| 1 | 65-byte command channel, HMD/controller status streams, `p3c-probe` | **in tree** |
| 2 | HMD device: display bring-up, EDID, optics profile, audio, presence | not started |
| 3 | 6DoF: camera capture, VIO (Basalt), pose publication | not started |
| 4 | Controllers: constellation tracking, input mapping, haptics | not started |
| 5 | Eye tracking, IPD, settings panel | not started |

Stage 1 is the part that has to be right before anything else can be: every offset below
is read by the driver, so a firmware revision that moves a field has to show up in
`p3c-probe` output first.

## USB layout

Observed on a Crystal Light (`34a4:0018`, serial `P33000P227690200072`) with four HID
interfaces on one device, plus a second device for the display MCU:

| Device | PID | Interface | Carries |
|---|---|---|---|
| main MCU | `0018` | 0 | 65-byte command channel |
| main MCU | `0018` | 1 | controller status stream (64-byte reports) |
| main MCU | `0018` | 2 | HMD status stream (64-byte reports) |
| main MCU | `0018` | 3 | MCU log text |
| display MCU | `0016` | 0 | display log |

The product ids of the other families are in `src/p3c/Device.cpp` (`kModels`). Only the
Crystal Light has been seen on this desk; the others come from the protocol documentation
and are unverified here.

## Command channel

Requests are written as exactly 65 bytes, report id included:

```
00 58 LEN CMD OPT PAYLOAD...
```

`LEN` is `3 + payload size`. Responses are read as 64 bytes — hidraw does not return the
report id for unnumbered reports:

```
4C LEN CMD OPT PAYLOAD... CRC8
```

`LEN` counts command id, option byte, payload and CRC, so the payload is `LEN - 3` bytes.
`CRC8` is over the payload only, polynomial `0x07`, initial value 0.

The option byte addresses a sub-device: `0x00` HMD, `0x02` left controller, `0x03` right
controller, `0x05` vision, `0x08` MCU.

Commands the probe and the driver use:

| CMD | Meaning | Payload | Reply |
|---|---|---|---|
| `0x03` | software version | — | raw version bytes |
| `0x0A` | read document chunk | `[doc, off_lo, off_hi, want]` | `[doc, off_lo, off_hi, len, bytes...]` |
| `0x16` | serial number | `[max_len]` | `[len, chars...]` |
| `0x50` | IMU configuration | — | `[rate_lo, rate_hi, accel_g, gyro_lo, gyro_hi]` |

## Status streams

Both streams are 64-byte reports starting with `0x53`. Byte 1 selects HMD (`0x31`) or
controller (`0x32`); the controller stream puts the hand in byte 3 (`0x02` left,
`0x03` right).

HMD report:

| Offset | Field |
|---|---|
| 4 | timestamp, u64 little-endian, microseconds |
| 12 | temperature 0, i16 |
| 14 | IMU sample 0, 12 bytes |
| 26 | offset to sample 1, u16 microseconds |
| 28 | temperature 1, i16 |
| 30 | IMU sample 1, 12 bytes |
| 42 | radio state |
| 45 | IPD, u16 hundredths of a millimetre |
| 47 | flags, bit 1 proximity / panel on |
| 49 | buttons, bit 0 power, bit 1 volume up, bit 2 volume down |

Controller report:

| Offset | Field |
|---|---|
| 3 | sub-device (`0x02` left, `0x03` right) |
| 5, 6 | thumbstick x, y, unsigned 0..255 with 128 at rest |
| 7 | trigger, 0..255 |
| 8 | timestamp, u64 little-endian, microseconds |
| 16 | IMU sample 0, 12 bytes |
| 28 | offset to sample 1, u16 microseconds |
| 30 | IMU sample 1, 12 bytes |
| 44 | grip, 0..255 |
| 46 | battery percent |
| 47 | buttons: `0x02` X/A, `0x01` Y/B, `0x04` menu, `0x08` stick, `0x10` trigger |
| 48 | Pimax button |
| 49 | capacitive touch, same bits with X/A and Y/B swapped |

An IMU sample is three big-endian int16 accelerometer values followed by three
big-endian int16 gyroscope values. The timestamps in the same report are little-endian;
that asymmetry is in the firmware. Full scale comes from command `0x50`, and the
conversion is `32768 / full_scale`:

- HMD default: ±16 g, ±2000 dps → 2048 lsb/g, 16.384 lsb/dps
- controller default: ±32 g, ±4000 dps → 1024 lsb/g, 8.192 lsb/dps

Two IMU samples per report at roughly 500 reports/s gives the ~1 kHz the fusion expects.

## Why stage 1 is not a driver yet

The OG driver gets a 6DoF pose out of the headset: the XR2 runs its own SLAM and publishes
map position, velocity and a fused quaternion in the 1024-byte telemetry. A P3C headset
does not. Its status stream carries raw IMU only, and the cameras are streamed to the host
as UVC devices (`34a4:0014`), so positional tracking has to run on the PC.

That is the whole difference, and it is why the port cannot be a transport swap:

- stage 2 can reuse `display/HeadsetDisplay`, `display/RadialBezier` and `audio/AudioRouter`,
  but needs a Crystal Light optics profile and its own EDID handling;
- stage 3 needs a camera pipeline (V4L2, four cameras), a VIO backend and a pose filter.
  Basalt is the backend the existing Monado driver uses for this hardware, and it is C++,
  so it links into this driver directly;
- stage 4 needs the constellation solver: blob detection per camera, LED model matching,
  PnP, and the guard rails that keep a mis-solved pose out of the pose stream.

Stages 3 and 4 are the bulk of the work and are not started.

## Using the probe

```bash
cmake -S . -B build -DPIMAX_NO_GUIDE=ON
cmake --build build --target p3c-probe
./build/p3c-probe devices       # what the headset exposes, with interface numbers
./build/p3c-probe info          # model, serial, firmware, IMU full scale
./build/p3c-probe status 5      # HMD IMU, five seconds
./build/p3c-probe controllers 10
./build/p3c-probe log 5
```

Access comes from the same udev rule the OG driver installs; `scripts/99-pimax.rules`
matches the vendor id, so it already covers P3C. Without it the probe says which node it
could not open instead of claiming the headset is absent.
