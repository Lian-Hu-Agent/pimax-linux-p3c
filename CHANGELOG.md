# Changelog

## 0.2.2 — the Arch package

### Added

- **An Arch Linux package** (`packaging/aur/PKGBUILD`, plus its AUR recipe and `pimax-linux-steamvr`):
  built with `makepkg`, it installs the driver under `/opt/pimax-linux`, the probe and the panel on
  `PATH`, the udev rules and both units, and adds `pimax-linux-steamvr` to symlink the driver into a
  user's SteamVR installation and register the overlay (`--check` reports the state, `--unlink`
  removes it). The README installs from the package first now; building from source is the fallback.
- **Releases are pacman packages.** The public build runs in `archlinux:base-devel`, refuses to start
  unless the tag, the PKGBUILD's `pkgver` and the CMake project version agree, and attaches
  `pimax-linux-X.Y.Z-1-x86_64.pkg.tar.zst` with `SHA256SUMS`. There is no portable tarball on
  purpose: a driver built against another distribution's glibc, PipeWire and Qt cannot be supported
  from a release page.

### Changed

- **The package payload lives in `/opt/pimax-linux`, not `/usr/lib`.** SteamVR runs inside the Steam
  Linux Runtime container, which shares the host's `/opt` (with `/home`, `/srv`, `/mnt`, `/media` and
  `/var/tmp`) and supplies its own `/usr`. A link into `/usr/lib` resolved to nothing in there and the
  driver was skipped without an error; from `/opt` the link works, needs no copy, and an upgrade needs
  no re-run. [RELEASING.md](docs/RELEASING.md#what-steamvr-can-see) has the mount-table evidence.

### Fixed

- **The packaged driver was never loaded.** The helper symlinked `<SteamVR>/drivers/pimax` to
  `/usr/lib/pimax-linux/driver` and registered the overlay manifest from the same place. `vrserver`
  runs in the Steam Linux Runtime container and logged
  `Skipping external driver /usr/lib/pimax-linux/driver because it is not a directory` and
  `<manifest> - Unable to read manifest`: that container shares the host's `$HOME`, `/opt`, `/srv`,
  `/mnt`, `/media` and `/var/tmp` but supplies its own `/usr`, so the host path does not exist inside
  it. The payload now installs under `/opt/pimax-linux`, which is on the shared list - the helper is a
  plain symlink again, needs no copy, and a package upgrade needs no re-run. The guide art, which the
  package had been missing, is reached through the driver's own resources.
- **The self-test crashed on a `-march=x86-64-v3` build** (CachyOS's default): `shm::Header` puts its
  atomics on their own cache lines with `alignas(64)`, and the self-test allocated it with plain
  `operator new`, which is 16-byte aligned - so the compiler's aligned vector stores for the following
  members faulted. It now allocates with `std::make_unique`, which honours `alignof`.
- **The wearing guide came up as red squares**: the package shipped no guide art, so the panel had
  nothing to rasterise. It now comes from the driver's own resources, through
  `app/resources -> ../driver/resources`, which is one of the directories the panel already searches.

Verified on hardware for this entry: `pacman -U`, `pimax-linux-steamvr`, then SteamVR logging
`Loaded server driver pimax`, `pimax-control` and its `--panel` instance starting, both app keys
registered, and the guide drawing. The `-march=x86-64-v3` crash was found by the package build itself,
which is why the release gate now builds with that flag.

## 0.2.1 — the wear fix, and releases from the private repository

### Changed

- **Third-party code is pinned as submodules** instead of copied headers: nlohmann/json `v3.12.0` and the
  OpenVR headers `v2.15.6` under `third_party/`, each with its own licence file (`ASSETS.md`). The
  vendored JSON header and the unused `stb_image_write.h` are gone, and a fresh clone needs
  `git submodule update --init --depth 1` before it builds. This is a licensing-provenance change as
  much as a build one: what is redistributed is now explicit.

### Added

- **A release pipeline.** Tagging `vX.Y.Z` publishes a *snapshot* of that tag to the public GitHub
  mirror, one commit per release, whose diff is everything since the previous release; GitHub Actions
  then builds and attaches the package. The development history stays on the private server.
  [RELEASING.md](docs/RELEASING.md) describes the model and what is published.

### Fixed

- **The headset stopped waking from SteamVR standby.** The monitor thread was blocked in
  `EyeTracker::setStreaming()` on the IN-endpoint lock, which the eye reader held across a usbfs bulk
  read that sat in `D` for minutes (a read issued while the stream was suspended, after an unsubscribe).
  Presence and the shared state froze with it, so nothing could tell SteamVR the headset had been put
  back on. `setStreaming()` now waits at most 200 ms and leaves the change for the reader; the reader no
  longer reads the endpoint while nothing is subscribed. Details in `docs/EYE-TRACKING.md`.
- **HID housekeeping reopened the node every 30 s with no controllers paired**, tearing down the
  connection, the display link and the tracker's USB mux, which made a standby screen-off command miss
  its window. One attempt per observed controller activity now, and a reconnect while SteamVR is in
  standby leaves the panel dark instead of waking it (`docs/DISPLAY.md`).

Verified on hardware for this entry: panel off on `standby: enter`, panel and presence back on wear,
with no HID reopen or stalled read in the session log. The eye-tracker lock change is exercised by that
same session; the stalled-read path itself was observed, not re-tested under a fresh stall.





## 0.2.0 — first beta

The first release intended for people other than the author. It is still one developer and one
Crystal OG; the difference is that the driver now fails in the ways it is documented to fail rather
than in ways nobody had looked for.

### What works

- **Display**: 2880×2880 per eye at 119.98 Hz, the only mode the EDID offers, with the measured lens
  distortion and chroma correction. KWin/Wayland with DRM leasing is the tested session.
- **6DoF**: the headset's own SLAM, read from HID; no host-side estimator.
- **Controllers**: pose, face buttons, capacitive touch, joystick, analog trigger and grip, battery,
  haptics, pairing and unpairing.
- **Eye tracking**: Tobii gaze published to SteamVR, per-wearer mapping fitted by
  `pimax-control --measure` and saved; guided auto-IPD.
- **Wearing guide**: appears on the wear event, holds through blinks, placement then IPD.
- **Settings panel**: live state, auto-IPD, audio auto-switch, gaze calibration, mapping measurement,
  controller pairing and haptics, and an armed headset shutdown.
- **Audio**: the DisplayPort sink and the USB microphone found through PipeWire and handed to
  SteamVR; the auto-switch can be turned off.
- **Presence and standby**, IPD read/write, panel standby, and headset shutdown.

### Requirements

- Pimax Crystal OG (`34a4:0012`, product `P3B`, protocol 21). Other models are untested.
- KWin on Wayland with DRM leasing. X11, XWayland and other compositors have not been run.
- NVIDIA open kernel module with the 2Heads1OR viewport fix (`nvidia-patches/`).
- To build: CMake, a C++20 compiler, OpenVR headers, Qt 6 Gui and librsvg for Pimax Control
  (`-DPIMAX_NO_GUIDE=ON` builds without them), and optionally libpipewire-0.3 for audio discovery.

### Known limitations

- VST passthrough is deliberately not implemented: the stream disables the headset's own SLAM.
- Brightness, lens selection and SLAM mode have no property passthrough yet.
- The eye-tracking calibration model can be fitted and stored by the driver but not committed to the
  tracker; see `docs/EYE-TRACKING.md`.
- The battery reading and the on-head flag share byte `0x6E`; battery is only trusted while the
  headset is off the wearer's head until a labelled capture resolves it. This is the one open
  correctness item in `docs/CLEANUP.md`.
- Crystal Light / Super and K11/K10 are out of scope: the `p3c` 65-byte path is not implemented and
  the hardware is not available here.

### Upgrading from the alpha

Re-run the installer; it rebuilds the driver directory and replaces the app. The user config at
`~/.config/pimax/pimax.json` is preserved and is still merged over the shipped defaults. Existing
`gaze-map.json` and `control.log` are kept. The obsolete Vulkan right-eye layer is no longer
installed.

### Uninstalling

```bash
./scripts/install.sh --uninstall
```

Removes the driver from every SteamVR found, deregisters Pimax Control, removes the user probe and
the system rules/units/hooks, and keeps results and eye-tracking inputs. See the README.

### Reporting a fault

Include `vrserver.txt`, `vrcompositor.txt`, `~/.local/share/pimax/control.log`, the output of
`pimax-probe state`, `pimax-probe dump-config` and `pimax-probe selftest`, plus the compositor and
its version. The guide and panel deliberately log their decisions; those lines are usually the
answer.

### Verified on

| | |
|---|---|
| Headset | Pimax Crystal OG, one unit, firmware protocol 21 |
| Session | KWin/Wayland with DRM leasing |
| GPU | NVIDIA, open kernel module with the 2Heads1OR fix |
| Not verified | X11, XWayland, Mutter, Sway/wlroots, Hyprland; any other Pimax model |
