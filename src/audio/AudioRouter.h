// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace pimax::audio {

// The Crystal's speakers are fed from DisplayPort audio, not from its USB audio function: the
// device's USB descriptor carries a microphone only. The GPU's HDA therefore exposes the headset
// as an HDMI/DisplayPort sink, and the work here is to tell SteamVR which PipeWire node that sink
// is. SteamVR's CVRPipewireAppManager reads exactly two driver properties for that -
// Prop_Audio_PipewirePlaybackNode_Int32 (2400) and Prop_Audio_PipewireRecordingNode_Int32 (2401) -
// and moves the default sink/source when the node appears (the same job Pimax Play does on Windows
// by matching the endpoint name "Pimax"). See docs/AUDIO.md.
struct Settings {
    bool enabled = true;
    // Substring, case-insensitive, matched against the DisplayPort audio route's monitor name (the
    // ELD's "Pimax") and against the USB card that carries the microphone. Pimax Play's Windows
    // equivalent is its "audio_match" string, which is also the HMD's name.
    std::string match = "Pimax";
    // Make the headset the desktop's default output and input when it appears. Off still brings the
    // device up (the sink exists, its volume and mute work, and applications can be routed to it by
    // hand) but leaves the user's own default alone. This is Pimax Play's "auto switch default
    // audio" setting, and it is the switch the dashboard panel toggles.
    bool autoSwitch = true;
    // Select the sound card profile that exposes the headset's HDMI/DP output when no node for it
    // exists. Without this the sink usually does not exist at all: PipeWire keeps one profile per
    // card, and the desktop's monitor normally owns it. The previous profile is restored when the
    // headset's route goes away and when the driver shuts down.
    bool switchProfile = true;
    // How often the graph is inspected. There is nothing to subscribe to that survives a node
    // appearing and disappearing, and this is a thread of its own, not a per-frame path.
    int pollMs = 1500;
};

// What one inspection found. Everything here is derived from the live PipeWire graph.
struct Report {
    bool matched = false;    // a route whose monitor name matches exists on some card
    bool available = false;  // that route currently reports an ELD (the display link is live)
    std::string monitor;     // ELD monitor name, e.g. "Pimax"
    std::string card;        // PipeWire device.name of the sound card, e.g. "alsa_card.pci-..."
    std::string cardProduct; // the card's human description, for the log
    std::string activeProfile;
    std::string targetProfile; // profile that would expose the route, when none does
    int activeProfileIndex = -1;
    int targetProfileIndex = -1;
    // When a switch happened: the profile that was active before it, so it can be put back.
    int previousProfileIndex = -1;
    std::string previousProfile;
    int playbackNode = -1;   // PipeWire node id -> Prop_Audio_PipewirePlaybackNode_Int32
    std::string playbackName;
    int recordingNode = -1;  // PipeWire node id -> Prop_Audio_PipewireRecordingNode_Int32
    std::string recordingName;
    // The effective defaults before anything was switched, read from PipeWire's "default" metadata.
    // Needed to put the user's own output back when auto-switch is turned off mid-session, because
    // SteamVR only restores its remembered default when it exits.
    std::string defaultSink;
    std::string defaultSource;
    std::string note;        // one line for the log, already formatted
};

// The endpoint published to SteamVR. Compared field by field, so a steady graph publishes once.
struct Endpoint {
    bool valid = false;
    int playbackNode = -1;
    std::string playbackName;
    int recordingNode = -1;
    std::string recordingName;
};

// Whether the build has libpipewire. Without it the driver still runs; it just cannot route audio.
bool libraryAvailable();

// PipeWire's process-wide init. Call once before discover(); refcounted by PipeWire itself.
void libraryInit();
void libraryShutdown();

// One synchronous look at the graph. When settings.switchProfile is set and the headset's route is
// available but no node for it exists, this selects the profile that exposes it and reports it in
// targetProfile. `switched` says whether that happened during this call.
Report discover(const Settings &settings, int timeoutMs, bool *switched = nullptr);

// Selects a card profile by card device.name, in a fresh connection. Used for the switch above and
// for putting the previous profile back when the headset goes away.
bool setProfile(const std::string &cardName, int profileIndex, int timeoutMs = 600);

// Watches the graph on its own thread and hands the latest endpoint to the driver's frame thread.
class Router {
public:
    Router();
    ~Router();

    void start(const Settings &settings);
    void stop();

    // Live change from the settings panel. Takes effect on the next inspection rather than waiting
    // for the next poll interval: the thread is woken.
    void setAutoSwitch(bool on);
    bool autoSwitch() const;

    // Copies the endpoint when it changed since the previous call. Never blocks beyond a short
    // mutex; safe to call from RunFrame.
    bool take(Endpoint &out);

private:
    void threadMain();

    Settings settings_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool running_ = false;
    // Set when the setting changed and the thread should inspect again immediately instead of
    // finishing its poll interval. A condition-variable predicate, not just a notify: wait_for with a
    // predicate re-sleeps when the predicate is still false.
    bool wakeRequested_ = false;
    Endpoint current_;
    uint64_t version_ = 0;
    uint64_t seen_ = 0;
    // The card profile to put back when the headset's route disappears or the driver stops.
    std::string restoreCard_;
    int restoreProfile_ = -1;
    std::string lastNote_;
    std::atomic<bool> autoSwitch_{true};
    // The desktop's defaults as they were when the node was first published, and what to put back if
    // the user turns auto-switch off during the session.
    std::string savedSink_;
    std::string savedSource_;
};

} // namespace pimax::audio
