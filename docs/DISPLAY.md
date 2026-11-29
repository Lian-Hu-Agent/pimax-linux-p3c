# Display geometry and lens model

## The NVIDIA patch this depends on

**Without this patch the display does not work on RTX 40 cards, and nothing in this driver can compensate
for it.** Both eyes show the left eye's image.

The cause is in the NVIDIA open kernel module, not in the headset or in this driver. On Ada cards, wide HMD
resolutions use NVIDIA's **2Heads1OR** merged-head mode: one API head whose frame is split horizontally
across two hardware heads. Stock `nvSetViewPortsEvo()` in `src/nvidia-modeset/src/nvkms-evo.c` sets the
viewport origin to `x = 0` for *every* merged head, so the second head re-scans the left half. It is
tracked upstream as **NVIDIA PR #1262**.

### Where the patch came from

It is not ours. Both the diagnosis and the fix were done by the
**[omarchyvr](https://github.com/laughtt/omarchyvr) project**, which hit the identical symptom on the Pimax
Dream Air and published the patches under `patches/nvidia/`. The copies in
[`nvidia-patches/615.78.08/`](../nvidia-patches/) are ported to driver 615.78.08; the viewport change is
byte-identical to their hardware-tested 610.57.04 version, with line offsets differing only. Credit for the
reverse engineering belongs there, and the same project ships an idempotent re-apply script with pacman
hooks, of which `nvidia-patches/nvidia-patch-reapply.sh` is a copy.

### What has to be applied

Three patches, in this order:

| patch | effect |
|---|---|
| `nvidia-2h1or-viewport.patch` | **the fix** — per-head viewport x offset under 2Heads1OR |
| `nvidia-2h1or-flip-fix.patch` | merged-head flip sync, idle and lease-revoke fixes; prevents stuck frames and `vkQueueWaitIdle` hangs |
| `nvidia-evo-makeroom-bounded-wait.patch` | bounded wait in the EVO make-room path, so the display engine cannot hang |

They must be applied to `nvidia-open-dkms`, not to the prebuilt module, and **re-applied after every driver
update** until NVIDIA merges PR #1262. Exact commands are in
[`nvidia-patches/README.md`](../nvidia-patches/README.md).

### How to tell whether it is applied

The compositor reports the mode and the driver accepts it either way — the symptom is only visible: a
stereo scene shows the same half in both eyes, and the horizon is intact, which distinguishes it from a
transform or geometry error. `warp_compare` and `probe_distort` are unaffected; this is below the driver.

## Display server support

**Only KWin on Wayland has been built against and tested.** That is the environment this was developed on,
start to finish, and it is the one that is known to work: KWin takes the headset as a DRM lease
(`wp_drm_lease_device_v1`) and drives the panel that way.

Nothing else has been tried. X11 has never been run with this driver, XWayland is not a candidate (it
cannot hold a DRM lease), and other Wayland compositors — GNOME/Mutter, Sway/wlroots, Hyprland — are
untested. They may work, may present the image wrongly, or may fail to lease the output at all. Treat any
of them as unsupported until someone reports otherwise, and report the compositor and its version with the
symptom.

The driver itself implements `IVRDisplayComponent_003` only and does not care which compositor is running;
what differs between them is whether and how the output gets leased and scanned out, which is where an
unsupported compositor will fail first.

## Direct mode, and the 300 ms the compositor waits

SteamVR takes the panel **directly**, through a Wayland DRM lease (`wp_drm_lease_device_v1` →
`WaylandHMDLeaseDevice::LeaseDevice_DrmFD`), then creates a direct-mode Vulkan surface. It gives up if that
surface cannot be created, and it does not retry:

```
CHmdWindowSDL: Failed to create direct mode surface
CHmdWindowSDL: VR requires direct mode.
```

From the outside that is the SteamVR status alert **"Failed to connect to headset display (496)"**, which
persists until SteamVR is restarted. The trigger is that **the DisplayPort link is not `connected` yet when the
compositor asks**, which is roughly 300 ms after the driver loads. Measured once, on a cold headset:

```
16:29:19.389  driver loads; connector status is not "connected"
16:29:19.40   vrstartup starts vrcompositor                       (10 ms after the driver)
16:29:19.647  CHmdWindowSDL: Failed to create direct mode surface  (lease request refused)
16:29:20.537  connector status "connected"                         (1.1 s too late)
```

The link only comes up after the driver's own handshake, panel wake and video-control send - about 1.1 s when
the headset has been idle long enough to let the link drop. Nothing in SteamVR retries, so a start that loses
this race is dead until it is restarted.

**The driver now waits for the link before it lets SteamVR announce the headset.** `HeadsetDevice::Activate`
polls the connector for up to 4 s (aborting after 0.5 s if the headset is not even on the bus) and logs
`display: activation waited N.NN s for the link`. Waiting inside the monitor thread instead - which is where
`displayLink.waitForLink` used to be applied - is too late: the compositor has already asked by then. A warm
start measures 0.00 s, so the common case pays nothing.

Two further changes, from the same investigation, that are still correct:

- **Wake on connect**, immediately after the HID handshake, before waiting for the DisplayPort link.
  Previously the wake was sent about 1.4 s after load, which is outside the compositor's patience.
- **Leave the panel awake when SteamVR exits.** A session that ended with the headset on the desk used to
  leave the next one with a panel that had to be woken first. It is now woken again on the way out.

  The complement is that a *reconnect* honours SteamVR's standby: a link that comes back while the headset
  is asleep leaves the panel dark (`panel kept asleep at connect (SteamVR is in standby)`) instead of
  waking it, and that is also the retry for a `gotoSleep` that missed its window because the HID link
  happened to be down at that instant. Waking stays where it belongs - the wear transition.

  HID housekeeping used to reopen the node every 30 s whenever no controllers were paired (the relay's
  "stall" counter is zero because nothing was ever sent), and each reopen tore the connection, the
  display link and the tracker's USB mux down with it - which is how a standby screen-off command came to
  fail with `not sent/failed`. The reopen is now one attempt per observed controller activity, not a timer.

`enabled=disabled` / `dpms=Off` on the connector in the desktop's display configuration is **normal and not
a fault**: the panel is leased, not driven as a desktop monitor. Do not "fix" it by enabling the output in
KDE - that makes the desktop try to use the headset as a screen.

The driver used to read that `dpms` file as the truth about the panel and warn "panel still dark after 30 s - the
headset did not wake from the video command" whenever it read `Off`. With a lease it always reads `Off`, so the
warning fired on every healthy session and taught the reader to ignore it. It is now an observation, stating the
ambiguity, and the failure it used to claim - SteamVR's "Failed to connect to headset display" - announces
itself. When it does, restart with the panel lit: the compositor gives up on a dark panel within about 300 ms of
driver load and does not retry, and `pimax-probe screen wake` asks the device for it back.

## Panel

The Crystal OG presents as an ordinary DisplayPort monitor. Linux sees one
5760×2880 mode at 119.98 Hz. Each eye owns a 2880×2880 square of that framebuffer.
The panels are mounted rotated, hence `display.rotation = 1` (90° quarter turns);
the viewport code swaps width and height for rotations 1 and 3.

There is no DisplayID tiled-display block and no per-tile rotation in the EDID.
Nothing above the driver compensates for how the panels are mounted, which is why
the driver must.

### The three display properties the driver can change

| key | default | effect |
|---|---|---|
| `display.realDisplay` | `true` | `IsDisplayRealDisplay()`: the panel is a real display. `false` tells SteamVR it is a fictional/extended display, which makes it render through its windowed path instead of DRM direct mode. |
| `display.directMode` | `false` | Legacy switch in the same answer: `realDisplay && !directMode` is what is reported. `true` forces the fictional path even while `realDisplay` is true. |
| `display.displayOnDesktop` | `true` | `IsDisplayOnDesktop()`: whether the panel may appear as a desktop monitor. The shipped EDID work makes it a leased headset output, so this is a declaration, not a guarantee that the compositor will not briefly mirror it. |

With the shipped values SteamVR sees a real display that is not in direct mode, which is the combination
that lets it take a DRM lease and present to the panel directly.

## Viewports

For rotation 1/3:

```
window   0,0  5760 x 2880
left     0,0  2880 x 2880
right 2880,0  2880 x 2880
```

The window origin comes from `display.windowX/windowY` (default 0,0). On Windows
the reference driver queries `EnumDisplayMonitors`; on Linux the display server
owns placement, so the driver reports the configured origin and lets the
compositor place the output. If the headset is not the only monitor, set the
origin to match the desktop layout if you see a doubled or offset image.

## Projection

`GetProjectionRaw` returns the tangents of the half-angles from the measured lens
curve, clamped to `maxFovX/maxFovY`. On the shipped profile the result is
symmetric, and `pimax-probe display` prints the numbers to check after any edit:

```
horizontal  92.136° total (46.07° each side), tan 1.038
vertical    92.136° total (46.07° up, 46.07° down), offsetY 0
fovZoom     1.0
```

The 7.04 % vertical optical-centre offset in Pimax's polynomial is real, but the
shipped profile does not use it: it was tried, found to warp under pitch, and the
symmetric fit with `offsetY = 0` is what ships. See "FOV and the optical centre".

`GetEyeToHeadTransform` carries ±IPD/2 and ±`eyeRotationDeg` about Y. SteamVR on
Linux synthesises the eye transform from `Prop_UserIpdMeters_Float` and ignores
driver-supplied rotation, which was measured in earlier work. The canting is
therefore also folded into the projection direction; it cannot be expressed by
`SetDisplayEyeToHead` alone on this compositor.

## Lens distortion model

The model is radial:

- a monotone curve from viewing angle in degrees to normalised display radius in
  percent (green channel),
- two small percentage curves for red/blue chromatic aberration,
- a vertical optical-centre offset (`offsetY`, percent),
- a horizontal offset (`offsetX`), zero on the Crystal OG.

Initialisation:

1. Convert the control points to the profile frame.
2. Find the maximum FOV that keeps every colour channel inside the panel
   (`min` over red/green/blue inverses), then clamp to `maxFovX/maxFovY`.
3. Build radial maps over output radius 0…141.4% (the diagonal). Each map entry is
   the input tangent radius to sample for that output radius.
4. Compute the 1:1 input resolution: the steepest local magnification in tangent
   space multiplied by the used output resolution.

`ComputeDistortion(eye, u, v)` converts the eye-viewport UV to the profile
square, applies the panel rotation, samples the per-channel radial map, then
normalises by the projection tangents. `ComputeInverseDistortion` is the exact
inverse and is used by the compositor for hidden-area and mesh checks.

The radial maps are stored at 2048 entries. The self-test measures a
distortion/undistortion round-trip error of **7.5e-8** over a 9×9 grid, both eyes,
all three channels — about 0.0002 pixels at 2880 wide.

### Where the numbers come from

The Crystal OG point table in `config/pimax.json` is a fit to a capture of the
distortion mesh rendered by Pimax's own compositor, published in the earlier
reverse-engineering notes. It is measurement data, not code. The profile follows
that capture within 0.1°. Chromatic aberration values come from the same family
of measurements.

You can replace the table with your own capture without rebuilding: the driver
loads `distortion.points`, `pointsRed`, `pointsBlue` from JSON.

## Recommended render target

The driver reports the 1:1 sampling resolution, rescaled so the total pixel count
equals the panel's (2880²). For the shipped symmetric profile that is
**2880×2880** per eye, which the compositor resamples into the same 2880×2880
viewport through the distortion mesh. `pimax-probe display` prints the report; it
changes when the FOV or the curve changes. Set `display.renderScale` to trade
sharpness for performance (0.8 ≈ 20% fewer pixels per axis).

## What does not work on this compositor (measured previously)

These are recorded so they are not attempted again:

- **Per-eye distortion meshes are shared.** Returning different values per eye
  has no effect; the warp applied to both lenses follows eye 0.
- **Per-eye projection rotation is ignored.** Differing `GetProjectionRaw`
  values reach SteamVR but do not rotate the image.
- **`SetDisplayEyeToHead` rotation is synthesised away.** SteamVR rebuilds the eye
  transform from IPD.
- **D3D11 shader replacement does not apply.** SteamVR/Linux composites through
  Vulkan; the Windows shader-patch path is irrelevant.

Consequence: a per-eye panel rotation fix has to live in the compositor's
presentation pass (a Vulkan shader or compositor hook), not in the driver. The
data path added here (per-eye viewport + projection + distortion) is still the
right foundation and is correct for the symmetric Crystal OG layout.

## Chromatic aberration

The lens disperses: blue focuses at a different radius than red, so a white edge
shows colour fringes unless each channel is sampled at its own radius. Pimax
models this as a per-channel radius remap (`DistortionChroma`, wrapped around its
own equation object), which is why OpenVR's `DistortionCoordinates_t` carries
three UV pairs instead of one.

`pimax-linux` implements the same thing: `pointsRed` and `pointsBlue` are percent
curves applied to the green radius before the per-channel maps are built, and
`ComputeDistortion` returns three genuinely different UVs. Measured with the
shipped defaults, on the 2880-wide eye, along +x:

| radius | red vs green | blue vs green |
|---|---|---|
| 0.5 | −3.8 px | +5.4 px |
| 0.8 | −10.5 px | +15.0 px |
| 1.0 | −26.6 px | +39.4 px |

So the correction is active and substantial (~66 px of separation at the edge).

### Tuning it

```json
"distortion": {
  "pointsRed":  [[0.0, 0.50], [50.0, 0.80]],
  "pointsBlue": [[0.0, -0.70], [50.0, -1.10]],
  "chromaScale": 1.0
}
```

`chromaScale` multiplies both percentage curves:

- `1.0` — use the curves verbatim (default),
- `0.0` — disable chroma correction, all three channels sample identical UVs,
- `-1.0` — invert the correction (symmetrical: +28.6 px / −36.4 px at the edge),
- anything in between scales the strength.

The **sign cannot be derived from geometry** — it depends on the lens dispersion,
and the inherited default percentages were never verified against this unit.
Judge it by eye: put a high-contrast white-on-black horizontal/vertical edge near
the outer third of the view and look for red or blue fringing. Fringing with red
outside means the red curve needs to be more negative; if it is already negative,
scale it up. If both colours fringe the same way, invert the sign.

### Mesh resolution

`display.distortionMeshResolution` publishes `Prop_DistortionMeshResolution_Int32`
(128 by default) so the compositor samples `ComputeDistortion` on a fine grid.
Chroma is a smooth field and survives a coarse mesh, but the radial warp does not:
too coarse and the barrel correction shows faceting and edge stretch. Set it to
`0` to leave SteamVR's default in place.

The startup log prints the resulting separation, so a disabled or inverted
correction is visible without looking through the lenses:

```
chroma: edge separation red -26.6 px, blue +39.4 px (chromaScale 1.00, mesh 128)
```

## FOV and the optical centre

Two separate faults produced the same symptom - a fisheye-looking world and a
head-tracked cursor that would not sit where you looked.

**1. The FOV was too wide.** `fovZoom` scales the degree mapping, so increasing
it narrows the FOV consistently for both the projection and the distortion. At
`fovZoom = 1.05` narrowed the horizontal FOV from 92.14 to about 87.8 degrees and
the edge stretch went with it. That was the first correction; it was later
reverted to 1.0 when Pimax's own polynomial was read (see below), so the shipped
value is 1.0. Note `maxFovX`/`maxFovY` are inert here: the resolved FOV is
`min(rawFov, maxFov)`, and raw (92.14) is already below the clamp (92.3), so
tuning the clamp does nothing.

**2. `offsetY` was wrong *and* unsupported.** The inherited value of 7.04 %
splits the vertical FOV into 39.6 degrees up and 48.4 down. But `distort()`
normalised `out.y` by the average vertical half-angle with no centring term,
while it handled the horizontal asymmetry explicitly with
`(outer - inner)/(outer + inner)`. With `outer == inner` horizontally that is
harmless; vertically it made the frustum and the UV mapping disagree by a
fifteenth of the field. Setting `offsetY = 0` straightened it out, and the
head-tracked cursor landed dead centre - which is the practical test for this:
if the cursor sits where you aim, the frustum and the distortion agree about the
optical axis.

`distort()` now carries the matching vertical term
`(up - down)/(up + down)`, derived the same way as the horizontal one, so
`offsetY` can be used safely if a future unit needs it. The default is 0 for the
Crystal OG.

**Validation signal worth remembering:** a head-tracked cursor that is off-centre
means a frustum/normalisation mismatch, not an app bug. It caught what warping
alone did not make obvious.

## What Pimax actually stores for FOV (investigated, no free lunch)

Chased this through the Windows install looking for authoritative angles. Result:
there is no stored FOV to copy — Pimax derives it from the lens model, the same
way we do.

- `Runtime/P3CONFIG.json` maps headset type -> service wiring only (`Ipd`,
  `HidService`, `Ota`, ...). No optics.
- `runtime/profile.json` (per-device, `"Pimax P3B"` section) holds
  `fov_custom_{left,right}_{inner,outer,upper,lower}_percent`, and on this unit
  they are **all 0** - i.e. no custom FOV override. It also holds
  `ipd = 0.06818749756`, which independently matches the value we read (68.1875 mm).
- FOV is a **level index**, `runtime_fov_level` (9 on this unit, configurable via
  `default_fov_level`), plus optional percentage overrides. The level selects a
  preset; the degrees come from the lens model at runtime, not from a table we
  can lift.
- `VRD02-<serial>.bin` is tempting but is a dump of HID report `0x5D` (the same
  bytes appear inside it at offset 0x50), i.e. per-user data, not optics.

**Authoritative numbers we did get from Pimax's own logs:**

```
[PSRV] ipd changed to 68.187500 mm
```

68.1875 = 68 + 3/16, so the encoder reports in **1/16 mm** steps. That justifies
quantising to 0.1 mm: it is finer than the hardware can resolve, and coarse
enough to stop the drift noise.

**Consequence for FOV:** the remaining uncertainty is the lens curve itself, which
is built at runtime from the device's lens type (34) with coefficients that are
not present statically. Since a real Crystal also masks the outer panel edge
(hidden-area geometry we do not currently provide), a slightly narrower FOV than
the raw curve suggests is physically expected. `fovZoom` is the lever for it; the
shipped value is 1.0 because the polynomial's own unit radius already clamps the
edge, and 1.05 was reverted after that model was read.


## The lens model, taken from Pimax's own code

The fitted `points` curve was a reconstruction. `libpxrcore.pi.so` in the AIO system
image — Pimax's own core, shipped with a symbol table and DWARF — contains the
implementation, and it is small enough to read outright:

```
L_DoLensDistortion(float r)      ->  r * (K0 + K1 r + K2 r^2 + ... + K6 r^6)
L_GetLensPolyUnitRadius()        ->  step r from 0 in 0.01 increments until
                                     r * poly(r) >= 1, return that r
L_ClampBarrelMesh(vert, limit)   ->  pull any mesh vertex beyond `limit` back
                                     onto that radius
```

So the mapping is

```
r     = s * u                       s = display radius, 0..1 at the panel edge
u     = 0.71                        the unit radius, where r*poly(r) = 1
t     = r * poly(r)                 sampling radius, 1.0 at the panel edge
theta = atan(t * tan(theta_edge))   theta_edge = 48.00 deg for the P3B frustum
```

with the chromatic polynomials multiplying the same radius per channel (`G` is
exactly 1.0). This is read from the code, not inferred: the polynomial is
`L_DoLensDistortion`, and the normalisation that is missing from the config file is
the quantity `L_GetLensPolyUnitRadius` computes.

`tools/dev/lens_poly_gen.py` turns that into the `distortion` block the driver consumes,
and the shipped configuration is now generated from it:

| | old fitted curve | raw Pimax polynomial | **shipped now** |
|---|---|---|---|
| horizontal FOV | 91.75 deg (87.38 at `fovZoom 1.05`) | 95.13 deg | **92.14 deg, symmetric** |
| vertical FOV | symmetric 45.88 / 45.88 | 43.53 up / 52.17 down | **46.07 up / 46.07 down** |
| `offsetY` | 0.0 | 7.0 (their `gLensOffsetLeftY = 0.07`) | **0.0** |
| `fovZoom` | 1.05 | 1.0 | **1.0** |

The shipped column is what `pimax-probe display` reports for `config/pimax.json`.
The polynomial column is the raw model; the 7 % vertical offset is not shipped
because `distort()` had no matching centring term when it was tried, and the
symmetric fit is what was verified with the head-tracked cursor.

The asymmetry is the notable part: it is not a tuning choice, it falls out of a 7 %
vertical lens offset applied to a radial model. Pimax renders 42.30 up and 52.00
down; derived this way we land at 43.53 and 52.17. The difference exists because
their frustum is not exactly the inverse of their own polynomial, most likely
because the real aperture (24 mm radius against a 28.5 mm half-panel) crops the
vertical a little more than the model does.

The two models agree to within 2 deg over the inner 70 % of the field, which is the
only part the lens actually shows. The corners diverge because the polynomial is
only defined up to the unit radius, and QVR clamps the mesh rather than trusting
the extrapolation.

**This replaced a value that had been tuned by eye, at the maintainer's request:
Pimax's own measurement outranks an opinion.** `fovZoom` therefore goes back to 1.0,
and the edge masking it stood in for is left to the hidden-area mesh, which is not
implemented: the frustum was verified against the panel corners, so there is nothing
for the mask to correct today.

## Lens and FOV tuning knobs

All of these live in `distortion` (and a couple in `display`) of `config/pimax.json`,
which ships with the tuned Crystal OG values. A user copy at
`~/.config/pimax/pimax.json` overrides the shipped file key by key, so local
tweaking needs only the changed keys - see `PIMAX_CONFIG` for a third location.

| key | default | what it does |
|---|---|---|
| `fovZoom` | `1.0` | Scales the whole degree mapping. Larger = narrower FOV. This is the FOV lever: the `maxFov` clamp is inert because the resolved FOV is already below it. At 1.0 the shipped profile resolves to 92.14 deg. |
| `offsetY` | `0.0` | Vertical optical-centre offset, percent of radius. **Was 7.04 and was wrong**; it split the vertical FOV 39.6/48.4 and warped under pitch. Non-zero is now safe because `distort()` centres the vertical axis, but leave it at 0 for this unit. |
| `offsetX` | `0.0` | Horizontal equivalent. Zero on the Crystal OG. |
| `chromaScale` | `1.0` | Multiplier on the red/blue aberration curves. `0` disables, negative inverts. Sign verified by eye: inverting was clearly worse. |
| `points` | see file | Green radial curve, degrees -> percent radius. The distortion itself. |
| `pointsRed` / `pointsBlue` | `{0,0.5},{50,0.8}` / `{0,-0.7},{50,-1.1}` | Per-channel percentages on top of the green curve. |
| `flatFovZoom` | `1.0` | Second scale, applied before `fovZoom`. Untouched so far. |
| `maxFovX` / `maxFovY` | `92.3` / `93.1` | Upper clamp on the resolved FOV. Inactive at the current values - changing these does nothing until the raw FOV exceeds them. |
| `display.distortionMeshResolution` | `128` | `Prop_DistortionMeshResolution_Int32`; how finely the compositor samples `ComputeDistortion`. `0` leaves SteamVR's default. |
| `display.ipdPollMs` | `200` | How often the headset is polled for lens separation. 5 Hz tracks the physical knob in realtime. |

Editing these requires a rebuild for the copy under `build/`, because the CMake
`dist` target assembles the driver directory from `config/`:

```sh
cmake --build build -j$(nproc) && ./scripts/install.sh
```

and a SteamVR restart. The startup log prints the resulting FOV and chroma
separation, so a change is verifiable without putting the headset on:

```
fov: 87.38 x 87.38 deg (outer 43.69, inner 43.69, top 43.69, bottom 43.69)
chroma: edge separation red -24.9 px, blue +37.0 px (chromaScale 1.00, mesh 128)
```

## Losing the display mid-session aborts SteamVR's compositor (accepted)

Unplugging the headset, or resetting it with `pimax-probe reset`, costs the session. The sequence
is reproducible every time and is not driver timing:

```
13:49:07  driver: device disconnected
13:49:11  compositor: first WaitForPresent timeout, vsync gone
13:49:29  driver: reconnected, DisplayPort link ready, video asserted
13:49:36  compositor: watchdog abort
```

SteamVR presents through Vulkan direct-to-display (`CVulkanDirectModeVblankThread`,
`VK_EXT_direct_mode_display`), so its compositor's render thread is blocked in `vkWaitForPresent` on
a display that no longer exists. It aborts on cumulative stuck time about five seconds later, before
a reconnect can matter, and it is not respawned. Windows is unaffected because its compositor
presents to a window rather than directly to the panel.

OpenVR offers no way for a driver to signal this: there is no `VREvent_DisplayLost` and no
`TrackedDeviceDisplayLost`. The pose already reports `deviceIsConnected = false` and
`poseIsValid = false`, and SteamVR receives them but does not act on them in time.

What the driver does regardless, because both are correct on their own terms:

- after a reconnect, waits for the DisplayPort link (`status=connected` on the connector carrying
  the Pimax EDID, manufacturer `0x42D2`) before reporting the HMD present;
- re-asserts the video mode on every connect, since a reconnected headset comes back with its panel
  off and nothing else turns it on.

`displayLink.restartOnLoss` can ask SteamVR to restart when the output goes away. It is off by
default: with no executable it produces a graceful shutdown, and pointing it at SteamVR's own
launcher was ignored in one test. It is not predictable enough to enable silently.

The real fix, if it is ever wanted, is to implement `IVRDriverDirectModeComponent` so the driver owns
presenting and vsync, and can stop cleanly when the display goes. Until then the answer is to
restart SteamVR after a reset or an unplug.
