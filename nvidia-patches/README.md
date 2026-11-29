# NVIDIA open kernel module patches (2Heads1OR / merged-head fixes)

Copied from the [omarchyvr](https://github.com/laughtt/omarchyvr) project
(`patches/nvidia/`), which reverse-engineered and fixed the identical
"left half in both eyes" symptom on the Pimax Dream Air.

## Why they are needed

On RTX 40 ("Ada") cards, wide HMD resolutions use the NVIDIA driver's
**2Heads1OR** merged-head mode: one API head whose frame is split horizontally
across two hardware heads (left eye / right eye). The stock
`nvSetViewPortsEvo()` in `src/nvidia-modeset/src/nvkms-evo.c` sets the viewport
origin to `x=0` for every merged head, so the second head re-scans the left
half — the right eye shows the left eye's image. NVIDIA PR #1262.

## Patches (for driver 615.78.08)

| File | Effect |
|---|---|
| `nvidia-2h1or-viewport.patch` | **The fix.** Per-head viewport x offset under 2Heads1OR. |
| `nvidia-2h1or-flip-fix.patch` | Merged-head flip-sync / idle / lease-revoke fixes (prevents stuck frames and `vkQueueWaitIdle` hangs). Adds module param `nvidia_modeset.merged_head_sync`. |
| `nvidia-evo-makeroom-bounded-wait.patch` | Bounded wait in the EVO make-room path (no display-engine hang). |

Apply in the order above. The 615.78.08 ports are compile-checked; the viewport
change is byte-identical to the hardware-tested 610.57.04 version (line offsets
only).

## Apply (CachyOS / Arch)

```bash
sudo pacman -S nvidia-open-dkms      # patchable source (replaces prebuilt nvidia-open)
cd /usr/src/nvidia-615.78.08
sudo patch -p1 < /path/to/pimax-linux/nvidia-patches/615.78.08/nvidia-2h1or-viewport.patch
sudo patch -p1 < /path/to/pimax-linux/nvidia-patches/615.78.08/nvidia-2h1or-flip-fix.patch
sudo patch -p1 < /path/to/pimax-linux/nvidia-patches/615.78.08/nvidia-evo-makeroom-bounded-wait.patch
sudo dkms build nvidia/615.78.08 -k "$(uname -r)" --force
sudo dkms install nvidia/615.78.08 -k "$(uname -r)" --force
sudo mkinitcpio -P && sudo reboot
```

Re-apply after every `nvidia-open-dkms` update until NVIDIA merges the fixes — or let the hooks below do
it.

## Automatic re-patching

Every `nvidia-open-dkms` upgrade unpacks a pristine `/usr/src/nvidia-<ver>`, and dkms then builds from it.
`nvidia-patch-reapply.sh` (from omarchyvr) re-applies the patches idempotently, and two pacman hooks run it
around the build:

| hook | when | what |
|---|---|---|
| `69-pimax-nvidia-patch.hook` | PostTransaction, before `70-dkms-install.hook` | patches the freshly unpacked source, so dkms builds the patched module |
| `75-pimax-nvidia-verify.hook` | PostTransaction, after dkms | checks the *built* module carries `merged_head_sync`; with `--fallback`, restores stock and rebuilds if the patched build failed, so the desktop never ends up with no module |

**Patching is the default.** A driver that is not in `tested-versions.txt` is patched anyway, with a loud
warning: an unpatched module means the headset shows the left half in both eyes, so the useful failure mode is
"patched, warned, and easy to undo", not "silently stock". Building stock instead is a deliberate act:
`allow_untested=0` in `/etc/pimax-linux/nvidia.conf`, or `--deny-untested` on the command line.

Patching a version that has never been compiled is exactly what `--fallback` is for: if the patched build
fails, the stock source is restored, rebuilt and installed, so the machine keeps a working module and only the
headset regresses.

`./scripts/install.sh --system` installs the script, the patches, both hooks and
`/etc/pimax-linux/nvidia.conf` (`allow_untested=1`). The patches live in per-version directories
(`<ver>/`), with the newest also used as the default set; `ported-versions.txt` lists versions whose patches
were ported to that source, `tested-versions.txt` those actually verified against a headset.

The conf file is read by the script itself (and by both hooks), so a manual run behaves the same as an
automatic one — it used to default to omarchyvr's path, which meant only the hooks saw it.

## Ported versions

| driver | state |
|---|---|
| 610.57.04 | tested by omarchyvr on hardware (Dream Air) |
| 615.78.08 | compile-checked port by this project |
| 620.70.06 | ported to this source; all three apply at `--fuzz=0`, but **not yet compiled** and not seen on hardware |

The 620.70.06 port needed one hunk rebased: that release inserted `nvkms_opportunistic_flip_sync(void)`
immediately where the flip-fix patch anchors its `NVKMS_MERGED_HEAD_SYNC_*` block.
