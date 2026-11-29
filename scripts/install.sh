#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# This source code was AI generated from reverse engineering closed production software from Pimax.
# They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
# while using this code. Use at your own risk. Any issue you might have with this software should not
# be reported back to Pimax, because they do not support or endorse this software. All source code is
# licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
# licence, and the author asks to be contacted before commercial distribution - a separate commercial
# licence is available if you need written consent.
# Install the driver into SteamVR. Does not use root and does not modify
# SteamVR configuration beyond copying the driver directory.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/.." && pwd)"
source_dir="$root/build/pimax"
user_config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/pimax"

# Every place SteamVR can live: the documented fixed paths plus any library listed in Steam's
# libraryfolders.vdf. The old code had three different lists for install, uninstall and app
# registration, which is how an uninstall removed one copy and left another running.
steam_roots() {
    local root vdf path
    {
        [[ -n "${STEAMVR_PATH:-}" ]] && printf '%s\n' "${STEAMVR_PATH%/steamapps/common/SteamVR}"
        printf '%s\n' "$HOME/.steam/steam" "$HOME/.local/share/Steam" "$HOME/.steam/root"
        for vdf in "$HOME/.steam/steam/steamapps/libraryfolders.vdf" \
                   "$HOME/.local/share/Steam/steamapps/libraryfolders.vdf"; do
            [[ -f "$vdf" ]] || continue
            while IFS= read -r path; do
                [[ -n "$path" ]] && printf '%s\n' "$path"
            done < <(sed -n 's/.*"path"[[:space:]]*"\([^"]*\)".*/\1/p' "$vdf")
        done
    } | awk 'NF && !seen[$0]++'
}

steamvr_candidates() {
    local root
    while IFS= read -r root; do
        printf '%s\n' "$root/steamapps/common/SteamVR"
    done < <(steam_roots)
    [[ -n "${STEAMVR_PATH:-}" ]] && printf '%s\n' "$STEAMVR_PATH"
}

if ! command -v pgrep >/dev/null 2>&1; then
    echo "install.sh needs pgrep (procps) to detect a running SteamVR" >&2
    exit 1
fi

stop_steamvr() {
    pgrep -x vrserver >/dev/null 2>&1 || pgrep -x vrmonitor >/dev/null 2>&1 || return 0
    # SteamVR stops itself. `vrmonitor` is the runtime's own front end: TERM to it runs SteamVR's shutdown ordering,
    # which closes the display lease and blanks the panels in the right order. Signalling `vrserver` directly - and
    # certainly killing the stack - skips that ordering, and a runtime started that way is the one that cannot
    # connect to the display afterwards.
    pkill -TERM -x vrmonitor 2>/dev/null || true
    for _ in $(seq 1 40); do
        pgrep -x vrmonitor >/dev/null 2>&1 || break
        sleep 0.5
    done
    if pgrep -x vrmonitor >/dev/null 2>&1; then
        echo "  SteamVR did not stop after 20 s. Quit it from its own dashboard, then run this again." >&2
        echo "  (Nothing was installed and no file was replaced.)" >&2
        return 1
    fi
    pkill -KILL -x pimax-control 2>/dev/null || true
    # Whatever the driver managed on the way out, ask the device for the panel back. Harmless if it is already
    # lit, and it is the difference between a session and "Failed to connect to headset display".
    local probe="$root/build/pimax-probe"
    [[ -n "${probe_dst:-}" && -x "${probe_dst:-}" ]] && probe="$probe_dst"
    if [[ -x "$probe" ]]; then
        "$probe" screen wake >/dev/null 2>&1 || true
    fi
}

layer_dir="${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d"
layer_json="$layer_dir/pimax_right_eye.json"

want_system=0
want_build=1
want_restart=0
want_uninstall=0
want_nvidia_link_fix=0
want_seed_config=0
force=0
# Remembered so the summary can say whether what is on disk is what is actually loaded.
vrserver_was_running=0
pgrep -x vrserver >/dev/null 2>&1 && vrserver_was_running=1
uninstall_all() {
    local app_dir cfg steam as_root=()
    rm -f "$layer_json"
    rmdir "$layer_dir" 2>/dev/null || true

    # Deregister the app manifest from every Steam config we can find. A config that is not valid
    # JSON is left alone: rewriting a file we could not parse is how every other setting in it is
    # lost, and the caller can fix or remove it by hand.
    for cfg in "$HOME/.local/share/Steam/config" "$HOME/.steam/steam/config" "${STEAM_CONFIG:-}"; do
        [[ -n "$cfg" && -f "$cfg/appconfig.json" ]] || continue
        python3 - "$cfg/appconfig.json" "$app_dir/pimax-control.vrmanifest" <<'PYEOF' || true
import json, os, sys, tempfile
path, manifest = sys.argv[1], sys.argv[2]
try:
    with open(path) as f:
        data = json.load(f)
except Exception as e:
    print(f"  warning: {path} is not valid JSON ({e}); left untouched", file=sys.stderr)
    sys.exit(0)
data["manifest_paths"] = [p for p in (data.get("manifest_paths") or []) if p != manifest]
fd, tmp = tempfile.mkstemp(prefix=".appconfig.", dir=os.path.dirname(path) or ".")
with os.fdopen(fd, "w") as f:
    json.dump(data, f, indent=3)
    f.flush()
    os.fsync(f.fileno())
os.replace(tmp, path)
PYEOF
    done

    # Keep results and inputs. These are not settings: a calibration and a log identify the unit they
    # came from and are the only record of what it did.
    rm -rf "$app_dir/bin" "$app_dir/guide" "$app_dir/pimax-control.vrmanifest"
    echo "removed Pimax Control from $app_dir (kept gaze-map.json, control.log and eye-tracking inputs)"

    while IFS= read -r steam; do
        [[ -d "$steam/drivers/pimax" ]] || continue
        rm -rf "$steam/drivers/pimax"
        echo "removed $steam/drivers/pimax"
    done < <(steamvr_candidates)
    rm -f "$HOME/.local/bin/pimax-probe"

    if [[ $EUID -ne 0 ]]; then
        if command -v sudo >/dev/null 2>&1; then
            as_root=(sudo)
        else
            echo "  system files need root and sudo is unavailable; remove them by hand" >&2
            return 0
        fi
    fi
    local system_files=(
        /usr/local/bin/pimax-probe
        /etc/udev/rules.d/99-pimax.rules
        /etc/udev/rules.d/99-pimax-edid.rules
        /etc/udev/rules.d/99-pimax-tobii.rules
        /etc/systemd/system/pimax-edid-fix.service
        /etc/systemd/system/pimax-shutdown.service
        /etc/pacman.d/hooks/69-pimax-nvidia-patch.hook
        /etc/pacman.d/hooks/75-pimax-nvidia-verify.hook
        /etc/pimax-linux/nvidia.conf
    )
    local present=0
    for cfg in "${system_files[@]}"; do
        [[ -e "$cfg" ]] && present=1
    done
    if [[ $present -eq 1 || -d /usr/local/share/pimax-linux ]]; then
        "${as_root[@]}" rm -f "${system_files[@]}"
        "${as_root[@]}" rm -rf /usr/local/share/pimax-linux
        "${as_root[@]}" rmdir /etc/pimax-linux 2>/dev/null || true
        command -v udevadm >/dev/null 2>&1 && "${as_root[@]}" udevadm control --reload-rules || true
        command -v systemctl >/dev/null 2>&1 && "${as_root[@]}" systemctl daemon-reload || true
        echo "removed the system rules, units, hooks and NVIDIA override"
    fi
}

for arg in "$@"; do
    case "$arg" in
        --system) want_system=1 ;;
        --no-build) want_build=0 ;;
        --force) force=1 ;;
        --restart) want_restart=1 ;;
        --uninstall) want_uninstall=1 ;;
        --nvidia-link-fix) want_nvidia_link_fix=1 ;;
        --seed-config) want_seed_config=1 ;;
        --help|-h)
            cat <<'USAGE'
usage: install.sh [--system] [--no-build] [--force] [--restart] [--uninstall]
                  [--seed-config] [--nvidia-link-fix]

  (no option)        build, then install the driver into SteamVR, the probe and guide into ~/.local
  --system           also install, as root: the probe to /usr/local/bin, the documentation the
                     units reference, the udev rules and the two systemd units, then reload both.
                     This is what the boot-time EDID fix and shutdown handling need.
  --restart          stop SteamVR, wake the panel, and start it again so the new driver is loaded.
                     Stopping is graceful first: the driver lights the panel as it shuts down, and a hard
                     kill skips that (the next start then reports "Failed to connect to headset display").
  --no-build         install build/pimax as it is. Fast, and wrong if resources/ or config/ changed
                     since the last build: the build directory is where they are assembled.
  --force            install even while SteamVR is running. Not recommended - see below.
  --uninstall        remove the app, the driver directory, the user probe, the system rules/units/hooks
                     and the NVIDIA override. Keeps ~/.local/share/pimax/gaze-map.json, control.log and the
                     eye-tracking inputs.
  --seed-config      copy the shipped config to ~/.config/pimax/pimax.json if no user config exists
  --nvidia-link-fix  (dead end, see docs/DISPLAY.md) experimental NVIDIA module option

The driver directory is assembled by the build (the "dist" target copies driver_pimax.so,
resources/ and config/ into build/pimax). Installing without building is how an install ends up
shipping yesterday's vrresources or config while the sources look correct.
USAGE
            exit 0 ;;
        *) echo "unknown option: $arg (try --help)" >&2; exit 2 ;;
    esac
done

if [[ $want_restart -eq 1 ]]; then
    echo "stopping SteamVR so the new driver and apps can replace the running ones"
    stop_steamvr
fi

if [[ ! -d "$source_dir" ]]; then
    echo "build output not found at $source_dir" >&2
    echo "run: cmake -S . -B build && cmake --build build -j\$(nproc)" >&2
    exit 1
fi

target=""
while IFS= read -r steam; do
    [[ -n "$steam" && -d "$steam/drivers" ]] || continue
    target="$steam/drivers/pimax"
    break
done < <(steamvr_candidates)

if [[ -z "$target" ]]; then
    echo "could not find SteamVR. Set STEAMVR_PATH=/path/to/SteamVR and retry." >&2
    exit 1
fi

# Replacing the driver underneath a running runtime leaves it running the old code, and copying
# pimax-control while it runs fails outright ("Text file busy"). Refuse rather than half-install.
if [[ $force -eq 0 ]]; then
    running=()
    for name in vrmonitor vrserver vrcompositor pimax-control; do
        pgrep -x "$name" >/dev/null 2>&1 && running+=("$name")
    done
    if (( ${#running[@]} )); then
        echo "SteamVR is running (${running[*]})." >&2
        echo "The driver cannot be replaced under it: the runtime keeps the old library mapped, and" >&2
        echo "pimax-control cannot be overwritten while it runs." >&2
        echo "Quit SteamVR from its menu, then run this again. (--force installs anyway, which is" >&2
        echo "only useful for a dry run into a directory SteamVR is not using.)" >&2
        exit 1
    fi
fi

if [[ $want_uninstall -eq 1 ]]; then
    uninstall_all
    exit 0
fi

if [[ $want_build -eq 1 ]]; then
    if [[ ! -f "$root/build/CMakeCache.txt" ]]; then
        echo "no configured build in $root/build. Configure it first:" >&2
        echo "  cmake -S \"$root\" -B \"$root/build\" -DCMAKE_BUILD_TYPE=RelWithDebInfo" >&2
        exit 1
    fi
    echo "building: the dist target copies driver_pimax.so, resources/ and config/ into build/pimax"
    cmake --build "$root/build" --target dist --parallel "$(nproc)"
elif [[ ! -d "$source_dir" ]]; then
    echo "$source_dir does not exist and --no-build was given; nothing to install." >&2
    exit 1
else
    echo "--no-build: installing $source_dir as it is. Anything edited since the last build is not in it."
fi

mkdir -p "$target"
if command -v rsync >/dev/null 2>&1; then
    rsync -a --delete "$source_dir/" "$target/"
else
    rm -rf "$target"
    mkdir -p "$target"
    cp -a "$source_dir/." "$target/"
fi
echo "installed driver to $target"

# The copy is the last place a stale or partial install can hide, so check the files that matter
# rather than trusting rsync to have run.
for pair in \
    "$source_dir/bin/linux64/driver_pimax.so:$target/bin/linux64/driver_pimax.so:driver_pimax.so" \
    "$source_dir/resources/driver.vrresources:$target/resources/driver.vrresources:driver.vrresources" \
    "$source_dir/config/pimax.json:$target/config/pimax.json:config/pimax.json"; do
    src="${pair%%:*}"; rest="${pair#*:}"; dst="${rest%%:*}"; label="${rest#*:}"
    if cmp -s "$src" "$dst"; then
        echo "  $label matches the build"
    else
        echo "  ERROR: $label does not match the build" >&2
        exit 1
    fi
done

# A declared status icon that is not on disk leaves a device with no image and no error message, which
# is how the controllers showed generic icons while the art sat in the repository. Check the installed
# manifest against the installed files.
python3 - "$target" <<'PYEOF'
import json, os, sys
target = sys.argv[1]
path = os.path.join(target, "resources", "driver.vrresources")
with open(path) as f:
    data = json.load(f)
missing = []
classes = data.get("statusicons", {})
for cls, entry in classes.items():
    for prop, icon in entry.items():
        if not isinstance(icon, str) or not icon.startswith("{pimax}/"):
            continue
        if not os.path.isfile(os.path.join(target, "resources", icon[len("{pimax}/"):])):
            missing.append(f"{cls}/{prop} -> {icon}")
if missing:
    print("  ERROR: declared status icons are missing from the install:", file=sys.stderr)
    for item in missing:
        print(f"    {item}", file=sys.stderr)
    sys.exit(1)
print(f"  status icons: {len(classes)} device classes, every declared image present")
PYEOF

# ---------------------------------------------------------------------------------------------
# Pimax Control: the overlay app that SteamVR launches for us.
#
# Registering it as a dashboard-overlay app with is_autolaunch lets SteamVR own the process
# lifecycle - started with the runtime, gone when the runtime is gone - instead of the old keeper
# loop in tools/dev/eye-placement-overlay.sh. The app manifest is added to SteamVR's manifest list in
# appconfig.json, which is how vrserver discovers third-party applications.
# ---------------------------------------------------------------------------------------------
app_dir="${XDG_DATA_HOME:-$HOME/.local/share}/pimax"
app_manifest="$app_dir/pimax-control.vrmanifest"
app_binary="$app_dir/bin/pimax-control"

app_build=""
for candidate in "$root/build/pimax-control" "$root/build/eye_placement_overlay" \
                 "$root/build/pimax/pimax-control"; do
    [[ -x "$candidate" ]] && app_build="$candidate" && break
done

if [[ -n "$app_build" ]]; then
    mkdir -p "$app_dir/bin"
    if ! cp "$app_build" "$app_binary" 2>/dev/null; then
        echo "  pimax-control is running; it was not replaced. Quit SteamVR and run this again." >&2
    fi
    chmod +x "$app_binary" 2>/dev/null || true
    cp "$root/resources/pimax-control.vrmanifest" "$app_manifest"
    # Ship the OpenVR client library alongside the binary so the app does not depend on whichever
    # libopenvr_api.so happens to be in the system library path.
    for sdk_lib in "$root/../openvr/lib/linux64/libopenvr_api.so" "$root/openvr/lib/linux64/libopenvr_api.so"; do
        if [[ -f "$sdk_lib" ]]; then
            cp "$sdk_lib" "$app_dir/bin/libopenvr_api.so"
            break
        fi
    done

    steam_config=""
    for cfg in "$HOME/.local/share/Steam/config" "$HOME/.steam/steam/config" \
               "${STEAM_CONFIG:-}"; do
        [[ -n "$cfg" && -d "$cfg" ]] || continue
        steam_config="$cfg"
        break
    done
    if [[ -n "$steam_config" ]]; then
        python3 - "$steam_config/appconfig.json" "$app_manifest" <<'PYEOF'
import json, sys, os, tempfile
path, manifest = sys.argv[1], sys.argv[2]
data = {}
if os.path.exists(path):
    try:
        with open(path) as f:
            data = json.load(f)
    except Exception as e:
        # Do not replace a file we cannot parse: it holds every other app's registrations too.
        print(f"  ERROR: {path} is not valid JSON ({e}); refusing to rewrite it", file=sys.stderr)
        print("  Pimax Control was not registered. Fix or move that file and re-run.", file=sys.stderr)
        sys.exit(1)
paths = data.get("manifest_paths") or []
if manifest not in paths:
    paths.append(manifest)
data["manifest_paths"] = paths
fd, tmp = tempfile.mkstemp(prefix=".appconfig.", dir=os.path.dirname(path) or ".")
with os.fdopen(fd, "w") as f:
    json.dump(data, f, indent=3)
    f.flush()
    os.fsync(f.fileno())
os.replace(tmp, path)
PYEOF
        echo "registered Pimax Control in $steam_config/appconfig.json"
    else
        echo "could not find the Steam config directory; Pimax Control not registered" >&2
    fi
    # Card art: editable SVG, so the artwork can be changed without rebuilding.
    # Art is synced, not merged: a renamed or dropped SVG left behind in the installed directory is a stale
    # graphic that keeps being found, and the app has no way to tell it from a current one. The obsolete cards
    # survived a rename this way and rendered as the old design for a week.
    mkdir -p "$app_dir/guide"
    rm -f "$app_dir"/guide/*.svg
    cp "$root"/resources/guide/*.svg "$app_dir/guide/" 2>/dev/null || true
    installed_art=$(ls "$app_dir"/guide/*.svg 2>/dev/null | wc -l)
    source_art=$(ls "$root"/resources/guide/*.svg 2>/dev/null | wc -l)
    if [ "$installed_art" != "$source_art" ]; then
        echo "  ERROR: installed $installed_art guide files, source has $source_art" >&2
        exit 1
    fi
    echo "  guide art: $installed_art files synced"
    echo "installed Pimax Control to $app_dir (app_key pimax.linux.control)"
else
    echo "Pimax Control not built (build/pimax-control missing); skipped"
fi

# Optional experimental NVIDIA link workaround. It changes /etc and therefore
# must be requested explicitly; it is never applied by a normal install.
# DEAD END: this was tried to explain the left-half mirror and made no
# difference; the cause was the 2Heads1OR viewport bug (see nvidia-patches/).
if [[ $want_nvidia_link_fix -eq 1 ]]; then
    if ! command -v nvidia-smi >/dev/null 2>&1; then
        echo "no NVIDIA driver detected; skipping the link workaround" >&2
    else
        echo "installing the experimental NVIDIA YCbCr 4:2:2 / no-DSC option"
        sudo cp "$root/scripts/99-pimax-nvidia.conf" /etc/modprobe.d/99-pimax-nvidia.conf
        if command -v mkinitcpio >/dev/null 2>&1; then
            sudo mkinitcpio -P
        else
            echo "rebuild your initramfs before rebooting"
        fi
        # 72 Hz is the safe YCbCr 4:2:2 timing (20.4 Gbps, inside HBR3).
        for steam_settings in "$HOME/.local/share/Steam/config/steamvr.vrsettings" \
                              "$HOME/.steam/steam/config/steamvr.vrsettings"; do
            [[ -f "$steam_settings" ]] || continue
            if command -v python3 >/dev/null 2>&1; then
                python3 - "$steam_settings" <<'PY'
import json, os, sys, tempfile
p = sys.argv[1]
with open(p) as f:
    d = json.load(f)
d.setdefault('steamvr', {})['preferredRefreshRate'] = 72.0
fd, tmp = tempfile.mkstemp(prefix=".steamvr.", dir=os.path.dirname(p) or ".")
with os.fdopen(fd, "w") as f:
    json.dump(d, f, indent=3)
    f.flush()
    os.fsync(f.fileno())
os.replace(tmp, p)
PY
                echo "set steamvr preferredRefreshRate to 72 Hz in $steam_settings"
            fi
            break
        done
        echo "reboot, then start SteamVR and check the right eye"
    fi
fi

# Optional: seed a user-level config so edits survive driver updates.
if [[ $want_seed_config -eq 1 || "${SEED_CONFIG:-0}" == "1" ]]; then
    if [[ ! -f "$user_config_dir/pimax.json" ]]; then
        mkdir -p "$user_config_dir"
        cp "$target/config/pimax.json" "$user_config_dir/pimax.json"
        echo "seeded user config at $user_config_dir/pimax.json"
    else
        echo "user config already exists at $user_config_dir/pimax.json"
    fi
fi

if [[ ! -e /dev/hidraw0 ]] || ! ls /sys/class/hidraw/hidraw*/device/uevent >/dev/null 2>&1; then
    echo
    echo "No hidraw nodes found yet; plug the headset in and check:"
    echo "  $target/pimax-probe list"
fi

# Put the probe somewhere stable. The user copy is what everything interactive
# uses; the system copy exists because the EDID and shutdown units run as root,
# and a command root is expected to execute has to be reachable by root.
probe_src="$root/build/pimax-probe"
probe_dst="${HOME}/.local/bin/pimax-probe"
if [[ -x "$probe_src" ]]; then
    mkdir -p "$(dirname "$probe_dst")"
    install -m 755 "$probe_src" "$probe_dst"
    echo "installed probe to $probe_dst"
fi

if (( want_system )); then
    if [[ ! -x "$probe_src" ]]; then
        echo "--system needs a built probe; run cmake --build build first" >&2
        exit 1
    fi
    as_root=()
    if (( EUID != 0 )); then
        command -v sudo >/dev/null 2>&1 || {
            echo "--system needs root, and sudo is not installed" >&2
            exit 1
        }
        as_root=(sudo)
        echo "installing system-wide (sudo):"
    fi
    "${as_root[@]}" install -Dm755 "$probe_src" /usr/local/bin/pimax-probe
    echo "  /usr/local/bin/pimax-probe ($(stat -c '%s bytes, built %y' "$probe_src" | cut -c1-40))"
    # The systemd units link their documentation here; without it the link is dead.
    for doc in docs/DISPLAY.md docs/SHUTDOWN.md; do
        "${as_root[@]}" install -Dm644 "$root/$doc" "/usr/local/share/pimax-linux/$doc"
        echo "  /usr/local/share/pimax-linux/$doc"
    done
    # The rules and units, which only ever existed as a list of cp commands in the
    # documentation. They name the paths installed above, so installing them by hand was
    # where a stale or mis-pointed unit came from.
    for rule in scripts/99-pimax.rules scripts/99-pimax-edid.rules scripts/99-pimax-tobii.rules; do
        [[ -f "$root/$rule" ]] || continue
        "${as_root[@]}" install -Dm644 "$root/$rule" "/etc/udev/rules.d/$(basename "$rule")"
        echo "  /etc/udev/rules.d/$(basename "$rule")"
    done
    # NVIDIA patches + the pacman hooks that keep them applied. dkms builds from 70-dkms-install.hook,
    # so the patch hook is numbered below it and the verify hook above it.
    if [[ -d "$root/nvidia-patches" ]]; then
        "${as_root[@]}" mkdir -p /usr/local/share/pimax-linux
        "${as_root[@]}" rm -rf /usr/local/share/pimax-linux/nvidia-patches
        "${as_root[@]}" cp -a "$root/nvidia-patches" /usr/local/share/pimax-linux/
        "${as_root[@]}" chmod 755 /usr/local/share/pimax-linux/nvidia-patches/nvidia-patch-reapply.sh
        echo "  /usr/local/share/pimax-linux/nvidia-patches/"
        # The hooks are pacman-only. On a non-Arch host the patch tree is still installed below for
        # the manual commands in docs/DISPLAY.md, but there is no package manager to hook into.
        if command -v pacman >/dev/null 2>&1; then
            "${as_root[@]}" install -Dm644 "$root/scripts/pimax-nvidia-patch.hook" \
                /etc/pacman.d/hooks/69-pimax-nvidia-patch.hook
            echo "  /etc/pacman.d/hooks/69-pimax-nvidia-patch.hook"
            "${as_root[@]}" install -Dm644 "$root/scripts/pimax-nvidia-verify.hook" \
                /etc/pacman.d/hooks/75-pimax-nvidia-verify.hook
            echo "  /etc/pacman.d/hooks/75-pimax-nvidia-verify.hook"
        else
            echo "  pacman not found; skipped the NVIDIA pacman hooks"
        fi
        # The ported patches are compile-checked, not hardware-tested, so patching them needs the opt-in.
        if [[ ! -f /etc/pimax-linux/nvidia.conf ]]; then
            "${as_root[@]}" install -Dm644 /dev/stdin /etc/pimax-linux/nvidia.conf <<'CONF'
# Patching is the default, including drivers that are ported but not hardware-tested: the script prints a
# loud warning and patches anyway, because a stock module means the headset shows the left half in both eyes.
# Set this to 0 to build stock modules instead (the desktop keeps working, the headset does not).
allow_untested=1
CONF
            echo "  /etc/pimax-linux/nvidia.conf"
        fi
        export NVIDIA_PATCH_CONF=/etc/pimax-linux/nvidia.conf
    fi
    for unit in scripts/pimax-edid-fix.service scripts/pimax-shutdown.service; do
        [[ -f "$root/$unit" ]] || continue
        "${as_root[@]}" install -Dm644 "$root/$unit" "/etc/systemd/system/$(basename "$unit")"
        echo "  /etc/systemd/system/$(basename "$unit")"
    done
    if command -v udevadm >/dev/null 2>&1; then
        "${as_root[@]}" udevadm control --reload-rules
    else
        echo "  udevadm not found; the rules will load on the next boot" >&2
    fi
    if command -v systemctl >/dev/null 2>&1; then
        "${as_root[@]}" systemctl daemon-reload
    else
        echo "  systemctl not found; the units will load on the next boot" >&2
    fi
    echo "reloaded udev and systemd"
    echo "  the EDID fix runs by itself when the headset is plugged in;"
    echo "  apply it now with: sudo systemctl start pimax-edid-fix"
fi

# --- is the installed driver the one that is loaded? ----------------------------------------------------

if [[ $want_restart -eq 1 ]]; then
    echo
    echo "starting SteamVR so the installed driver is the one that loads"
    setsid steam steam://run/250820 >/dev/null 2>&1 &
    echo "  started. The guide and the settings panel are autolaunched by SteamVR;"
    echo "  check with: ${probe_dst} state"
elif [[ $vrserver_was_running -eq 1 ]]; then
    cat <<'STALE'

SteamVR was running while this installed, so the session still holds the OLD driver: the .so on disk is new, but
vrserver mapped the previous one and will keep using it until it restarts.

    ./scripts/install.sh --no-build --restart     # graceful stop, wake the panel, start again

Do not hard-kill it by hand and start again: the driver lights the panel as it shuts down, and SteamVR's
compositor gives up on a dark panel within about 300 ms of driver load and never retries - the symptom is
"Failed to connect to headset display" with the headset otherwise fine. If it is already dark, this asks the
device for the panel back:

    pimax-probe screen wake
STALE
fi

cat <<EOF

Next steps:
  1. The udev rules and the EDID and shutdown units are installed by --system,
     which needs root and prompts for it:

       ./scripts/install.sh --system

     Without the rules, \`$target/pimax-probe info\` reports permission denied.
  2. Run: $target/pimax-probe info
  3. Start SteamVR, put the headset on, and read README.md for what should happen.

Optional: re-apply the EDID override automatically when the headset appears.
  The headset loses its non-desktop flag on reboot, and whenever it re-enumerates,
  because the override lives in debugfs. A udev rule asks for the unit on plug-in;
  it re-checks and only resets the headset when the EDID actually differs. Check
  the current state with:

      $probe_dst edidfix

  and install the oneshot service to fix it automatically - --system does that
  along with the rules, and puts the probe where the unit looks for it.

Optional: power the headset off when the machine shuts down.
  Without this the headset stays in PC mode with its panel and controller radio
  alive, so it and its controllers keep draining while the PC is off. Check the
  command by hand first (it turns the headset off - press its power button to
  bring it back):

      $probe_dst shutdown --dry-run
      $probe_dst shutdown

  then install it with --system and enable it:

      ./scripts/install.sh --system
      sudo systemctl enable pimax-shutdown.service
  See docs/SHUTDOWN.md.
EOF
