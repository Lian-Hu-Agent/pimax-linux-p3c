# Audio

The Crystal's speakers are **DisplayPort audio**. Its USB audio function is a **microphone only**. The
driver's job for sound is therefore not to initialise anything on the headset: it is to tell SteamVR
which PipeWire node the headset's DisplayPort sink is, so the runtime can make it the default output.
This document records how that was established, what Pimax Play does instead, and how the driver does it.

## The speakers are on the DisplayPort link

Three independent measurements agree:

- The GPU's HDA sees the headset through the display link. While SteamVR holds the DRM lease,
  `/proc/asound/card0/eld#*.N` reports `monitor_name Pimax`, `connection_type DisplayPort`,
  `speakers FL/FR` and an LPCM 2-channel 48 kHz 24-bit SAD. The headset's EDID carries the same CTA
  audio block (plus the MS VR-headset block).
- The headset's USB descriptor has a UAC2 audio function with **one capture input terminal and one
  isochronous IN endpoint**, and no output terminal or feature unit. On Linux it enumerates as
  `card 3` with a single "Mic Volume control & mute" and no playback PCM. A Windows USBPcap capture of
  the same device shows the same descriptor: Input Terminal `0x0201` (microphone) -> Selector ->
  Output Terminal `0x0101` (USB streaming).
- The headset's own firmware routes the DP audio to the speakers: its PC-mode state machine unmutes
  when the link is stable and its audio HAL's `lp_ext` (low-power external) loopback opens the speaker
  PCM. Nothing about that involves the host telling it to.

So when the headset is silent, the question is never "did the driver initialise audio" but "which
sink is the desktop playing to, and is the headset unmuted".

### The headset mutes itself

`libpimax_pc_switch.so` (headset side) calls `setMasterMute(true)` while the display link is not in a
stable PC-mode state and `setMasterMute(false)` once it is. That is why a headset lying on a desk, or
with its panel in standby, can be completely silent while every host-side meter says audio is playing.
Put it on before concluding anything is broken.

### `audio_mode` is not an initialisation step

Pimax Play's service has one headset-side audio control: `P3BHmdDevice::SetIntConfig("audio_mode", ...)`
sends the `setprop persist.vendor.audio.i2sup` HID command. `1` is `false` (LOW_LATENCY) and `2` is
`true` (STANDARD). The property is persistent, is read once when the headset's PC-mode thread starts,
and is not written at boot or at connection time. On this unit it reads `false`, which is the path that
loops DisplayPort audio to the speakers:

- `false` -> `lp_ext` opens a `LOOPBACK_EXTERNAL` capture-to-playback loop on the speaker PCM;
- `true` -> the HAL routes I2S to the headset's Android side and does **not** start the speaker loop.

`pimax-probe propq persist.vendor.audio.i2sup` reads it (the driver's probe reports the raw reply).

## What Pimax Play does instead

`pi_server.exe` has no audio initialisation either. It matches the Windows endpoint whose friendly name
contains the HMD name (`audio_match`, `"Pimax"`), sets it as the default playback and recording device,
remembers the previous default, restores it on disconnect, and maps the headset's volume rocker onto
`IAudioEndpointVolume`. That is the entire feature: a host-side default-device selection with a
remember/restore pair.

On Linux the desktop owns that decision, but SteamVR has the same mechanism built in.
`CVRPipewireAppManager` switches the default sink and source through PipeWire metadata
(`default.configured.audio.sink` / `.source`) - and it only knows which nodes belong to the HMD because
it asks the driver for two properties:

| property | value |
|---|---|
| `Prop_Audio_PipewirePlaybackNode_Int32` (2400) | PipeWire global id of the headset's sink |
| `Prop_Audio_PipewireRecordingNode_Int32` (2401) | PipeWire global id of the microphone |
| `Prop_Audio_DefaultPlaybackDeviceId_String` (2300) | the same sink by node name |
| `Prop_Audio_DefaultRecordingDeviceId_String` (2301) | the same microphone by node name |

Before this driver published them, `vrserver.txt` showed an empty `Playback devices:` list and never a
redirect, which is exactly what "audio does not work at all" looks like: the endpoint existed, the
desktop simply never selected it.

## How this driver does it

`src/audio/AudioRouter.{h,cpp}` owns a thread of its own (started by `Provider::Init`, stopped in
`Cleanup`). Every `audio.pollMs` it:

1. Opens a short-lived PipeWire connection and enumerates the sound cards' **`SPA_PARAM_EnumRoute`**
   parameters. `SPA_PARAM_Route` (without `Enum`) reports only the *current* route and is not enough.
2. Picks the output route whose ELD monitor name (`device.product.name`) matches `audio.match`
   case-insensitively. That name is only present while the display link is powered, which is exactly
   when the sink is worth publishing.
3. Finds the sink node on the same card whose `card.profile.device` is one of the route's device
   indexes. If there is no such node, the route's profile is not active - PipeWire keeps one profile
   per card and the desktop's own monitor normally owns it - so with `audio.switchProfile` it selects
   the first available profile that exposes the route (`pw_device_set_param`), remembering the previous
   one.
4. Finds the microphone by the same match string among `Audio/Source` nodes.

`RunFrame` copies the result into the HMD's property container (2400/2401 as `Int32`, 2300/2301 as
node names), and SteamVR does the rest: it redirects the default sink and source, then confirms them in
its log.

The profile is put back when the headset's route disappears and when the driver shuts down, so a
session does not leave the desktop routed to a headset that is about to be switched off. The switch is
done with `pw_device_set_param` rather than `pactl`, so it is not saved as the card's default profile.

### Configuration

```json
"audio": {
  "enabled": true,
  "match": "Pimax",
  "autoSwitch": true,
  "switchProfile": true,
  "pollMs": 1500
}
```

- `enabled` - publish the endpoint at all. Off leaves the desktop's routing untouched.
- `match` - the case-insensitive substring used for both the ELD monitor name and the USB card. The
  Windows equivalent is Pimax Play's `audio_match`, which is also the HMD's name.
- `autoSwitch` - whether the headset may become the desktop's default output and input. With it off the
  sink is still brought up (the profile is selected, the volume and mute work, and applications can be
  routed to it by hand), but the driver never tells SteamVR which node it is, so the user's own default
  stays put. This is Pimax Play's "auto switch default audio" and the **Auto audio** toggle in the
  dashboard panel; both write this key. Turning it off during a session also puts the previous default
  sink and source back, because SteamVR restores its own remembered default only when it exits.
- `switchProfile` - select the card profile that exposes the headset's sink. Without it the sink
  usually does not exist, so this is on by default.
- `pollMs` - inspection period. Its own thread; nothing here runs on the frame path.

### Checking it without wearing the headset

```bash
pimax-probe audio                # find the route, switch if needed, print both node ids
pimax-probe audio --no-switch    # read-only: says which profile would be needed
```

Then look for these lines in `~/.local/share/Steam/logs/vrserver.txt`:

```
pimax: [pimax] audio: selected profile 'output:hdmi-stereo-extra1' on alsa_card.pci-0000_01_00.1 ...
pimax: [pimax] audio: endpoint playback=60 'alsa_output.pci-0000_01_00.1.hdmi-stereo-extra1' ...
CVRPipewireAppManager: Redirecting sink to "alsa_output.pci-0000_01_00.1.hdmi-stereo-extra1"
CVRPipewireAppManager: HMD output (...) confirmed as default audio sink
```

and on exit:

```
pimax: [pimax] audio: restored card profile 1 on alsa_card.pci-0000_01_00.1
CVRPipewireAppManager: Restoring default audio sink
```

The node ids are runtime values ([placeholder] here); the names are the stable part. With `autoSwitch`
off the publish line reads `playback=-1 ... recording=-1`, the profile line is unchanged, and turning the
toggle off mid-session logs `auto switch off - restored default sink '...'`.

## Limits

- PipeWire only. The discovery is PipeWire's device/route model (`libpipewire-0.3`); a PulseAudio-only
  session publishes nothing. Without the development package the driver still builds and runs, it just
  logs that HMD audio routing is compiled out.
- The sink only exists while the DisplayPort link is powered, so a headset that is disconnected or
  whose panel is fully off has no endpoint to publish.
- SteamVR decides *when* to move the default; this driver only supplies the node. SteamVR's
  `steamvr.linuxPipewireForceRouting` setting is not required.
- Volume is SteamVR's own default-sink volume. The headset's rocker is already published as HMD input
  components; the driver does not additionally implement the `Prop_Audio_Driver*Volume*` properties.
