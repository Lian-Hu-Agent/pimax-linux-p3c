# Powering the headset off from Linux

Why: the headset does not react to the PC going away. Left alone it stays in PC mode with its
panel and its controller radio alive, so it sits drawing power — and with it, the controllers' radio
link — for as long as the PC stays off. Nothing in the Linux driver ever told it to stop.

Everything below was traced through Pimax's own binaries; the wire format was then confirmed on the
hardware.

## The command Pimax Play actually sends

```
Pimax Play "shutdown" button
  └─ SDK export      piplay_support_shutdown_hmd          (PiPlayService.dll)
      └─ RPC         SetIntConfig("shutdown_hmd", 1)       (PiPlayService.exe)
          └─         P3BHmdDevice::SendShutdown()
              └─     SendCmdUtil("shutDown", "")           name + empty argument
                  └─ HID report, 1024 bytes:
                     [0x00]    0x1C          report type: ioctl
                     [0x01..4] 8,0,0,0       length of the name
                     [0x05..8] 0,0,0,0       length of the argument
                     [0x09..]  "shutDown"
```

`P3BHmdDevice::SendShutdown` was located through the shipped `PiPlayService.pdb` (the public
symbol gives the function's size, which identifies it uniquely in `.pdata`) and decompiled. The
packet layout is `P3BHmdDevice::SendCmdUtil`, which builds the same `0x1C` frame our driver already
uses for `gotoSleep`.

### What the name means on the headset

The headset's `PiPcSwitch` service handles a fixed list of ioctl names (`vstEnable`, `screenOn`,
`setPowerMode`, `reset`, `saveB6p`, `readp`, `writep`, …) and anything else falls through to Java
reflection against `com.pimax.vrwiredmode.PimaxApi`, calling `<name>(Context, String)`. While
probing the live headset the fallback reports itself, which is how the vocabulary was confirmed:

```
I PimaxApi: staticStrMethod methodName = powerOffHmd, length = 11, valueName = default
W System.err: java.lang.NoSuchMethodError: no static method
    "Lcom/pimax/vrwiredmode/PimaxApi;.powerOffHmd(...)"
I PimaxApi: staticStrMethod : powerOffHmd fail
```

So `powerOffHmd` — the name `pi_server` sends for *its* `shut_down_hmd` key — **does not exist on
this firmware** and has never worked. `shutDown` does exist, and its bytecode is:

```
PowerManager pm = (PowerManager) context.getSystemService("power");
Method m = pm.getClass().getMethod("shutdown", boolean.class, String.class, boolean.class);
m.invoke(pm, false, "pc_shutdown", false);
```

i.e. it powers the headset's **own Android system** down. Its controller radio is part of that
device, so it goes down too.

Verified on hardware (`pimax-probe shutdown`, 2026-11-10):

```
I ShutdownThread: Shutting down activity manager...
D BootAnimation: ShutdownAnimationStartTiming ...
```

and afterwards the headset is gone from the machine entirely — no `34a4` USB device, no hidraw node,
no ADB. It is an off, not a reboot.

**From the dashboard (2026-11-15).** The settings panel's Shut down headset button was pressed through its own
two-press arming for the first time, and the headset went down with it: controllers off, panels blanked, device
`shutDown` accepted. That closes the last untested path into this - the same verb as the probe, but through the
panel, the control socket and the confirmation.

## What happens to the controllers

They are not addressed by the PC directly. They belong to the headset: its `pictrlsvr` service owns
`/sys/class/pimax_controller/controller_{left,right}/*` and `mgr/pm_ctl`, and powers them down by writing
those nodes. `pictrlsvr` exports `sysShutdown(bool)`, which kills the LED ring and writes `0` to
`mgr/pm_ctl`, and that runs as part of the headset's own shutdown.

**So shutting the headset down is all that is required** — the hands follow it. Their LEDs turn yellow
while the radio link is being taken down and then go out on their own, a few seconds later. Pressing the
Pimax button on a hand wakes it again.

This command additionally asks for an explicit power-off first, through the headset's own root shell
(`execShCmd`, see [CONTROLLERS.md](CONTROLLERS.md#power)). It is immediate where the automatic path takes
a few seconds; the shutdown would work without it.

## Using it

```
pimax-probe shutdown            # blank the panels, then power the headset off
pimax-probe shutdown --force    # power off without blanking first
pimax-probe shutdown --dry-run  # print what would be sent
```

Blank first is only cosmetic: it avoids the wearer being left looking at a bright image while the
shutdown takes effect.

## Running it automatically at PC shutdown

`scripts/pimax-shutdown.service` is ordered before `shutdown.target`, `poweroff.target`,
`reboot.target`, `halt.target` and `kexec.target`, with `DefaultDependencies=no` — that ordering is
what makes it run early enough that the headset is still enumerated on USB. The unit runs as root and
expects the probe at `/usr/local/bin/pimax-probe`; `./scripts/install.sh --system` puts it there (prompting
for sudo), and a normal install's copy in `~/.local/bin` can be pointed at by editing `ExecStart=` instead.
The `-` on `ExecStart=`
keeps a missing or already-off headset from interfering with the shutdown.

`./scripts/install.sh --system` installs the unit to `/etc/systemd/system/` and reloads systemd; enabling it
is a separate decision, and is the only step left:

```sh
./scripts/install.sh --system                # installs the unit (prompts for sudo)
sudo systemctl enable pimax-shutdown.service # for shutdown.target
```

Test the unit without rebooting — `start` runs exactly what shutdown would run:

```sh
sudo systemctl start pimax-shutdown.service
```

## Result

With the unit enabled, `poweroff`/`reboot` blanks the headset, powers it off, and the controllers go with
it — their LEDs yellow, then out — so nothing is left draining while the machine is off. The headset comes
back on its own power button, and the controllers on their Pimax button.
