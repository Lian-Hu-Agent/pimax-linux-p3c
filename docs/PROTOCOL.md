# DirectXR2 and legacy P3x USB protocols


> The framing table below was derived from a capture parsed with a 28-byte
> USBPcap header. The header is 27 bytes, so every payload in that analysis was
> shifted by one byte and the framing described in older sections of this file
> is wrong. The correct frame, verified against the same capture re-parsed
> correctly, is:
>
> ```
> [type(1)][len1(1)][pad(3)][len2(u32 LE)][data1][data2]   (data1 at offset 9)
> [type(1)][len1(1)][pad(3)][data(5..)]                     (type 0x0E only)
> ```
>
> This file is kept in chronological order as the investigation trail. Where an
> older section states a conclusion that was later overturned, the correction is
> marked inline or superseded by a later section.

This document records what the driver relies on, how it was established, and
what is still unknown. Byte offsets are from the start of the report.

## 1. USB topology (Crystal OG, `34a4:0012`, product `P3B`)

```
Interface 0  UVC video control   tracking cameras
Interface 1  UVC video streaming NV12, endpoint 0x82 IN
Interface 2  HID                 DirectXR2 command + telemetry
Interface 3  Audio               microphone only (UAC2 capture)
Interface 4  Audio               microphone alternate setting; speakers are DisplayPort audio
```

The HID interface uses interrupt OUT `0x01` and IN `0x83`, 1024-byte reports,
`bInterval 1`, vendor usage page `0xFFA0`, **no report IDs**.

## 2. Framing

Requests are written as 1025 bytes on hidraw: one leading `0x00` report-id byte,
then the 1024-byte payload. The device replies with 1024-byte input reports
without a report-id byte.

```
Request   [0] 0x00
          [1] type
          [2..5] len1 u32 LE
          [6..9] len2 u32 LE
          [10..] data1 (len1)
          [10+len1..] data2 (len2)

Reply     [0] type (low nibble identifies the class)
          [1..4] len1 u32 LE
          [5..8] len2 u32 LE
          [9..] data1
          [9+len1..] data2
```

Types used by the bring-up:

| Type | Meaning |
|---|---|
| `0x05` | HMD info request (special: byte 2 is a length byte, `0x06`) |
| `0x0C` | set property (`setprop <name> <value>` in data1, fire-and-forget) |
| `0x1D` | controller haptic: `[device][float amplitude 0..1][int32 effect ms]` (see CONTROLLERS.md) |
| `0x1C` | ioctl (`piPcSwicthIoctl <command>` in data2) |
| `0x2C` | get (`getDeviceAuthState`) |
| `0x31` | telemetry/IMU stream |
| `0x36` | controller announcement |

Because `0x0C`, `0x1C` and `0x2C` share low nibble `0xC`, replies are matched by
that nibble, not the full byte.

## 3. Bring-up sequence

1. **HMD info.** Write `[00] 05 06 00 …`. Reply type `0x06`:

   | Offset | Meaning |
   |---|---|
   | 0x01 | `proto_ver` (Crystal OG: `0x15` = 21) |
   | 0x02 | flag |
   | 0x03 | model name, NUL padded, 6 bytes (`alps`) |
   | 0x09 | serial, 20 bytes |
   | 0x1D | product name, 20 bytes (`P3B`) |

2. `setprop screen_state 1` if `proto_ver > 0x13`.
3. `setprop control_signal_restart_runtime 0` if `proto_ver > 0x14`.
4. `getDeviceAuthState` — returns a 32-byte hex blob. **Purely informational.**
   No Pimax account, licence or cloud service is involved, and the bring-up path
   never gates on it.
5. `piPcSwicthIoctl` / `getVideoCtrlInfo 1` — rejected with `invalid param` on
   `proto_ver < 0x16`. Expected on the Crystal OG.

## 4. Telemetry report `0x31`

A 1024-byte report, streamed continuously (~700–950 Hz) without prompting. Header byte low
nibble is `0x1`.

The field order below is not inferred from behaviour: it is read from the packer that produces
it, `uploadHead()` in `libVrWiredMode.so`, which writes a `floatToBytes` call per field in this
exact sequence. The library decompiled is the one on this headset: the APK at
`/system/priv-app-pc/PimaxVrWiredMode/PimaxVrWiredMode.apk` (the same file as
`tmp/device/PimaxVrWiredMode.apk`, SHA-256 `207d9495…e1004e1`) ships
`lib/arm64-v8a/libVrWiredMode.so`, SHA-256 `09cc45d9…8818f035`. Where a field was checked against
the running headset that is said so; where it was only read out of the code that is said too.

| Offset | Type | Source in the producer | Meaning |
|---|---|---|---|
| 0x00 | u8 | literal | `0x31` |
| 0x01 | u64 | pos state `+0x20` | **sample timestamp**, ns (device monotonic clock) |
| **0x09** | 3×f32 | `+0x10` | **headset position**, metres, in the converted frame (see below). With VST **on** the same bytes carry a **gravity direction** instead — the field is polymorphic |
| **0x15** | 4×f32 | `+0x00` | **orientation quaternion x, y, z, w** — already converted |
| 0x25 | 3×f32 | `+0x80` | **the same position again**, from a different stage of the headset's pipeline. Over 229 570 captured reports it tracks `0x09` at correlation 1.00000 and differs by at most 2.2 mm; the difference is not the position derivative, so it is neither a prediction nor a time-shifted copy. (The older note that the two agree in only ~38 % of samples was wrong.) |
| 0x31 | 3×f32 | `+0x90` | **linear velocity**, m/s: correlation +0.98 with the numeric derivative of `0x09` over a moving capture. Exactly zero while VST is enabled |
| **0x3D** | 3×f32 | `+0x30` | **angular velocity**, rad/s |
| 0x49 | 3×f32 | `+0x40` | **angular acceleration**, rad/s², in the gyro's axes — see below. Zeroed by `uploadHeadSelfSlam()`. A working label from the correlations, not a name read out of Pimax's software |
| 0x55 | 3×f32 | `+0x50` | **the same angular acceleration, scaled by 30.8** — `0x55 = 30.8 × 0x49`, R² 0.985 |
| 0x61 | 3×f32 | `+0x60` | **angular jerk**, the time derivative of `0x55` |
| **0x6D** | u8 | `hmdBatteryLevel` | **battery percent**, one byte, 0..100. It is a field of its own, not the first byte of a u32 and not related to `0x6E`: reading four bytes from here folded the wear flag in as bits 8..15, so a worn sample decoded as 256 + percent. `pimax-probe selftest` now fails if the two are ever merged again |
| **0x6E** | u8 | `gProximity` | **on-head flag**, 1 = worn. Written by `notifyPsensorChange`, which stores `(psensor == 0)` — the headset's own conclusion, not a raw sensor |
| 0x6F | u16 | unnamed global | Always 0: nothing in this library writes it |
| 0x71 | u8 | unnamed global | Unidentified; 3 and 0 observed in different sessions |
| **0x72** | u64 | clock + bias | **second timestamp**, ns — ~1.55 ms later than `0x01`, i.e. the assembly/send time |
| 0x7A | f16 | `gIPD` (via the same float→half converter) | **interpupillary distance in millimetres, as an IEEE binary16**. A live capture read `0x5446` = 68.375 mm while the `0x1B` exchange answered 68.406 mm - one half-float step apart. So the IPD is in every telemetry frame and needs no request/response |
| 0x7C | u16 | pos state `+0x6c` | the service's `tracking_state` (4 observed while tracking) |
| 0x7E | u16 | pos state `+0x6e` | `tracking_warning_flags` |
| 0x80 | f32 | pos state `+0x74` | `pose_quality`, 1.0 while the pose is good |
| 0x84 | i32 | `gVolumeCurr` | the headset's Android media volume, 0..100. Verified against `notifyVolumeChange` in logcat: the byte read 33 and 73 exactly when the service logged those values |
| 0x88 | u8 | `gLensType` | lens type |
| 0x89 | u8 | `gScreenState` | the headset's **Android screen on/off state**, not a sensor. Verified: it changed 1→0→1 exactly when `notifyScreenState` logged 0 then 1 during a `KEYCODE_POWER` toggle |
| **0x8A** | u8 | key globals | **volume rocker**: bit 0 vol down, bit 1 vol up, bit 2 double-tap, held while pressed |
| 0x8B | i32 | `gLensNewType` | `notifyLensNewType`; 34 observed on the Crystal OG |
| 0x8F | u16 | `gRuntimeNeedRestart` | the headset asks the runtime to restart |
| 0x91..0xFF | — | — | zero: `uploadHead()` zero-fills a 0x100 buffer and stops writing at 0x90 |

The struct-field column above is the `sxr_hmd_pos_state_private` that `uploadHead()` fills the
leading fields from; the named globals are the ones the same function reads. The whole tail is
written by one function, `uploadHead()` at `0x22c338` (unbased) in `libVrWiredMode.so`.

`uploadHeadSelfSlam()` is the SLAM-on-device variant of the same packet and fills some middle
fields from different struct members (`0x25` ← `+0x44`, `0x31` ← `+0x5c`, `0x3D` ← `+0x38`) and
writes zero to `0x49`, `0x55`, `0x61`, `0x7C`, `0x7E`, with `pose_quality` hardcoded to 1.0. So the
middle triples are polymorphic across modes, like `0x09`, and only the fields the driver reads
should be trusted.

### `0x49`, `0x55` and `0x61` are angular acceleration, a scaled copy, and its derivative

They look like three vectors of something, and they are — but not three points, and not positions of
anything. Three tests rule that out on 6 984 still-desk and 20 250 moving reports:

- rotating each vector into the world frame with the quaternion leaves its spread unchanged
  (`0x55` standard deviation 6.97 in body axes against 6.64 in world axes on a still headset), so
  they are not world-anchored;
- they are not constant in body axes either, so they are not fixed points on the headset;
- and their statistics are identical whether the headset sits on a desk or is being carried
  (`0x49` sd 0.225 against 0.249), which no physical sensor reading would be.

What they do track is the **derivative of the gyro**:

```
0x49  each component against d(0x3D)/dt   correlation +0.80, slope 1.2 with a ±4-sample difference
0x55  = 30.8 × 0x49                        R² 0.985, residual 12-19 % of the field's own sd
0x61  = k × d(0x55)/dt                     k = 1.01-1.03, R² 0.63-0.69, lag-1 autocorrelation -0.02
```

So `0x49` is angular acceleration in rad/s², `0x55` is the same quantity a second time through a
different differentiator (the 30.8 gain is unexplained — it is not a unit conversion either way
round), and `0x61` is its derivative, which is why `0x61` is white while `0x55` still has a lag-1
autocorrelation of 0.67. The residual on the 30.8 relation is the signature of two noisy
differentiators rather than one value copied twice.

Nothing in the driver reads them: OpenVR has no angular-acceleration property, and the values are
dominated by the differentiator's own noise at the telemetry rate. **Pimax's own PC runtime does not
read them either, so the names above are a working label from those correlations, not a name
confirmed in Pimax's software.** Checked in the Pimax Play 1.43 runtime (Windows install trees kept
at `~/rea-work/Pimax/PimaxPlay` and `~/rea-work/Pimax/Runtime`):

- `PiPlayService.exe` is the older of the two services and ships its PDB. `piservice.json` declares
  `"hid_packet_size": 65`, `HidService::EventDataChange` (`0x1401e7350`) works on 65-byte feature
  reports, and the concrete handlers are auth, permissions, activation, OTA and controller
  calibration. It never sees a 1024-byte `0x31` record.
- `pi_server.exe` owns the HID in the current runtime (`hid_read(..., 0x400)`, `DriverXR2 read hid
  failed:`), but its HMD-data parser `FUN_1400a1090` reads a *different* packet: it rejects unless
  `report[1] == 8` and the type byte is `>= 0x30`, then takes int16 pairs at `0x0B..0x30` and one
  float at `0x2C` scaled by `1/100`. Nothing at `0x09`, `0x15` or `0x3D` as float32.
- The `0x19` path described above is intact — `FUN_1400b9c70` stores the payload's first u32 at
  `+0x8F0` and takes bit 23 for `proximityPresent: ` — so this is the same dispatcher as everywhere
  else in this document; the float record simply has no consumer next to it.

That fits the data rather than contradicting it: `TrackedDevicePose_t` and `VRControllerState_t`
carry no angular acceleration, so a PC runtime has nowhere to publish one. The three triples exist
because the headset packs its whole `sxr_hmd_pos_state_private` into the record, not because the
host asks for them. Confirming the *name* therefore means reading Qualcomm's pose-state producer or
the headset's own filter: `com.pimax.vrservice` feeds QVR through `SetExternalSensorDataFormat`, and
`libpimax_predict.pi.so` carries `pimax::predict::OneEuroFilter::setDerivateCutoff`, i.e. it
differentiates. `uploadHeadSelfSlam()` zeroes all three, so they belong to the external-IMU path
alone.

### The headset converts its pose before sending it

`uploadHead()` calls `PoseConvertCoordinate()` first. That function builds a matrix

```
mat[2][0] = +1     mat[0][1] = -1     mat[1][2] = -1
(x,y,z) -> (z, -x, -y)      orthonormal, det +1, 120 deg about (-1,1,-1)/sqrt(3)
```

and applies it to the position, then builds a quaternion from the same matrix and
**left-multiplies it onto the attitude**. So:

```
p_sent = M * p_device
q_sent = q_M * q_device
```

The board also sends the *quaternion stored as x,y,z,w* (confirmed in the constructor call).
Controller reports (`0x72`/`0x73`) receive **no** such conversion — that asymmetry is the root
of the controller placement problems recorded in `CONTROLLERS.md`.

### Field audit — what the driver actually reads

| Field | Decoded | Used |
|---|---|---|
| `0x01` sample timestamp | **no** — the parser reads `0x72` instead | — |
| `0x09` map position (SLAM on) / gravity direction (VST on) | yes (`mapX/Y/Z`, `gx/gy/gz`) | headset position when SLAM runs; fallback integration otherwise |
| `0x15` quaternion | yes | headset attitude |
| `0x25` second position | **no** | — (a duplicate of `0x09`; nothing to gain) |
| `0x31` velocity | yes (`px/py/pz`) | dead reckoning fallback, controller velocity sanity |
| `0x3D` angular velocity | yes | published as `vecAngularVelocity` |
| `0x49`,`0x55`,`0x61` | **no** | angular acceleration, a scaled copy of it, and jerk — nothing consumes them, in this driver or in Pimax's PC runtime |
| `0x6D` battery | yes | battery property |
| `0x72` second timestamp | yes | sample timing/prediction |
| `0x6e` on-head | yes | worn state, presence, panel standby. **The only wear signal** |
| `0x7A` IPD | no | the millimetre value comes from the `0x1B` exchange |
| `0x7C`,`0x7E`,`0x80` tracking state, warning flags, pose quality | no | diagnostics, not needed for the pose |
| `0x84` volume | no | — |
| `0x89` screen state | log only | the driver logs it beside the wear transition |
| `0x8A` rocker | yes | volume |
| `0x8B`,`0x8F` lens type, restart request | no | — |

Unread bytes, and why: `0x01` is superseded by `0x72`; `0x25` is the same position again; `0x6F` is
always zero; `0x71` is unidentified; `0x49`/`0x55`/`0x61` are angular acceleration and two derived
quantities, with no OpenVR property to publish them to; `0x91`..`0xFF` are zero by construction.

**There is no accelerometer in this report.** The three floats at `0x31` are the
**velocity**, and they read `(0,0,0)` while VST is enabled - the XR2 cannot run its own
SLAM and stream the cameras at the same time - in every capture, including ones taken while
the headset was being moved through known attitudes. Gravity fusion has nothing to work with
here - which turned out not to matter, because the orientation that *is* present
comes from inside the headset already gravity-referenced (QVR's Mahony AHRS).

The quaternion is unit length (`|q| = 1.000000` over 26 824 captured packets),
and its derivative matches the gyro triple with correlations +0.9997 / +0.9967 /
+1.0000 for X/Y/Z, with `w` at `0x21`. That is what establishes the field
mapping. Isolated yaw/pitch/roll episodes map to `0x41`/`0x3D`/`0x45`.

The driver validates `|q|²` in `[0.5, 1.5]` and drops malformed reports.

Every offset in this section is asserted at compile time in `src/transport/Layouts.h`, which is where the
decode reads its fields from; this table and that header are meant to say the same thing, and
`pimax-probe selftest` fails if they stop agreeing.

## 5. Controller announcement `0x36`

`len >= 0x40`. Byte 2 selects controller 1/2, model name at +3 (6 bytes), serial
at +9 (20 bytes), product name at +0x1D (20 bytes). This is only an announcement; the input stream that
follows it is the `0x72`/`0x73` relay documented in [CONTROLLERS.md](CONTROLLERS.md).
`pimax-probe watch 60` prints every non-telemetry report with a hexdump; `pimax-probe capture` records raw
reports with host timestamps.

## 6. Power/state commands

Sent as `piPcSwicthIoctl <command>` or `setprop <name> <value>`:

```
setWorkMode %d
openVideoPrepare %d %d
resetVideoPrepare
closeVideoPrepare
obtainVideoCtrlInfo
getVideoCtrlInfo 1
getDeviceSlamType
vstEnable
vstGetCameraCalibInfo
powerOffHmd
rebootHmd
turnOffScreen
gotoSleep
lens_selection
slam_type
persist.sys.pmx.slam.type
persist.sys.pmx.vst.enable
screen_state
control_signal_restart_runtime
```

The driver only sends `screen_state` and `control_signal_restart_runtime`.

## 7. Legacy P3C (65-byte) protocol

Crystal Light, Crystal Super and K11/K10 use the `p3c` class
(`piservice.json`): 65-byte packets, interface 0, commands beginning
`0x58 0x04 0x16 …`. The Crystal OG uses the 1024-byte path instead.

**Out of scope.** This project is developed against a Crystal OG, and the P3C hardware is not available for
it, so the 65-byte path is not implemented and is not planned. The note stays because the boundary is real -
a P3C headset would not work with this driver, and that should be visible rather than discovered - but it is
not a task, and the transport should not be extended towards it on speculation.

## 8. Evidence boundary

- Offsets above are observations from Pimax's shipped binaries
  (`pi_server.exe`, `driver_aapvr.dll`) and were exercised against a live Crystal
  OG in the earlier work recorded in this workspace.
- The driver does **not** reproduce the proprietary SLAM library. It consumes
  the same IMU and camera inputs and replaces the estimator.
- Static analysis can not prove runtime behaviour of a new firmware revision.
  `pimax-probe` is the check: run it before trusting the driver after an update.

## Legacy 64-byte command IDs (from PiPlayService.pdb type info)

`llvm-pdbutil dump -types PiPlayService.pdb` gives the numeric values of the
`eSpiCmd*` enumerators used by the 64-byte `58 LL CMD OPT data` report on the
HID interface. These are confirmed against hardware: `eSpiCmdSetDisplayMode`
(90 / 0x5A) changes the mode-info bytes, and the values are the command byte
(offset 2) of that frame.

| Name | Value | Notes |
|---|---|---|
| `eSpiCmd60GControl` | 59 (0x3B) | 60 GHz/wigig link control |
| `eSpiCmdEyeTrackingControl` | 60 (0x3C) | eye-tracker power |
| `eSpiCmdReadIMUConfig` | 80 (0x50) | IMU configuration read |
| `eSpiCmdWriteCameraSetting` | 81 (0x51) | **camera write**; the Dream Air sibling capture sends it at 12.5 Hz and the bridge logs `update_fsin_pwm ... camera sync` |
| `eSpiCmdWriteCipherSetting` | 85 (0x55) | licence/anti-clone blob write |
| `eSpiCmdReadCipherSetting` | 86 (0x56) | |
| `eSpiCmdSetDisplayMode` | 90 (0x5A) | verified on hardware |

Frame for a write: `58 LL CMD OPT data...`, `LL = len(data) + 3`.
`pimax-probe rawcmd 58 "<LL> <CMD> <OPT> <data...>"` sends one.

## Tracking cameras (UVC) are not reachable yet

- The headset exposes exactly one UVC VideoStreaming interface (interface 1):
  **NV12 1280x320 @ 30 fps**, 614400 bytes/frame, iso endpoint 0x82,
  `dwMaxPayloadTransferSize` 3072 (3x1024 per microframe, 24.6 MB/s).
  1280x320 is 4 x 320x320, i.e. the four cameras tiled in one hardware-synced
  stream.
- The VideoControl interface has only an Input Terminal, a Processing Unit and
  an Output Terminal. There is **no vendor Extension Unit**, so the `unit 2`
  control failures in the kernel log are ordinary Processing Unit controls.
- `uvcvideo` cannot bind: the device declares `bcdUVC 1.50` (48-byte probe
  struct) but answers `GET_CUR(PROBE)` with 34 bytes, so the probe fails with
  `-EPIPE` and no `/dev/video*` is created.
- `tools/uvc_capture` drives UVC directly over libusb (no root needed). The
  claim, `SET_CUR(PROBE)`, `SET_CUR(COMMIT)` and the alt setting all succeed
  with either 34- or 48-byte structs, and the isochronous ring runs at full
  rate (751 transfers in 3 s, no errors). But **all camera data arrives in one
  8 ms burst at 0.0036-0.0116 s and then stops**: ~30 KB, about 5% of a frame.
  So the sensor is gated off by the firmware, not mis-negotiated.
- `pi_server.exe` is the PC-side service (`DriverXR2: found uvc camera:`), so on
  Windows it just opens the UVC camera; the gating is on the headset side.

Next: find the headset-side condition that powers the camera pipeline. Likely
candidates are `eSpiCmdWriteCameraSetting` (0x51) with a *different* payload
than the camera-sync one (the sync payload is applied but does not start the
sensor), or a state the headset only enters when it believes it is being worn
(proximity) or when its own SLAM service is running.

### The complete Windows host command set (whole boot capture)

Filtering `pimax_boot.pcapng` for real ASCII commands (dropping the telemetry
stream, which the naive parser misreads as strings) gives the **entire** set of
host->headset commands Windows sent during a full Pimax Play boot: 20 distinct
commands.

| t (s) | command | argument |
|---|---|---|
| 31.424 | `setprop screen_state 1` | |
| 31.424 | `setprop control_signal_restart_runtime 0` | |
| 31.424 | `getDeviceAuthState` | (x3) |
| 31.429 | `persist.sys.pmx.slam.type` | read only |
| 31.451 | `piPcSwicthIoctl` | `video 90` |
| 31.458 | `getAppCapacityLevel`, `ro.fota.version`, `ro.serialno`, `persist.vendor.audio.i2sup`, `getScreenBrightness`, `getSoftSN` | reads |
| 31.459 | `persist.sys.pmx.lighthouse.enable` / `.support` | reads |
| 31.761 | `getLeftControllerVersionCode` | `rSwVer 0` |
| 32.473 | `buildFullParamForDeviceStatusVpsRequest` | |
| 35.800 | `piPcSwicthIoctl` | `getConnectState` (x6) |
| 36.805 | `setTobiiEyeDeviceEnable 1` | eye tracker, not SLAM |
| 37.484 | `setDeviceAuthState` | activation blob |
| 69.518 | `shutDown` | |

**Conclusion: Windows sends no camera/SLAM-enable command over HID.** So the
tracking cameras are not gated by a host command; they must stream whenever the
UVC interface is streaming. That makes the remaining difference power state or
UVC bandwidth negotiation, not a missing command. Setting
`persist.sys.pmx.slam.type` to 0, 1, 2 and 3 changes nothing, and the headset
still delivers exactly one 8 ms burst per pipe-open.

Note the bandwidth contradiction: the descriptor offers NV12 1280x320 at
`dwFrameInterval` 333333 (30 fps) = 18.4 MB/s, but the endpoint advertises
`wMaxPacketSize` 1024 with `bInterval` 1 = 8.19 MB/s. The device cannot sustain
its advertised mode on this endpoint, which is presumably why
`dwMaxPayloadTransferSize` is 3072 (3 packets/microframe) even though
`wMaxPacketSize` reports one. Resolving what Windows actually negotiates needs a
UVC-level capture on Windows (USBPcap does not record isochronous transfers by
default, which is why `pimax_boot.pcapng` has none).

### Cameras: what the UVC payload headers show

`tools/uvc_capture` hexdumps the first payloads. They are well-formed UVC:

```
pkt len=3072 hdrLen=2 info=0x81 (FID=1 EOF=0) bytes: 02 81 00 00 00 00 00 00 ...
pkt len=3072 hdrLen=2 info=0x81 (FID=1 EOF=0) bytes: 02 81 80 80 80 80 80 80 ...
...
pkt len=3072 hdrLen=2 info=0x83 (FID=1 EOF=1) bytes: 02 83 80 80 80 80 80 80 ...
```

So the protocol is right: 2-byte header, FID/EOF set correctly, and the payload is
uniform `0x80`, i.e. mid-grey luma. The sensor is not delivering a real image and
each frame is truncated after about 10 packets instead of the ~200 a 1280x320
NV12 frame needs. Two frames, then the pipe goes quiet.

Measured behaviour, all at 34-byte structs, commit-before-alt:

| Action | Result |
|---|---|
| SET_CUR(PROBE)/(COMMIT) then alt 1, stream | one 8 ms burst (0.0036-0.0116 s), ~2 grey frames, then silence |
| echo the device's own probe back verbatim | identical |
| 48-byte UVC 1.5 structs instead of 34 | identical |
| alt before commit | identical |
| re-commit after the alt switch | `-7` timeout on the control transfers, then the interface wedges |

The last one is harmful: it leaves the camera interface unusable until the USB
device is re-plugged (`usb_submit_urb returned -2`, then `ENODEV` on both the
usbfs node and hidraw). Do not re-commit after the alt switch.

### SLAM runs on the PC, not the headset

> **Superseded (2026-11):** this section records the investigation that preceded the device-side
> 6DoF result. The shipped driver reads the headset's own map position from `0x09` while VST is off
> (`HeadsetDevice` pass-through) and integrates `0x31` velocity only as the fallback. The historical
> captures below are kept because they explain why the earlier conclusion was reached, not because
> they describe current behaviour.

The estimator is PC-side, so the cameras really must stream to the host:

- `pimax_slam.pi.dll` is a **PE32+ x86-64** Windows DLL (4.5 MB).
- `slam/` ships `voc_GEN_8X4.dbow` (a DBoW2 vocabulary) and
  `pimax_database.bin` / `pimax_database_h2.bin`, i.e. an ORB-SLAM/VINS-style
  visual-inertial stack, plus `device_calibration.xml` and
  `models_and_config/`.
- `pi_server.exe` (also PE32+ x86-64) consumes the camera through **Media
  Foundation** (`MFEnumDeviceSources`, `enableUvcStream:`, `[uvc]` logs), i.e.
  standard UVC, not the AIT vendor DLLs (it does not reference them).

There is no on-device pose stream to use instead: with the headset awake the
telemetry is IMU only (`reports == imu`, `unknown == 0`), and no camera/SLAM
enable command exists in the Windows host command set. So the remaining
difference from Windows is in the UVC streaming parameters themselves.

## Is the camera init a heartbeat? No — it is an explicit command

Decompiled `pi_server.exe` and checked. The answer to "is the camera init a
heartbeat/keepalive" is **no**.

### The real UVC enable path

`enableUvcStream:` is referenced at `0x1400e9144`; its function is
`FUN_1400e90d0(ptCtx, int enable)` at `0x1400e90d0`. It builds a **1025-byte**
buffer (1024-byte output report + report id) and sends one report:

```c
_Memory = alloc(0x401);          // 1025 bytes
memset(_Memory + 1, 0, 0x3ff);
*_Memory = 0xe00;                // byte0 = 0x00 (report id), byte1 = 0x0e
_Str = enable ? "1" : "0";
local_70 = "vstEnabl"; uStack_68 = "e ";
FUN_140010bf0(&local_70, _Str);  // => "vstEnable 1"
// string copied to byte offset 2 of the buffer
FUN_1400f3b90(ptCtx, _Memory);   // send
```

So the wire form is: report id `0x00`, then payload
`[0x0e]["vstEnable 0|1"]`, zero padded to 1024 bytes. It is gated on
`protoVer >= 0x11` (the P3B is 0x15, so it passes).

Note the command is **`vstEnable `**, not `setprop persist.sys.pmx.vst.enable`
which the driver used to send. `0x0e` is 14 = `strlen("vstEnable 1") + 3`.

### It is VST, not head tracking

`pi_server.exe` also carries `IPVRVSTComponent_V1` / `PVRVSTComponent_01`, so
VST (video see-through) is a separate component from SLAM. `vstEnable` therefore
drives passthrough, not the 4 tracking cameras.

Confirmed by hardware test: sending the exact decompiled frame
(`pimax-probe vst 1`) leaves the UVC stream unchanged (32 payloads, 2 frames,
5% fill, one 8 ms burst).

### Heartbeat commands do not start the camera either

Full `eSpiCmd` enum from the PDB (previously only partly extracted):

| Command | Value |
|---|---|
| `eSpiCmdWakeUpDev` | 54 (0x36) |
| `eSpiCmdKeepAlive` | 57 (0x39) |
| `eSpiCmdSetScreenState` | 41 (0x29) |
| `eSpiCmdWriteCameraSetting` | 81 (0x51) |
| `eSpiCmdSetDisplayMode` | 90 (0x5A) |
| `eSpiCmdTimeStameCali` | 240 (0xF0) |

`pimax-probe heartbeat <s> <hz>` sends `58 04 39 00 <hz> 00` (keepalive),
`58 03 36 00` (wake) and the `0x51` camera-sync frame every 213 ms. Sent 114
reports with zero failures and the camera stream was **unchanged**.

### Next lead

`pi_server.exe` has `active tracking system` / `deactive tracking system` and
`DriverSlam` strings. The SLAM start path (rather than VST) is where the
tracking-camera enable should be; xref those next.

### vstEnable is confirmed as the camera-open step, but it is not sufficient

The function that opens the UVC camera (`FUN_1400ef670`, reached from the
`DriverXR2: found uvc camera:` log at `0x1400efd3c`) calls
`FUN_1400e90d0(param_1, 1)`, i.e. `enableUvcStream(ctx, 1)`. So Windows really
does send `[0x0e]["vstEnable 1"]` as part of opening the camera, and the bytes
we send match the decompiled construction exactly (report id `0x00`, payload
`0x0e` + `"vstEnable 1"`, zero padded to 1024).

Order was then tested both ways on hardware:

| Sequence | Result |
|---|---|
| `vstEnable 1`, then open the UVC stream | unchanged (32 payloads, 2 frames, 5%) |
| open the UVC stream, then `vstEnable 1` mid-stream | unchanged |
| 213 ms loop of 0x39/0x36/0x51 | unchanged |

So `vstEnable` is genuinely part of the camera-open path, yet sending it from
Linux does not start the stream. The remaining gap is therefore not a missing
command but something in how the pipe/firmware state is established.

One more observation worth recording: the burst we do get is **not** a complete
grey frame. A frame is 614400 bytes (200 packets at 3072); we receive about 10
packets with uniform `0x80` luma and then an EOF. That looks like a frame the
device aborts early rather than a genuinely flat image.

## Windows capture analysis (`pimax_full.pcapng`, all root hubs, 2026-11-04)

The capture covers the headset being powered on, worn, SteamVR started, and the
headset powered off at the end. The headset enumerates twice: dev 42 (initial)
then **dev 45** (active, t = 24.06-68.63 s), VID:PID `34a4:0012`.

A separate device, **dev 46 = `2104:0220` Tobii**, is the eye tracker built into
the headset. It is the *only* device using bulk transfers in the whole capture
(`0x83` IN: 4839 x 1241 B structured vendor/memory blocks carrying the ASCII
string `"VRD02-"`; 373 x 16383 B high-entropy image blocks; `0x05` OUT: 4094 B).
Those are eye-tracking camera frames, not head-tracking frames. Do not confuse
the two.

### The Pimax device has no bulk and no isochronous traffic

USBPcap records the transfer type, so this is measured rather than inferred:

| Device | Endpoint | Transfer type | Payloads |
|---|---|---|---|
| Pimax dev 45 | `0x83` IN | **interrupt** | 1023 B x 41258 (telemetry) |
| Pimax dev 45 | `0x01` OUT | **interrupt** | 1023 B x 7048 (commands) |
| Pimax dev 45 | `0x80`/`0x00` | control | enumeration only |

There is **zero `ep 0x82` traffic** for the headset.

### The camera was never negotiated, let alone streamed

The full 363-byte configuration descriptor matches what Linux sees:

- interface 0: VideoControl, `bcdUVC` 1.50
- interface 1 alt 0: VideoStreaming, NV12, `1280 x 320`,
  `dwMaxVideoFrameBufferSize` 614400, `dwDefaultFrameInterval` 333333
- interface 1 alt 1: endpoint `0x82`, **isochronous**, `wMaxPacketSize` 1024,
  `bInterval` 1

The complete set of requests the host made to that interface:

| t (s) | request | meaning |
|---|---|---|
| 24.08 | `SET_INTERFACE alt=0 iface=1` | initial reset only |

No `SET_CUR(PROBE)`, no `SET_CUR(COMMIT)`, no `SET_INTERFACE alt=1`. Without
alt 1 the isochronous endpoint has no bandwidth allocated, so the camera cannot
have delivered data. (The `SET_CUR CS=0x02 iface=3 ent=5` at t = 24.84 and
24.87 is an audio volume control on interface 3, not a UVC commit.)

`pi_server.exe` contains a matching failure path:

```
[uvc]Access to the camera was denied by system privacy settings.
uvc read failed: E_ACCESSDENIED (0x80070005). Camera access was denied mid-stream
[uvc]Camera access still denied after retries; giving up.
```

So the most likely explanation is Windows camera privacy (or session policy)
blocking the UVC camera, with Pimax Play falling back to rotation-only tracking.

### Telemetry layout confirmed; no pose found

USBPcap strips the report id, so its payload is one byte earlier than the
1024-byte report the driver reads: scanning for unit quaternions finds one at
**USBPcap offset 0x14 = Linux offset 0x15**, exactly where `DirectXR2` decodes
the IMU quaternion. Our layout is correct.

A second report family (low nibble 0) carries 7 floats at USBPcap offset 8
(Linux 0x09). These are **not** a pose: the last four form a unit quaternion
that stays within +-0.02 of constant across 35 s of movement, while the first
three drift monotonically (x 0.505 -> 0.118). They are internal state, not
position or orientation. No varying position triple was found anywhere in the
telemetry.

### Correcting some published claims

Several widely repeated claims about this headset do not match the hardware:

| Claim | Measured |
|---|---|
| VID `0x28E4` / `0x0483` | `34a4:0012` |
| Tracking camera is vendor bulk, not UVC | it is UVC; the only bulk device is the Tobii eye tracker |
| Bulk IN endpoint `0x82` | `0x82` is isochronous (`bEndpointAddress` 0x82, `bmAttributes` 0x05) |
| Camera interface is 2 | interface 2 is HID (`class 0x03`); claiming it kills headset control |
| 640x480 grayscale at 60 Hz | 1280x320 NV12 at 30 fps |
| Calibration read over vendor control commands | it ships as `slam/device_calibration.xml` |
| `pi_tracking.dll` / `PimaxTracking.dll` | neither exists; the real one is `pimax_slam.pi.dll` |

## Open question that decides the next step

Everything above says the cameras were not used for tracking in that Windows
capture. Two possibilities remain, and only observation resolves them:

1. Tracking in that session was **rotation-only**. Then the camera was blocked
   (privacy), and a capture with the camera actually working would give the
   probe/commit values that are still missing.
2. The session gave **true 6DoF**. Then tracking is not camera-based on this
   model and the pose must be found in the telemetry, where no varying position
   has been located yet.

## ANSWERED by the Windows logs (`PimaxLogs/`, 2026-11-04)

The login is settled: **the tracking camera has never been enabled on that
machine, in any logged session.**

Across every `runtime/pvr_srv_log_*.txt` and `PiService/Log/*.log` (September to
November), the string `m_uvcEnabled` appears 34 times and is **always `0`**:

```
m_uvcEnabled:0
```

And these expected lines appear **nowhere at all**:

- `DriverXR2: found uvc camera:`
- `DriverP3C: uvc thread started.`
- `enableUvcStream:`
- `[uvc]Access to the camera was denied by system privacy settings.`

So the camera was not opened, and was not denied either: nothing ever tried.

### Why: VST is off in the profile

`runtime/profile.json` (plain JSON, user-editable) contains:

```json
"enable_vst": 0
```

and `enableUvcStream(ptCtx, enable)` is precisely the function that sends
`[0x0e]["vstEnable 0|1"]`. `pi_server.exe` references the `enable_vst` key. So
VST disabled -> camera stream disabled.

### The headset also reports no SLAM

> **Superseded (2026-11):** the headset does run its own SLAM and reports the resulting map position
> at `0x09` while VST is disabled; see "The 0x09 triple" below and `TRACKING-6DOF.md`. This section is
> the earlier IMU-only conclusion and is kept as investigation history.

Every connection logs the same sequence, 34 times out of 34:

```
AuthState:1
m_uvcEnabled:0
getDeviceSlamType
slam_type:0 report type:0
```

`slam_type` is **0 in every session ever logged**. There is no `SlamType` enum in
`PiPlayService.pdb` (only `pvrUniverseId_Slam = 34`), so 0 is the device's raw
value, not a named mode.

### Consequences

1. Every Windows session in these logs ran **without camera images**, i.e. 3DoF.
   The "does Windows do 6DoF?" question was never actually exercised, which is
   why the capture had no camera traffic.
2. Changing the OpenXR runtime (SteamVR <-> PimaxXR) cannot fix camera init:
   the camera is opened by `pi_server`, before and independent of any runtime.
3. The change that matters is enabling VST / the 6DoF tracking mode, then
   watching for `m_uvcEnabled:1` in the log.

### Other useful keys found in `pi_server.exe`

`uvc_vid`, `uvc_pid`, `uvc_error`, `slam_tracking_mode`, `slam_htd_tracking`.
None of these are logged and none are in `profile.json`, so the camera identity
and SLAM mode are configured somewhere not yet found (device side or another
config file). Worth remembering if flipping `enable_vst` alone is not enough.

`PiService/profile.json` has `eye_tracking_switch: 1`, which is why the Tobii
eye tracker streams (its bulk channel, see above). That session also shows
`tobii_device_process_callbacks failed with error: Connection to the eye tracker
was lost`, so the eye tracker has its own separate trouble.



## SOLVED: what VST is, and the exact camera negotiation

Capture `pimax_enable_vst_1.pcapng` (2026-11-04) was taken after setting
`"enable_vst": 1` in `runtime/profile.json`. The camera finally streamed.

### The logs confirm the gate

```
DriverXR2: found uvc camera:\?\usb#vid_34a4&pid_0012&mi_00#...
enableUvcStream:1
m_uvcEnabled:1
slam_type:0 report type:0        <- still zero
tracking_state: 4
start vst app C:\Program Files\Pimax\Runtime\pi_vst.exe
```

### Re-tested after the framing fix (corrects the record above)

The original `slam_type` experiment was run **before** the missing type byte was
fixed in `DirectXR2`, so every one of those `setprop` writes was malformed and the
"changes nothing" result proved nothing. Repeated with correct framing, setting
`persist.sys.pmx.slam.type` to 0, 1, 2 and 3 changes nothing observable: the
inbound report mix is identical at every value (telemetry `0x31` at ~680/s, the
driver's own IPD polls, and our own command replies). **No pose report and no new
report type appears**, so the headset does not publish a host-readable 6DoF pose.

### The USB camera stream has exactly one mode

The VideoStreaming descriptors admit no alternative, which is why no command can
widen the stream:

```
bNumFormats 1              FORMAT_UNCOMPRESSED, guid "NV12", 12 bpp
bNumFrameDescriptors 1
wWidth 1280  wHeight 320   dwMaxVideoFrameBufferSize 614400
bFrameIntervalType 1       dwFrameInterval(0) = 333333  (30 Hz)
```

One format, one frame size, one interval. The four 60-120 Hz global-shutter
cameras described by Pimax are internal to the XR2 and never cross this interface;
what the host can see is a single downscaled 30 Hz NV12 frame carrying two
640x320 crops, about 57 mm apart. Nothing in this driver consumes it: the headset
runs its own SLAM and reports the result over HID, so the camera stream is only of
interest to someone building a host-side estimator, and at 30 Hz with that
baseline it would be limited to roughly 1-1.5 m of usable depth.

**VST = Video See-Through**, i.e. passthrough, and it is a *separate
application* (`pi_vst.exe`). It has nothing to do with head tracking: with the
camera streaming, `slam_type` is still 0, and the telemetry contains no pose
(the only orientation is the IMU-fused quaternion at report offset 0x15). So on
this headset the head pose really is IMU-only 3DoF, and the cameras exist for
passthrough. That matches the field report that tracking felt "off".

### Exact UVC open sequence (from the capture)

`SET_CUR(PROBE)`, wLength **48** (UVC 1.5), interface 1:

```
0100 01 01 15160500 0000 0000 0000 0000
0000 0060 0900 00000000 00000000 03 01 00 01 0000...
```

`SET_CUR(COMMIT)`, same but `dwMaxPayloadTransferSize = 0x0c00` (3072):

```
0100 01 01 15160500 0000 0000 0000 0000
0000 0060 0900 00000c00 00000000 03 01 00 01 0000...
```

then `SET_INTERFACE alt=1 iface=1`. Decoded:

| Field | Value |
|---|---|
| bmHint | 1 (dwFrameInterval) |
| bFormatIndex / bFrameIndex | 1 / 1 |
| dwFrameInterval | 333333 (30 fps) |
| dwMaxVideoFrameSize | 614400 |
| dwMaxPayloadTransferSize | **0 in PROBE, 3072 in COMMIT** |
| bmFramingInfo / preferred/min/max | 0x03 / 1 / 0 / 1 |

Notably Windows never issues `GET_CUR(PROBE)` first; it goes straight to
`SET_CUR`. That is why echoing the device's 34-byte GET response was never
going to work.

### Exact vstEnable frame (from the capture)

```
0b 00 00 00 "vstEnable 1"
```

Length byte is **strlen = 0x0b = 11**, then 3 pad bytes, then the string. This
is the same `[len][pad3][data]` framing as every other command. Our
`pimax-probe vst` had been sending `0x0e` (len+3) and the string at offset 1,
because the decompiled pointer arithmetic was misread; it has been corrected.

### Still open

Replicating all of the above on Linux (correct vstEnable, 48-byte PROBE with
bmHint=1 and payload 0, COMMIT with 3072, then alt 1, with and without a
213 ms heartbeat) still yields only the stub burst: 32 payloads, ~98 KB, two
frames, then silence. The commands match byte for byte, so the remaining
difference is in how the pipe is owned on the host side, not in the command
encoding.

### Tested with the headset fully active (2026-11-04) - still no stream

The hypothesis that the camera needs the headset fully initialised and rendering
was tested directly: SteamVR running, driver connected, `activated object 0`,
`Direct mode: enabled` at 120 Hz, compositor presenting. With the headset in that
state, sending the corrected `vstEnable 1` and the byte-exact Windows UVC
sequence still produced only the stub burst (32 payloads, ~98 KB, two frames,
then silence).

Also added: claiming interface 0 and listening on the UVC status interrupt
endpoint `0x81`, which `uvcvideo` always opens and which Windows read 15 bytes
from. It stayed silent on Linux.

So the host-visible differences we could find are exhausted. The commands are
byte-identical to Windows; the remaining difference is below that level.

### The 0x09 triple is a position when the device's SLAM runs

> **Superseded (2026-11):** the walk-around capture below was taken while the device's SLAM was not
> running (`slam_type` 0 on every connection). In that state `0x09` adapts slowly and is not a
> position. With SLAM running and VST off, the same bytes are the headset's map position in metres,
> and that is what the shipped driver publishes under `tracking.passThroughDevicePose`. The field is
> therefore **mode-dependent**, not one thing: SLAM on -> position; VST on -> gravity direction; VST
> off and SLAM not running -> a slow internal estimate. `pimax-probe info` and the `device tracking:`
> log line say which state the unit is in.

The earlier measurement, retained as the evidence for the IMU-only state: for samples with a valid
quaternion, the rate of change of the three floats at offset 0x09 had a median of 0.014 units/s (95th
percentile 0.40), far too slow for walking. With `slam_type` 0 on every connection at that time, the
headset was doing IMU-only 3DoF orientation.

### The exact host sequence when VST works (from `pimax_enable_vst_1.pcapng`)

Two distinct framings are used, confirmed from the raw bytes:

| Format | Layout | Used by |
|---|---|---|
| A | `[len][pad3][len2][pad3][data1 @8][data2]` | `setprop`, `get*`, `piPcSwicthIoctl`, ... |
| B | `[len][pad3][data @4]` | `vstEnable`, `vstGetCameraCalibInfo` |

Everything the host sent, in order:

| t (s) | format | command |
|---|---|---|
| 8.98 | A | `setprop screen_state 1` |
| 8.98 | A | `setprop control_signal_restart_runtime 0` |
| 8.98 | A | `getDeviceAuthState` (x3) |
| **9.00** | **B** | **`vstEnable 1`** |
| **9.00** | **B** | **`vstGetCameraCalibInfo`** |
| 9.00 | A | `persist.sys.pmx.slam.type` (read) |
| **9.02** | ctrl | `SET_CUR(PROBE)`, `SET_CUR(COMMIT)`, `SET_INTERFACE alt=1 iface=1` |
| 9.20 | A | `getAppCapacityLevel`, `ro.fota.version`, `ro.serialno`, `persist.vendor.audio.i2sup`, `getScreenBrightness`, `getSoftSN`, `persist.sys.pmx.lighthouse.enable`, `.support` |
| 9.39 | A | `piPcSwicthIoctl` **`video 90`** |
| 10.22 | A | `buildFullParamForDeviceStatusVpsRequest` |
| 15.35 | A | `piPcSwicthIoctl` `getConnectState` (x8) |
| 15.42 | A | `piPcSwicthIoctl` `video 0` |
| 19.13 | A | `setTobiiEyeDeviceEnable 1` |
| 19.75 | A | `setDeviceAuthState` |
| 55.73 | A | `shutDown` |

Two things this settles:

1. **`vstGetCameraCalibInfo` was a step we had never sent.** It goes immediately
   after `vstEnable` and *before* the UVC probe. Added to `pimax-probe vst`.
2. **The display mode is not the gate.** The camera is opened at t=9.02, while
   `video 90` is not sent until t=9.39. So the stream starts before the display
   is switched to 90 Hz, which rules out "the display must be on first".

Replaying this exact sequence from Linux (correct `vstEnable`, plus
`vstGetCameraCalibInfo`, then the byte-exact 48-byte PROBE/COMMIT and alt 1,
with SteamVR holding the headset active and the display in direct mode) still
yields only the stub burst. So the remaining difference is not in the command
stream; it is below it.

`pi_vst.exe` itself consumes frames through the SDK call `pvr_getVSTStreamFrame`
rather than touching UVC directly, and its own log in that session ends with
`[APP]pvr_getVSTStreamFrame failed.`

## Investigation notes: the PVR client chain (RE, 2026-11-04)

Goal of this pass: determine whether the cameras are reachable any other way than
the UVC device, and what the vendor software actually asks the runtime for.

### The chain

```
pi_vst.exe  --LoadLibraryA("LibPVRClient64.dll") + getPvrInterface-->
            PVR client library  --\\.\pipe\platformservice-->  pi_server
```

- `pi_vst.exe` never touches UVC itself; everything goes through the SDK.
- The SDK client in our copy is `Runtime/LibPvrPlatformClient.dll` (298 KB) and
  the one string it contains of interest is `\\.\pipe\platformservice`.
  `LibPVRClient64.dll` itself is not in the shipped tree, so it is presumably
  produced on the target machine or aliased.
- `pvr_getVSTStreamFrame` appears as a name only in `pi_vst.exe` and
  `Managed-PVR.dll`; the implementation lives behind the pipe, i.e. in
  `pi_server`/`PiPlatformService`.
- Therefore **`pi_server` is the sole owner of the UVC camera**. No client has a
  competing path, which is consistent with our userspace capture being able to
  open and negotiate the device while never receiving a stream.

### The SDK types (from `ThirdParty/pvr/PVR_Types.h`, which ships in the tree)

```c
pvrVSTType:         None = 0, Mono = 1, Stereo = 2
pvrVSTStreamFormat: UNKNOWN = 0, NV12 = 1, RAW8 = 2
pvrVSTDistortionType: UNKNOWN = 0, FISHEYE4 = 1

pvrVSTStreamFrame {
  uint32_t frameIdx; double exposureTime;
  uint32_t width, height, stride; uint8_t* buffer;
}

pvrPoseStatef {
  pvrPosef ThePose;              // "Position and orientation"
  pvrVector3f AngularVelocity, LinearVelocity;
  pvrVector3f AngularAcceleration, LinearAcceleration;
  double TimeInSeconds; unsigned int StatusFlags;
}
pvrTrackingState { pvrPoseStatef HeadPose; pvrPoseStatef HandPoses[2]; }
```

So the API is 6DoF-capable (`ThePose` is position *and* orientation, with
velocities), regardless of what this headset actually fills in.

### The stream is the VST buffer, and its layout is confirmed

`CustomHeadsetOpenVR/src/Helpers/PimaxCamera.cpp` contains a working consumer:

```c
const uint32_t frameSize = (cameraResolutionWidth * cameraResolutionHeight
                            * numCameras * 3) / 2;
pvr_getVSTStreamFrame(session, pvrFrameIndex, &frame);
pvrFrameIndex = frame.frameIdx + 1;
case pvrVST_FORMAT_NV12:
    memcpy(dst, frame.buffer, frameSize);
```

One call returns the **whole interleaved buffer for every camera**. With
`pvrVSTTypeStereo` (2 cameras), `width * height * 2 * 1.5` = 640*320*2*1.5 =
614400, which is exactly our UVC frame size. So:

- the UVC 1280x320 NV12 stream **is** the VST buffer,
- it holds two 640x320 NV12 images back to back,
- each camera is fisheye4 with its own intrinsics and cam-to-HMD extrinsic.

That reference consumer is a passthrough implementation (it forwards NV12 to
SteamVR's camera API with `VRDistortionFunctionType_FTheta`), so on its own it
does not prove the same buffer feeds tracking - but it is the only camera data
the device exposes.

### Implications and open questions

1. Because `pi_server` owns the camera and clients only see it through the pipe,
   a Linux implementation must stream UVC itself; there is no shortcut. Our
   `tools/uvc_capture` is the right approach.
2. The vendor app's own log in the working session ends with
   `[APP]pvr_getVSTStreamFrame failed.`, i.e. even Pimax's passthrough client
   failed to get frames in that run. Worth checking whether that is the normal
   state or a regression.
3. Whether the same stereo pair also feeds SLAM is still unresolved. Next step is
   the `pi_server` tracking path (`DriverSlam`, `active tracking system`,
   `slam_type`) to see what it starts and whether it opens the camera itself.
4. The field report that tracking "felt off for months" plus `slam_type:0` in
   every logged session is consistent with a regression where SLAM silently
   stopped running and the headset fell back to IMU-only 3DoF.

## Investigation notes: pi_server is the SLAM host (RE, 2026-11-04)

### Tracking configuration, from the client logs and the PDB

`PimaxClientLogs/main.log` reports, for every connected session:

```
HMD_hmd_tracking_mode: 1
HMD_hmd_tracking_status: 3
runtime_uvc_error: 0
```

and the deleted state (`isReady: 0`) is `mode 0 / status 0 / uvc_error -1`. The
mode enum comes from `PiPlayService.pdb`:

```
TrackingMode_Unknown = 0
TrackingMode_InsideOut = 1     <- what this headset reports
TrackingMode_NineAxis = 2
TrackingMode_Lighthouse = 4
```

So the headset is configured for **inside-out** tracking, and the client sees no
UVC error. The client writes the passthrough switch as the config key
`runtime_enable_vst` (i.e. `enable_vst` in `profile.json`).

### SLAM is a component of pi_server, not a separate program

`pi_server.exe` references `pimax_slam.pi.dll` **and** both of its ingestion
entry points:

- `HeadsetPutHmdImuData` - IMU samples
- `HeadsetPutCameraImage` - camera frames

So `pi_server` loads `pimax_slam.pi.dll` and feeds it. It is the SLAM host.
Both ingestion functions are gated on the same object flags:

```c
if (*ctx == 0 || ctx[0x80] == 0 || ctx[0x81] != 0) { ...not tracking... }
else { ...feed SLAM... }
```

`ctx[0x80]` is the "tracking active" flag - the same one the tracking-system
deactivate function clears. So SLAM only receives data while the tracking system
is marked active.

### SLAM state travels over nanomsg IPC

`pi_server` creates an `nng` subscriber socket for `ipc://pimax/slam_state` and
instantiates `pvr::driver::SlamDeviceHmd`. The complete endpoint set in
`pi_server.exe` is:

```
ipc://pimax/imu_data
ipc://pimax/rifts_imu_data
ipc://pimax/rifts_hmd_state
ipc://pimax/slam_state
ipc://pimax/rifts_controller_imu_data0
ipc://pimax/rifts_controller_imu_data1
ipc:///pimax/rifts_controller_state_%d
```

`rifts_hmd_state` is the head pose channel; `rifts_*` is an internal product
codename. Note both `ipc://pimax/...` and `ipc:///pimax/...` forms are used.

### What this means

The visual SLAM input is the camera. With no frames, `pimax_slam` runs on IMU
alone, which produces exactly the 3DoF behaviour observed: orientation drifts and
there is no translation. `tracking_warning_flags` does `16 -> 0` early in every
session, including sessions with the camera disabled, so it is a start-up
transient and not a health indicator.

This also makes the open-source route concrete and removes the need to emulate
Pimax's stack at all:

The earlier plan here was to build a host-side estimator from this stream. That work was written and
then deleted, because the headset already runs SLAM and reports the result over HID (see
[TRACKING-6DOF.md](TRACKING-6DOF.md)); reconstructing it on the PC would be a second opinion about data
that is already complete. The stream stays characterised for anyone who wants it: 2 x 640x320 NV12,
fisheye4, second camera at `width * height`, and the factory intrinsics/extrinsics in
`slam/device_calibration.xml`, which the project parses (`Calibration.cpp`).

### Two more facts about the capture problem (2026-11-04)

1. **The stub burst is invariant.** Varying the isochronous URB geometry made no
   difference at all: 21 packets x 24 URBs, 8 x 64 and 64 x 16 all produce
   exactly the same result - 32 data payloads, 98240 bytes, two frames, then
   silence. So this is not a scheduling or buffer-size artefact on our side.

2. **uvcvideo now fails earlier than the probe.** The most recent probe attempt
   logs:

   ```
   uvcvideo 4-2.1:1.0: Found UVC 1.50 device Pimax_Crystal (34a4:0012)
   uvcvideo 4-2.1:1.0: No streaming interface found for terminal 32771.
   ```

   `32771` = `0x8003`, i.e. uvcvideo's OUTPUT-terminal tag for terminal 3. It
   gives up while matching the VideoStreaming interface to the control chain,
   before it ever issues `SET_CUR(PROBE)`. The descriptors themselves are
   unchanged (`bInCollection` 1, `baInterfaceNr` 1, VS header `bNumFormats` 1,
   `bTerminalLink` 3, NV12, 1280x320), and no `/dev/video*` is created.

   So there are (at least) two independent uvcvideo-level obstacles on this
   device, and the earlier short-probe failure is only one of them.

### Periodic re-commit does not help

Hypothesis: the device might stream only a couple of frames per COMMIT, so the
host would need to re-commit while streaming. Tested by re-issuing
`SET_CUR(COMMIT)` every 100 ms, 33 ms and 500 ms during the stream: all three
give the same 32 payloads / 98240 bytes / two frames. So the stall is not a
missing periodic commit.

Note this was done by re-committing *while streaming with alt 1 already set*,
which is different from the earlier experiment that re-committed immediately
after the alt switch and wedged the interface.

### Shipping constraint (important)

`uvcvideo` does not bind to this device, so the VideoStreaming interface is free.
A userspace driver over usbfs/libusb therefore needs **no kernel changes**, which
is the right shipping story: users install the driver, not a patched kernel. The
open question is only why the device stops after the first burst, and that is a
host-side URB detail rather than anything requiring a kernel edit.

## The camera burst is static: the device is not producing images

Three independent host implementations now produce exactly the same result:

| Implementation | Result |
|---|---|
| `tools/uvc_capture` (libusb, many URB geometries) | 32 payloads / 98240 B / 2 frames |
| + periodic `SET_CUR(COMMIT)` at 33/100/500 ms | identical |
| `tools/uvc_usbfs` (direct usbfs, `USBDEVFS_URB_ISO_ASAP`, explicit packet count) | identical |

And the decisive test: an FNV-1a hash over every received payload byte is
**identical across runs**:

```
run 1: payloadHash=37f73da69eab9783 frames=2 bytes=98240 bestFill=30700/614400 (5%)
run 2: payloadHash=37f73da69eab9783 frames=2 bytes=98240 bestFill=30700/614400 (5%)
run 3: payloadHash=37f73da69eab9783 frames=2 bytes=98240 bestFill=30700/614400 (5%)
```

The payload is uniform `0x80` (mid-grey) and never changes. A live sensor cannot
produce an identical buffer on three consecutive pipes. So the device is
replaying a **static stub**, then going quiet, exactly as if the sensor were not
running.

### Combined evidence that the camera subsystem is not working

1. The host side is correct: three implementations, byte-exact Windows probe and
   commit values, correct `vstEnable` framing, status endpoint claimed, headset
   active and rendering, periodic re-commit. All identical.
2. The received data is static across runs (hash above), so no image is captured.
3. Pimax's own passthrough client logs `[APP]pvr_getVSTStreamFrame failed.`
4. The shipped SLAM module requires four 640x480 images while the hardware
   exposes two 640x320.

Conclusion: this headset's camera subsystem does not deliver frames at all, in
this firmware, to anyone. This is not a host-side bug we can fix, and it is not
a configuration switch. It is why SLAM never produced 6DoF and why tracking is
IMU-only 3DoF.

### What that means for shipping

- **No kernel changes are needed** and none are justified: `uvcvideo` does not
  bind to this device, the VideoStreaming interface is free, and a userspace
  driver is the correct approach. The blocker is device-side.
- The driver as it stands (correct display, correct stereo, 3DoF tracking) is
  working and shippable.
- 6DoF on this unit would require the firmware to start feeding the sensor,
  which no host-side work can trigger.

## CORRECTION: the camera does stream - on Windows

The earlier conclusion in this document ("the camera subsystem does not deliver
frames at all") was **wrong**, and the field report that passthrough visibly
works is the evidence that disproves it.

Measuring the Windows capture properly:

```
ISO IN packets on ep 0x82 (dev 16): 3153
time span: 9.06 .. 59.27 s   (continuous)
total payload bytes: 114.5 MB
rate: ~62 packets/s, ~2.2 MB/s captured
```

So on Windows the camera streams **continuously for 50 seconds**, 114 MB. (The
captured rate is far below the ~18 MB/s a 1280x320 NV12 stream at 30 fps needs,
because USBPcap truncates to 65507-byte snapshots and drops packets, but the
continuity is unambiguous.)

Windows achieves this with **only about 32 HID commands** in the whole session -
the `fd03`/`8300` frames that appear on ep 0x01 in the capture are IN telemetry
misrecorded by USBPcap, not host traffic. So there is no high-rate host keepalive
propping the stream up.

### What we know about the Linux side

| Test | Result |
|---|---|
| libusb, URB geometries 21x24 / 8x64 / 64x16 | 32 payloads, 98240 B |
| direct usbfs with `USBDEVFS_URB_ISO_ASAP` | identical |
| periodic `SET_CUR(COMMIT)` 33/100/500 ms | identical |
| HID telemetry drained concurrently | identical |
| per-packet status | 23968 ok, **0 errors** |

So the host asks correctly, the pipe reports no errors, and the device delivers
exactly 98240 bytes (32 payloads) and then sends empty packets indefinitely.

The Windows and Linux sequences are byte-identical in control space (PROBE with
bmHint=1, COMMIT with 3072, then alt 1). The remaining difference is therefore
inside isochronous transfer handling, not in commands.

### Open leads for that difference

1. Endpoint `wMaxPacketSize` is 1024 with `bInterval` 1 (mult = 0), while the
   probe advertises `dwMaxPayloadTransferSize` 3072. Windows' driver may
   configure the pipe so that three transactions per microframe are scheduled;
   a usbfs client may not replicate that scheduling exactly.
2. The device may require the alt setting to be re-armed per burst; each fresh
   open produces another 98240 bytes, so the arming itself works but does not
   persist.
3. Nothing about HID, keepalive or commit timing affects it.

Status: host-side capture on Linux remains unsolved, but the device is
functional and the fault is definitively host-side.

### The 98240-byte burst is invariant to everything the host controls

All of these produce byte-identical output (98240 bytes, 32 payloads, two EOFs,
~24000 packets, zero errors, same hash):

| Variation | Result |
|---|---|
| packets/URB = 32, 12 URBs | 98240 B |
| packets/URB = 21, 24 URBs | 98240 B |
| packets/URB = 8, 64 URBs | 98240 B |
| packets/URB = 64, 16 URBs | 98240 B |
| packets/URB = 1, 128 URBs | 98240 B |
| packets/URB = 4, 200 URBs | 98240 B |
| packets/URB = 2, 256 URBs | 98240 B |
| periodic COMMIT 33/100/500 ms | 98240 B |
| HID telemetry drained concurrently | 98240 B |
| direct usbfs + ISO_ASAP | 98240 B |

And the Windows control traffic contains nothing extra: the complete set of
control records on the headset for a working session is enumeration,
`GET_CUR(PROBE)` (which returns 34 bytes there too, and Windows simply tolerates
it), `SET_CUR(PROBE)`, `SET_CUR(COMMIT)`, `SET_INTERFACE alt=1`, and one audio
volume control on interface 3. The status interrupt endpoint `0x81` is used
**once, at t=59.27 s when streaming ends**, not during it.

So the host side is complete and correct, and the device still stops after
exactly 98240 bytes per arm. Since Windows sustains the stream for 50 s with the
same control traffic, the difference is inside isochronous transfer handling in
the host stack, not in anything a UVC client sends.

Next diagnostic (not necessarily shippable): get `uvcvideo` to bind and see
whether the in-kernel driver sustains the stream. If it does, the required
behaviour becomes observable and can be replicated in userspace; if it also
stops at 98240 bytes, the difference lies elsewhere (for example in how the
device is clocked or powered while streaming).

## THE FRAMING BUG: a mandatory type byte we never sent

The USBPcap header is **27 bytes**, not 28. Every payload parsed with an offset
of 28 was shifted by one byte, which is how the earlier - wrong - framing table
was derived. Re-parsing at the correct offset gives the real format:

```
[type(1)][len1(1)][pad(3)][len2(u32 LE)][data1][data2]
```

with `data1` at offset **9**, and the type byte first:

| type | meaning | example |
|---|---|---|
| `0x05` | info request | `05 06 00 00 00 00 00 00 00` |
| `0x0C` | setprop | `0c 16 00000000 00 "setprop screen_state 1"` |
| `0x2C` | get | `2c 12 00000000 00 "getDeviceAuthState"` |
| `0x1C` | ioctl | `1c 0f 000000 08000000 "piPcSwicthIoctl" "video 90"` |
| `0x0E` | vst command (no len2 field, data at offset 5) | `0e 0b 000000 "vstEnable 1"` |

`DirectXR2` had been sending `[len1][pad3][len2][pad3][data1][data2]` - **with no
type byte at all**. The device therefore read the length as an invalid type and
ignored every command the driver ever sent. That is why no command was ever
acknowledged on Linux: no auth reply, no camera calibration, no `vstEnable`, and
hence no camera stream.

### Fixed, and the camera now streams continuously

With the type byte added (and the correct offsets), the UVC capture changes
completely:

| | before | after |
|---|---|---|
| data span | 0.0043 - 0.0122 s (8 ms) | 0.0043 - 3.9801 s (full run) |
| frames in 4 s | 2 | **120 (= exactly 30 fps)** |
| bytes | 98240 | 3,739,260 |

So the endpoint, the "stub burst" and every earlier dead end were consequences of
this one framing error. Payload per frame is still only about 5% of 614400 bytes,
so capturing a complete frame needs packet/URB tuning, but the stream itself is
now alive and correctly paced.

### With the type byte fixed, the calibration reply arrives

Sending `0x0C setprop screen_state 1`, `0x0E vstEnable 1` and
`0x0E vstGetCameraCalibInfo` over HID now produces, on Linux:

```
0e 01 b0 00 00000000 0000 | 00002044 0000f043 f01aa343 b1677543 e7ff6643 d7086743 c7f2823d 03e08fbd edcb223d ...
                           640.0    480.0    326.21   245.40   231.00   231.03   0.06394  -0.07025 0.03975
```

Reply layout: byte 0 = type `0x0E`, byte 1 = 1 (ok), bytes 2-3 = u16 payload
length (176), bytes 4-9 zero, then the camera model from offset 10:
width, height, fx, fy, cx, cy (f32), followed by four fisheye4 coefficients.
These numbers match the Windows log exactly (`id:0,640.000000,480.000000,
326.210449,245.405045,230.999619,231.034531`, `distortion:0.063940,-0.070251,
0.039745,-0.010096`).

So the full input set for a stereo-inertial estimator is available on Linux: two 640x480 fisheye cameras
with intrinsics, distortion and extrinsics from the device itself, the factory XML as a cross-check, and
a live 30 fps stream. Capturing complete frames is still an open engineering question — reads yield about
1/20 of a frame per interval at an exact 30 fps cadence, which is a per-microframe sizing question rather
than a protocol one. None of it is on the path this driver takes, for the reason above.

## IPD / lens separation (P3B)

The Crystal reports its measured interpupillary distance, so a driver does not
have to guess and does not have to trust a config file.

**Request** — a bare report, type byte only, zero-filled to 1024 bytes:

```
[0x1B][00 x 1023]
```

**Reply** — same type byte, little-endian `float32` in millimetres at offset 1:

```
[0x1B][ipd_mm f32][...]
```

Verified on hardware: `31 88 34 8a 42` -> `68.875` mm, and the value changes when
the lenses move (an older capture of the same unit recorded 67.758 mm).

Where this comes from: `PiPlayService.exe` (not `pi_server.exe`) holds
`SERVICE::HidServiceForP3B::SendGetIpdCommand`, which zeroes a 1024-byte buffer,
writes `0x1B` into byte 0 and sends it; the matching `ProcessIpd` reads the float
at `payload + 1` and rejects anything outside 0-100 or non-finite, logging
`[P3B] ipd is error`. The PDB that ships in `Runtime/` belongs to
`PiPlayService.exe` (its `.text` size matches that binary, not `pi_server.exe`),
so its public symbols are only usable for that image.

Note the set direction was **not** observed in any capture: every USA capture we
have predates an IPD change, so `writeIpd()` is a guess (same report with the
float payload) and is gated behind the probe's explicit `ipd --set` path.

`DirectXR2::readIpd()` must not read the hidraw node directly: `start()` runs a
read thread that consumes reports, so the reply is captured in `dispatch()` and
`readIpd()` waits for the sequence counter to advance.

### Setting IPD (lens motors)

The set direction is a **different command** from the read, and it took a
hardware experiment to pin down:

```
request:   [0x2B][ipd_mm as f32 LE][00 ...]
```

That is: report type `0x2B`, absolute millimetres, float32 at payload offset 1,
1024-byte report. Travel is 58-72 mm on a Crystal.

Verified 1:1 against the read command:

| sent | read back |
|---|---|
| 66.5 | 66.498 |
| 70.0 | 69.998 |
| 68.5 | 68.510 |

Two mistakes worth recording, because both are easy to repeat:

1. **`0x1B` is read-only.** Sending the read command with a float payload does
   nothing at all - no error, no motion.
2. **The payload is a float, not an integer.** Reading `pi_server`'s
   `DriverXR2: write physical_ipd` path suggests an int32 (`(target - offset) *
   1000`), and sending ints does produce motion - but of the wrong kind. Any
   positive int is read as a denormal float near zero and clamps to the low end
   (58.0), any negative int is read as NaN and clamps to the high end (72.0), so
   it looks like a working direction control with no magnitude. The device is
   really just reading garbage floats. Send a real float32 and it tracks exactly.

The motors are slow: a move takes several seconds and readings taken during
travel are meaningless (a 1 mm step can read as mid-travel values for 5+ seconds).
Poll until two or three consecutive readings agree before trusting one.

`pimax-probe ipd <mm>` and `ipdf`/`ipdraw` (raw float/int payloads) exist for
this kind of calibration. `ipd` clamps to the 58-72 mm travel; `ipdf` and
`ipdraw` write their payload verbatim and deliberately bypass that clamp, so
they can drive the motors outside it.

### Tracking the physical IPD buttons

There is **no push notification** for IPD changes. A sniff of the HID device while
the buttons were pressed showed only the IMU stream: the headset answers when
asked and never volunteers a lens position. (That is why Pimax's own overlay looks
live - their runtime polls a status report continuously.)

So live tracking is a poll, and two things matter:

- **Rate.** `display.ipdPollMs` defaults to 200 ms, giving ~5 Hz updates with one
  1 KiB request/response each. Publishing is timestamped 208 ms apart in practice,
  which is visually immediate while the motor runs.
- **Quantisation and hysteresis.** The encoder both jitters by hundredths of a
  millimetre between reads *and* drifts slowly on its own (~0.03 mm/s idle). At
  0.1 mm quantisation that crosses a step every few seconds, and every published
  change pops SteamVR's IPD overlay. Values are therefore rounded to 0.1 mm and:

  - while the knob is moving (any change >= 0.2 mm within the last second) publish
    on every 0.1 mm step, so the overlay tracks in realtime;
  - when idle, only publish once the value has moved >= 0.5 mm from what was
    published, so drift and jitter stay silent.

Half a millimetre is far below anything perceptible in the eye transforms, and it
is the difference between an overlay that follows your fingers and one that pops
up on its own.

## Rocker buttons (SOLVED: byte 0x8a of the telemetry report)

The volume rocker arrives as **one byte at offset `0x8A`** of every `0x31` report,
held for as long as a button is down: `0` idle, `1` volume down, `2` volume up.
Found by capturing while pressing them and looking for bytes that change a handful
of times: five bursts of `2` and three of `1`, matching the presses. The volume level
at `0x84` steps down in step with the down-presses, so the headset acts on them locally as well.

The driver decodes this into `DirectXR2::latestButtons()` and publishes it as HMD
input components, but SteamVR's generic HMD bindings only bind `/user/head/proximity`
- there is no HMD input path it will bind to a button action, so nothing consumes them
yet. Driving the UI needs a virtual controller with an aim pose, not an HMD component.


### Correction: 0x6e is the wear flag, 0x89 is the screen, and neither is a raw sensor

An early note read `0x89` as an active-low nose-cavity sensor, found by covering the sensor while
the headset lay still. The byte does change under that test, but it is not the sensor: the producer
of the record says what it is, and the running headset confirms it.

`libVrWiredMode.so` writes both bytes from JNI callbacks that the headset's Java service invokes:

```
notifyPsensorChange(float p):  gProximity = (p == 0.0)      ->  byte 0x6e
notifyScreenState(int state):  gScreenState = state         ->  byte 0x89
```

- **`0x6e` is the wear flag.** It is the headset's own conclusion from its P-sensor, `1` = worn,
  and it is the byte the driver latches on. A labelled capture (15 s on a desk, 25 s worn, then
  removed) shows it `0` on a desk, `1` for exactly the worn interval, `0` immediately on removal —
  one transition each way.
- **`0x89` is the headset's Android screen on/off state.** A live capture changed it `1 -> 0 -> 1`
  exactly when `notifyScreenState` logged `0` and `1` for a `KEYCODE_POWER` toggle, and it read `1`
  whenever the screen was on regardless of what the nose cavity saw. The label "raw sensor that
  stays 1 for ~11 s after removal" was the screen going to sleep a while after the headset came
  off, and "false-triggers when moved" was the screen waking again.

Its polarity is worth stating because it is easy to invert twice: **`0x6e` is `1` when worn.**

`pimax-probe wear [seconds]` prints only debounced transitions of `0x6e`, which is the quickest way
to re-check on other firmware:

```
[   0.32s] byte=0x00 worn=no
[  12.10s] byte=0x01 worn=YES
```

**It is a proximity sensor, not a head detector.** Resting the headset on fabric that covers the
sensor reads as worn, correctly, because that is what the sensor measures. When the flag appeared
"stuck" at worn with the headset set down, the headset was lying on a shirt. No firmware fault, and
nothing to work around in software: the two inputs are eyes and this flag, and the flag is trusted.

**`pi_server`'s wearer path is inert on this unit.** The Windows runtime dispatches on the envelope
type byte and `case 0x19` stores the payload's first u32 at `+0x8f0`, then `FUN_1400ba3fb` takes bit
23 of it and logs `proximityPresent: `. All three Windows captures contain **zero** inbound `0x19`
reports, and a 90 s Linux sniff saw only the telemetry stream, so that flag never leaves its
initialised value. Two further `proximity: ` log sites read a parsed struct field at `+0x31` / `+0x79`
— offset -1 from the raw report, i.e. report `0x89` — under a different name, which is the same
screen byte this document just renamed. Do not restate the `0x19` / bit-23 mapping as fact.

### How the driver uses the wear flag

`ProximityConfig` in `src/driver/Config.h` holds `enabled` and `unwearSeconds` only. Which byte is
read is not configurable and has not been since the offset/invert/debounce keys were removed: the
flag is `0x6e`, the polarity is `1` = worn, and both were measured.

SteamVR is fed the standard way: `Prop_ContainsProximitySensor_Bool` plus a boolean `/proximity`
component updated through `VRDriverInput()`, which makes it blank the display and park the
compositor when the headset comes off.

The wear latch itself needs both inputs clear for `unwearSeconds` because a single stray report
while the headset is being put on must not blank the display mid-session.

## Screen power (standby) - solved

Detecting the wearer is only half of it: the panel is a plain DisplayPort link and
stays lit until the headset is told otherwise, so a separate command is needed.

- `pi_server`'s `turnOffScreen` is named after its log line and actually sends an
  **ioctl (type `0x1C`)** whose `data1` is the ASCII command **`gotoSleep`**:
  `payload[0]=0x1C`, `payload[1]=9` (length), `payload[9..]="gotoSleep"`, rest
  zero. Sending it as `0x0C` (a setprop) does nothing.
- There is **no wake command** in the runtime: no `gotoWakeup` exists, and
  `powerOffHmd`/`rebootHmd` are unrelated power actions. Re-asserting the video
  mode (`piPcSwicthIoctl video <rate>`) brings the panel back.
- **Ioctls are acknowledged by acting, not by replying.** Waiting for a reply
  makes a command that worked look like a failure: the first probe run printed
  `gotoSleep: failed` while the panels went dark. Use a write-only send.
- **`gotoSleep` blanks the panels and nothing else.** Measured after sending it:
  the 0x31 telemetry stream keeps arriving at the same rate (~4 000 reports in
  6 s, `on-head` byte included), the DisplayPort connector stays `connected`, and
  the Tobii stays enumerated. So the headset is not powered down, and the
  proximity/eye data that the wear latch needs is still there - which is what
  lets the driver blank the panels on standby and still wake them on wear.

Wiring, which needs both interfaces:

| hook | where | action |
|---|---|---|
| `EnterStandby()` | `ITrackedDeviceServerDriver` (device) | send `gotoSleep` |
| `LeaveStandby()` | `IServerTrackedDeviceProvider` (provider) | re-assert video mode |

There is **no device-level `LeaveStandby`** - only the provider has it, so the
provider forwards it to the device. SteamVR's power management calls them about
six seconds after proximity goes false, and immediately when it goes true, which
is exactly the observed behaviour.

## What the report types are, checked against the firmware

Reverse-checked rather than inferred, after a motion capture contradicted an earlier reading.

| type | rate | what it carries |
|---|---|---|
| `0x31` | ~670 Hz | quaternion at `0x15`, gyro at `0x3D`, position/gravity at `0x09` (repeated at `0x25`), velocity at `0x31`, wear flag at `0x6E`, timestamps at `0x01` and `0x72` |
| `0x72` / `0x52` | ~295 Hz | same family; a unit-length vector at `0x15` and three floats at `0x09`. The two type bytes differ by exactly `0x20`, which is a flag bit, not a different message |
| `0x42` | ~40 Hz | infrequent status, same family as above |
| `0x1B` / `0x2B` | on demand | IPD read reply / IPD write |
| `0x1C` | on demand | ioctl (panel, VST, sleep, video) |
| `0x0E` | on demand | text channel used for `vstEnable` and calibration queries |
| `0x3B` | on demand | property query, same framing as the command frames |

Two things worth recording because they were got wrong first:

**`0x72` is not camera-related.** It appeared during a capture taken while the camera was
streaming, which suggested it might be VST status; a second capture with the camera idle
showed it at ~294 Hz regardless.

**No report carries an accelerometer.** Established by moving the headset at up to 222 deg/s
with translations interleaved: `0x09` in `0x31` stayed flat at 0.157-0.329, and `0x72 @0x15`
stayed between 0.998 and 1.000. Neither responds to motion. Rotating either by the device
attitude gives a roughly world-fixed vector, so they are gravity directions, not
accelerations.

### Where the packets are built - not in the binaries we hold

The producer is not in any image we have examined:

- `/system/bin/qvrservice` is a 16 KB launcher stub.
- `/vendor/lib64/libpvr.so` is a 15 KB stub.
- `qvrservice_ring_buffer_desc_t` in `libpxrcore`'s DWARF is only
  `{fd, size, index_offset, ring_offset, element_size}` - the ring carries
  `qvrservice_head_tracking_data_t`, not HID packets.
- No structure anywhere in `libpxrcore`'s DWARF (1833 scanned) has members at both `0x15` and
  `0x3D`, which rules out a packet struct being described there.
- `libpictrlsvr` has none of the field offsets, so it must be forwarding an opaque buffer.

The remaining candidates are a vendor library not yet extracted, or the HID HAL
(`pi_usb_hid.default.so`) being fed a buffer built elsewhere. Finding it needs either a wider
extraction of the vendor partition or a live check of which process holds `/dev/hidg0`, which
requires ADB.

## The producer is libqvrservice.so

Found via ADB, which corrected an earlier claim in this file that `qvrservice` does not run
in PC mode. It does: pid 1080, alongside `pictrlsvr`, `pimax_controller_tracking` and
`pimax_pc_switch`.

`/system/bin/qvrservice` is a 16 KB launcher that loads **`/system/lib/libqvrservice.so`**
(1.5 MB), and that library is the HID producer:

- opens **`/dev/hidg0`, `/dev/hidg3` and `/dev/hidg4`** - several nodes, so different packet
  classes can travel on different ones;
- mentions `/dev/hidg0` by name, along with `Cannot close mHidFd`, `Add one hid node: %s`,
  `Openning hid node %s` and `Opened hid node number: %d is less than required %d`;
- configures the inertial sensors itself through Android's sensor service:
  `ConfigDirectReportStart`, `Accel sensor found`, `configDirectReport start failed for accel`
  and `gyro`, and `SetExternalSensorDataFormat() accel_num=%d accel_denom=%d gyro_num=%d
  gyro_denom=%d`;
- carries `QVRServiceDspWrapper::StartHostIMUPose` / `StopHostIMUPose`, and a data-capture
  writer per sensor sample.

### Named packet types

The library carries these as strings, which is the closest thing to a packet enum we have:

```
CMD_USB_PACKET_IMU          CMD_REMOTE_PACKET_FRAME_POSE
CMD_USB_PACKET_POSE         CMD_REMOTE_PACKET_TIME_SYNC
CMD_USB_PACKET_EYE_POSE     CMD_USB_PACKET_DL_PREDICTION
```

**So an IMU packet exists.** That matters: it is the first evidence that acceleration may reach
the host somewhere, which is in tension with the motion capture showing no accelerometer in
`0x31` or `0x72`. Either the IMU packet travels on one of the other HID nodes, or it is only
produced in AIO mode, or `0x31`/`0x72` are not the packets this enum describes.

The numeric IDs are not yet recovered. Symbol recovery was possible through the compressed
symbol table in `.gnu_debugdata` (2062 dynamic symbols, plus local symbols after
`xz -dc`), which gives names such as
`QVRSocketGadget::SendPacketByHid<QVRUSBBufPkt_t>` - the outgoing path, useful for command
packets but not for this question.

**Next step, bounded:** disassemble the IMU path (`StartHostIMUPose` and the sensor callback
that feeds it) to recover the type byte and field offsets. That answers whether acceleration is
packed for the host, and on which node.

## How the HID interface is handled, from the firmware

`/system/lib/libqvrservice.so` is the HID producer, running as `qvrservice` (pid 1080) in PC
mode too. From its own symbols:

**Output.** `QVRSocketGadget::SendPacketByHid<QVRUSBBufPkt_t>` and `SendPacketByBulk`, reached
through `QVRServiceHostUSBConnection::SendPacketInternal<T>` / `SendPacketTemplate<T>`, with
`T` one of `QVRUSBBufPkt_t`, `QVRUSBPosePkt_t`, `QVRUSBSocketPkt_t`. The buffer variant
dispatches on the payload itself - byte 1 equal `0x46` and byte 8 equal `0x9f` selects a
272-byte packet, otherwise 1008 bytes.

**Input.** `QVRConnection::ReadDataPacket` and `QVRConnection::HandleDataPacket(QVRSocketPkt_t&)`,
so the command channel is a symmetric packet protocol, not a bare byte stream.

**Nodes.** The library opens `/dev/hidg0`, `/dev/hidg3` and `/dev/hidg4` and logs
`Add one hid node: %s`, `Opened hid node number: %d is less than required %d`. On this unit the
PC gadget exposes exactly one HID function (`hid.0`) and only `/dev/hidg0` exists, so in PC
mode everything shares that one node.

### Where the accelerometer actually comes from, and it does run in PC mode

Logcat settles this, and corrects an assumption worth recording:

```
00:30:54 QvrAccelerometerDataSource leave standby
00:30:54 QvrAccelerometerDataSource vr mode ready
00:35:58 QvrAccelerometerDataSource exit imu loop ... m_standBy: 1
00:35:58 QvrAccelerometerDataSource enter standby, waiting...
```

`QvrAccelerometerDataSource` belongs to the Pimax VR service (pid 2858), and it runs whenever
VR mode is ready - which includes PC mode, since those windows coincide with SteamVR sessions.
It feeds QVR through the external-sensor API (`SetExternalSensorDataFormat() accel_num=...
accel_denom=...`, `external_sensor_data_ready_notification`).

The DSP route is a dead end by inspection: `nop_qvr_dsp_wrapper_start_imu_pose` is literally a
nop in this build, so `StartHostIMUPose` does nothing.

So acceleration is delivered to QVR in PC mode. What is not yet established is where QVR puts
it. The telemetry shows no acceleration: `0x31`'s acceleration field is zero, and `0x72` does
not parse as floats at 4-byte offsets at all (values in the 1e30 range, so it is not a float
array). Decoding `0x72`'s real layout, from the encoder in `libqvrservice`, is the open item.

### 0x72 is not the IMU packet, and there is a dedicated IMU path

Tested rather than assumed, three ways:

- **As floats**: values at 4-byte offsets reach 1e30, so the payload is not a float array.
- **As int16**: scanning every odd offset for a value that grows with motion found nothing;
  the best ratio between moving and stationary variance was 1.9, with stationary variance
  itself around 2 counts.
- **Differentially**: captured with the accelerometer source running (`vr mode ready`) and
  again in standby, then compared every byte. No field appears or disappears between the two.

That last result is the important one: the accelerometer source running or not makes no
difference to the packet contents, so the acceleration is not travelling in `0x31` or in the
`0x42`/`0x52`/`0x72` family at all.

What the firmware does have is a **dedicated transfer path**:

```
QVRServiceGadgetUSBConnection::VRIMUTransferToHost(void*)
QVRServiceGadgetUSBConnection::VRPoseTransferToHost(void*)
QVRServiceHostUSBConnection::IMUReceiver(void*)
CMD_USB_PACKET_IMU
VRIMUTransferToHost Thread Created
Error starting VRIMUTransferToHost thread: %s
```

So the IMU does reach the host over HID, through a thread of its own, separately from the
telemetry we have been decoding. The open question is what enables it: either it runs and we
have not identified its packet, or it is enabled by a host request that this driver never sends.

The next step follows directly: disassemble `QVRConnection::HandleDataPacket(QVRSocketPkt_t&)`,
which is the inbound command dispatcher, and enumerate the command types it accepts. If one of
them starts IMU transfer, that is the missing handshake.

### QVR is Qualcomm's stack, and PC-mode HID is Pimax's own

Worth separating, because it changes what each finding means. `libqvrservice.so` is the
Qualcomm VR service that ships with the XR2, not Pimax's code. Its USB classes are:

| class | role | methods |
|---|---|---|
| `QVRServiceGadgetUSBConnection` | headset side | `ReceiveDataPackets`, `HandleDataPacket`, `SendPacket<QVRUSBPosePkt_t>`, `SendPacket<QVRUSBBufPkt_t>`, `VRIMUTransferToHost`, `VRPoseTransferToHost` |
| `QVRServiceHostUSBConnection` | host side | `IMUReceiver`, `PoseReceiver`, `EyePoseReceiver`, `SendPacket`, `SendReceivePacket` |

So QVR does have a complete IMU-to-host path with its own packet type. But **none of the Windows
runtime binaries contain a single QVR symbol** - no `QVRUSB`, no `IMUReceiver`, no `QVRService`.
Pimax's PC stack does not speak Qualcomm's protocol: it uses the `0x31`/`0x1C`/`0x3B` protocol
documented in this file, produced by Pimax's own code.

That resolves the apparent contradiction. QVR's IMU transfer belongs to the Qualcomm path used
by the AIO runtime; the packets the PC receives are Pimax's, and the acceleration field inside
them is zero in PC mode because Pimax's builder leaves it zero. The two are different systems
with different packet sets, which is also why the report types do not line up with QVR's.

The client-facing dispatcher in `QVRConnection::HandleDataPacket` accepts
`0x10, 0x11, 0x13, 0x19, 0x1B, 0x1D, 0x30, 0x31, 0x40, 0x41, 0x45` - a number space that has
nothing to do with either the PC HID protocol or the report types, confirming three separate
protocols in play.

**The remaining question is now unambiguous:** which binary builds `0x31` in PC mode. It is not
QVR, not `pictrlsvr` (no field offsets), not `libpvr.so` (15 KB stub) and not
`qvrservice` (16 KB launcher). Candidates left: the `com.pimax.vrservice` app's native
libraries, or a vendor library not yet extracted.

### Which process supplies which fields, by stopping it

Decisive rather than inferential: `com.pimax.vrservice` was force-stopped with
`am force-stop`, a capture taken, and the two compared field by field. The service was then
restarted through its own `com.pimax.vr.RESTART_PVR` broadcast (its `BootReceiver` handles
`BOOT_COMPLETED` and the two restart actions).

**With the service stopped, the blocks at `0x49`, `0x55` and `0x61` froze completely** - their
standard deviation fell to exactly 0.000, meaning the values stopped being updated and simply
repeated. `0x31` itself kept flowing at full rate, and the gravity direction at `0x09` stayed
unchanged. `0x42` stopped appearing entirely.

So those three blocks are the work of Pimax's own VR service, not QVR:

| field | supplied by |
|---|---|
| `0x31` orientation, gyro, `0x09` | QVR (continues with the service stopped) |
| `0x49`, `0x55`, `0x61` | **Pimax VR service** (froze when stopped) |
| `0x42` | Pimax VR service (disappeared) |
| acceleration field at `0x31`/`0x35`/`0x39` | **always zero, service running or not** |

That last row matters: the acceleration field stays zero with the service running, so Pimax's
telemetry does not carry acceleration in `0x31` even when its accelerometer data source is
active. `QvrAccelerometerDataSource` in `libmain.so` feeds acceleration *into* QVR for the AIO
renderer; it is not republished to the host.

The remaining candidate is the chain `0x49`/`0x55`/`0x61`, which are the only fields whose
content depends on Pimax's service. Characterising those three against known motion is the next
step, and it is bounded: we have a capture with rotations up to 222 deg/s plus translations, and
already know they cross-correlate with each other while showing no correlation with gyro rate
(r < 0.11 for every component).

### What `0x49`, `0x55` and `0x61` are

Traced to their shape, with the capture that contains rotations up to 222 deg/s and translations:

| block | range seen | character |
|---|---|---|
| `0x49` | -44.6 to +9.5 | small, slow, wanders - position-like |
| `0x55` | -450 to +88 | larger, follows the derivative of `0x49` - velocity-like |
| `0x61` | -18187 to +13772 | very large, spiky - acceleration-like |

Quantitatively they form a derivative chain: `d(0x55)/dt` against `0x61` correlates at
r = 0.92 on all three axes, and `d(0x49)/dt` against `0x55` at r = 0.32-0.38, the lower figure
being what numerical differentiation of a noisy small signal gives.

They also match QVR's own structure. `qvrservice_head_tracking_data_t` carries four coefficient
triples:

```
+ 48 prediction_coff_s     + 64 prediction_coff_b
+ 80 prediction_coff_bdt   + 96 prediction_coff_bdt2
```

which is a Taylor expansion of the pose for timewarp, not a sensor reading.

**They are not a usable accelerometer.** With the headset still - gyro at 0.02-0.08 rad/s -
`0x61` still swings between -7855 and +3456. An accelerometer at rest reads a constant; this
is prediction residual noise. Their means are near zero (0.01, 0.11, 13.4) but the spread is
three orders of magnitude larger, so whatever they measure is dominated by noise.

That closes the question for practical purposes: Pimax's service does feed QVR an accelerometer
(`QvrAccelerometerDataSource`), and QVR republishes only derived prediction coefficients, which
are too noisy to be used as a raw signal.

### Controlled translation test: `0x49`/`0x55` carry no position

A 60 s capture with the headset translating deliberately and with no rotation asked of the
wearer: still 10 s, right 20 cm, back, left 20 cm, back, crouch 20 cm, up, lean forward 20 cm,
upright, still 10 s.

At rest `0x49` reads 0.00 on every axis. Through the whole lateral and vertical translation
sequence it stays within +-1.0, and what movement it does show tracks the wearer's head yaw
(gyro 0.44-0.64 rad/s at those moments), not the translation. A 200 mm slide would have moved a
position field by 200 in millimetres or 0.2 in metres; neither happened.

So those blocks are not the headset's translation. Combined with the earlier finding that
`pimax_xr_tracking` does not run in PC mode, the conclusion stands: **the telemetry carries no
position.**

### Correcting an error: `0x61` is uninitialised, not noisy

An earlier reading called `0x61` "prediction residual noise" on the grounds that its spread was
three orders of magnitude above its mean. The spread was real; the explanation was wrong. Lag-1
autocorrelation in a still capture:

| field | ac1 |
|---|---|
| quaternion | **+0.974** |
| gyro | **+0.959** |
| `0x49` | **+0.749** |
| `0x55` | **+0.744** |
| `0x61` | **+0.0005** |

A physical quantity is smooth at 670 Hz; `0x61` has no frame-to-frame structure at all. It is
uninitialised memory being copied into the packet, not a measurement.

## Controller reports (verified on hardware)

The headset tracks the controllers itself and relays the result over the same HID
interface - there is no second USB device. Evidence: `hidraw` exposes exactly one
Pimax node, the HID report descriptor declares one 1024-byte input report with no
report IDs, and the device's own Android log shows the work being done there:

```
pi_tracking: controller image: 30.0 FPS
pi_tracking: controller imu:   993.9 FPS
PimaxApi: RightControllerHid:  274.6 FPS
```

`libcontroller_tracking.pi.so` writes to `/dev/controller_report_dev0/1`, one node
per controller, which matches the two streams below.

### Which stream is which

Two controller streams run in parallel at ~338 Hz, one per controller, frame
`[type][u64 timestamp][7 floats][status bytes]`:

| type | role |
|---|---|
| `0x72`, `0x52` | left controller (bit `0x20` of the type toggles, meaning unknown) |
| `0x73`, `0x53` | right controller |

Tested by moving one controller and diffing: while the right controller was waved
through full rotations its stream showed quaternion range 1.89 and position range
0.15 m, while the other stayed at 0.04 and 0.005 - that one is the controller with
a flat battery.

### Payload

| offset | field |
|---|---|
| 1 | device timestamp, u64 ns |
| 5 | upper dword of the same timestamp, not a length (see [CONTROLLERS.md](CONTROLLERS.md)) |
| 9 | position x, y, z (f32, metres) |
| 21 | orientation x, y, z, w (f32, unit quaternion) |
| 0x25, 0x2B, 0x31 | three vectors, 3 x f16 each - **IEEE half floats**, not integers; see [CONTROLLERS.md](CONTROLLERS.md) |
| 0x37, 0x38 | joystick X and Y, signed 8-bit, 0 = centre, + = right / + = up |
| 0x39, 0x3A | trigger and grip travel, analog (measured ramps 0 -> 0x5A -> 0xFF) |
| 0x3B | button bits: `0x01` A/X, `0x02` B/Y, `0x04` menu, `0x08` joystick click, `0x40` Pimax "pi" |
| 0x3C | touch bits: `0x01` A/X, `0x02` B/Y, `0x08` joystick, `0x10` trigger, `0x20` grip, `0x40` Pimax "pi" |
| 0x3D | battery percent (100 while charged) |
| 0x3E | grip force, i32, low 16 bits (full scale ~32768) |
| 0x42 | a fourth 3 x f16 vector |

The old "`37..56` denormal garbage, not data" row was the three half-float vectors above, read as
`f32`: pairs of half-float bit patterns make tiny denormals, which is why they looked like noise.

Bit meanings were established by pressing one control at a time with the controller
lying still, then matching the byte transitions to the stated sequence, and the touch
and joystick fields by holding one control at a time and diffing a whole-payload dump
against a hands-off baseline. The joystick sits at 0x37/0x38 (signed, 0 = centre) and
the trigger and grip travel do ramp continuously; an earlier note claiming they only
read 0 or 255 was wrong, and the error was in the capture, not the protocol.

Menu has **no** touch bit anywhere in the payload: a five-second touch of the button
changed no byte of the 1024 received, so nothing is published for it.

Cross-check: `pi_server.exe`'s `ProxyVRDriverInput` table maps SteamVR input paths
to a state word with system `0x01`, menu `0x02`, trigger `0x04`, grip `0x08`,
trackpad `0x10`, thumbstick/joystick `0x20`, A/X `0x40`, B/Y `0x80`. The device bit
order differs from the host's, so the host remaps rather than passing bits through.

### Pose handling policy: the device's pose is the truth

With `tracking.passThroughDevicePose` (the default), the driver publishes the headset's own map
position (`0x09`), quaternion (`0x15`), linear velocity (`0x31`) and angular velocity (`0x3D`).
Nothing is recentred, lifted by eye height, anchored, or integrated on that path. The device runs
its own SLAM and converts its own pose before sending it, so any transform applied on the host
would be a second opinion about data that is already complete.

One field is still set by the host: `qWorldFromDriverRotation` describes the **device's frame** to
SteamVR and is not identity. The shipped `tracking.deviceUpAxis = "X"` maps the device's X-up onto
SteamVR's Y-up (+90° about Z). This is the API's designated field for a frame declaration; it does
not alter the pose data. `"Z"` and `"Y"` remain available for other units.

When `0x09` is not a position - VST on, where it carries a gravity direction, or SLAM not running,
where it is a slow internal estimate - the driver falls back to integrating the `0x31` velocity with
`tracking.deviceVelocityDeadband` and the optional `deviceVelocityLeakPerSecond`. `pimax-probe state`
and the `device tracking:` log lines say which source is in use.

Controllers are relayed in the headset's native Z-up frame. `controller.useImuToDevice` (default
**true**) applies the factory per-hand mount from `imuToDeviceLeft`/`imuToDeviceRight`, which is the
same conversion the Windows side loads from `controller_params.json`; without it the two hands are
mirrored inconsistently. The result is then published in the same frame as the headset, under the
same `qWorldFromDriverRotation`. The old `controller.frameConvert` key is gone.

Remaining non-pass-through items, and why they are not transforms of the incoming data:

- `qDriverFromHeadRotation` / `vecDriverFromHeadTranslation` on the controllers - the render
  model's `tip` offset (where the mesh sits in the hand), a rendering detail.
- Controller `vecVelocity` / `vecAngularVelocity` - the packet carries none, so they are
  differentiated from consecutive poses, with the discontinuity guards SteamVR requires.

### The device's up axis is X, declared through `qWorldFromDriverRotation`

Measured with the headset and both controllers resting on one desk, and confirmed by the controller
body axes: the headset's `+Y` reads `(-0.017, 1.000, 0.012)`, vertical. The headset's stream is
converted by `M` to **X-up**; the controllers are native **Z-up** (see "The frame asymmetry").

OpenVR requires driver space to be Y-up, so `tracking.deviceUpAxis = "X"` publishes a
`qWorldFromDriverRotation` of +90° about Z, mapping the converted frame's X onto Y. Height then reads
in Y and all three devices sit on one plane:

| device | x | y | z |
|---|---|---|---|
| headset | -0.421 | **0.013** | 0.092 |
| left | -0.916 | **0.017** | -0.007 |
| right | -0.630 | **-0.006** | 0.031 |

All within 2 cm in Y. The universe origin is the map's origin (desk level here), so putting the floor
at 0 is SteamVR's room-setup/recentre job, not the driver's.

An earlier Z-up conclusion came from treating three coplanar points as enough to find a normal and
mixing the two frames in one comparison; that was wrong, and the controller body axes settle it.

## The frame asymmetry, stated exactly

The headset and the controllers are reported in **different frames**, and this is the whole reason
the two could never be reconciled by adjusting one shared transform.

- The SLAM is VINS-derived (`pimax::totem`, `ImuInitial::RefineGravity`, `GravityParameterBlock`),
  so its world is gravity-aligned with Z up. Confirmed from the controllers, which are *not*
  converted: a controller at rest reports its body `+Z` along world `+Z` (0.845 of unit length), and
  its body `+Y` along world `-Y`.
- `PoseConvertCoordinate` then applies `M: (x,y,z) -> (z,-x,-y)` to the **headset** pose only.
  Under `M`, native `+Z` (up) becomes `+X`, so the headset's sent pose is **X-up**.

So:

| stream | frame | up axis |
|---|---|---|
| headset `0x31` pose | converted by `M` | **+X** |
| controller `0x72`/`0x73` pose | native | **+Z** |

The controllers are rotated by `M` (`controller.useImuToDevice` applies the per-hand mount as part of
that), and both then share the single X-up -> Y-up `qWorldFromDriverRotation`.
