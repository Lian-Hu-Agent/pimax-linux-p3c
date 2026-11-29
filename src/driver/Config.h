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

#include "../common/Log.h"
#include "../display/RadialBezier.h"
#include "../audio/AudioRouter.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pimax::config {

struct DisplayConfig {
    uint32_t resolutionX = 2880;
    uint32_t resolutionY = 2880;
    int panelCount = 2;
    double refreshHz = 120.0;
    int rotation = 1; // quarter turns; 1 or 3 = panel mounted sideways
    double ipdMeters = 0.063;
    double eyeRotationDeg = 5.0;
    int edidVendorId = 53826; // 0xD242, "Pimax"
    int edidProductId = 0;
    bool directMode = false;
    bool displayOnDesktop = true;
    // false makes SteamVR treat the panel as a fictional/extended display and
    // render through its normal (window) path instead of DRM direct mode.
    bool realDisplay = true;
    int windowX = 0;
    int windowY = 0;
    double renderScale = 1.0;
    // Resolution of the compositor's distortion mesh, i.e. how many times
    // ComputeDistortion is sampled per axis. SteamVR's default is coarse; a
    // finer mesh keeps the barrel warp and the per-channel chroma offsets
    // accurate away from the vertices.
    int distortionMeshResolution = 128;
    // Diagnostic: scale the per-eye render target reported to SteamVR. 1.0 = native panel size.
    // Exists to answer whether SteamVR's compositor buffers scale with the resolution we ask for.
    double renderTargetScale = 1.0;
    // How often the headset is asked for its lens separation. The device has no
    // push notification for IPD changes, so the overlay can only track the
    // physical knob as fast as this poll. 200 ms is visually immediate and costs
    // one 1 KiB request/response per poll.
    int ipdPollMs = 200;
    double distortionZoom = 1.0;
    // The Crystal OG has two discrete panels mounted 180 degrees to each other.
    // Each eye therefore needs its own image orientation on top of the panel
    // quarter-turn: none, rot90, rot180, rot270, flipX, flipY.
    //
    // `rotation: 1` rotates eye 0 by +90 and eye 1 by -90, which composes into a
    // horizontal mirror unless the per-eye transform compensates it. `flipY`
    // both eyes (= rot180 composed with flipX) is the hardware-verified value
    // for the Crystal OG: upright image, correct stereo, correct yaw/pitch/roll.
    // The projection is published in SteamVR's documented convention
    // (pfTop negative, pfBottom positive), which is also what makes overlay
    // placement work. With that convention the panel needs no extra UV
    // transform: "flipY" was compensating for an inverted projection, and the
    // two errors used to cancel out. Do not "restore" flipY.
    std::string leftTransform = "none";
    std::string rightTransform = "none";
    bool swapEyes = false;
    // Probe whether SteamVR routes presentation through IVRVirtualDisplay.
    bool virtualDisplayProbe = false;
    // Experimental: roll the right eye camera 180 degrees. SteamVR may ignore
    // eye-to-head rotation on this compositor.
    double rightEyeRollDeg = 0.0;
};

struct DistortionConfig {
    // "bezier" (default) uses the measured lens curve. "linear" replaces it with a plain
    // perspective mapping over the same field of view, which is the fastest way to see
    // what the distortion correction is actually doing: everything else in the pipeline
    // stays identical, so the difference on screen is the lens correction alone.
    std::string model = "bezier";
    // Master switch for chromatic-aberration correction. Off makes red, green and blue
    // sample identical coordinates, which is exactly what the fix is not doing, so it can
    // be compared directly. `chromaScale` stays as the strength control underneath.
    bool chromaEnabled = true;
    RadialBezierProfile::Settings settings;
    std::vector<RadialBezierProfile::Point> green;
    std::vector<RadialBezierProfile::Point> redPercent;
    std::vector<RadialBezierProfile::Point> bluePercent;
};

struct TrackingConfig {
    float axisBasis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    bool recenterYawOnActivate = false;
    double predictionSeconds = 0.0;
    double maxPredictionSeconds = 0.030;
    // QVR's timing budget: the sensor pose is stamped half a millisecond after the
    // attitude it describes, and a displayed frame represents the middle of its
    // exposure, five milliseconds later.
    // The headset tracks 6DoF itself and reports the result in the telemetry at
    // 0x31/0x35/0x39, in metres. It only does so while VST is disabled: the XR2 cannot
    // run its SLAM and stream the cameras to the host simultaneously. This is the
    // preferred position source when it is available, because it needs no estimator
    // here and is not confused by hands or anything else moving in view.
    bool devicePosition = true;
    // The reported triple is a velocity in m/s, so it is integrated. Below this speed the
    // sample is treated as noise and not integrated, which is what keeps a wearer who is
    // sitting still from slowly drifting.
    double deviceVelocityDeadband = 0.008;
    // Optional exponential bleed, per second, applied to the integrated position. Zero
    // keeps it absolute; a small value trades absolute hold for bias rejection.
    double deviceVelocityLeakPerSecond = 0.0;
    // Send "vstEnable 0" at connect. A previous session (or a pass-through toggle) can
    // leave VST on, and while it is on the device reports a position of exactly zero.
    bool clearVst = true;
    double imuSensorDelaySeconds = 0.0005;
    double halfExposureSeconds = 0.005;
    // 3DoF has no position; place the head at standing eye height above the
    // chaperone floor so the world and dashboard are at the right height.
    double eyeHeightMeters = 1.6;
    // Pass the device's pose to SteamVR exactly as it arrives over HID: no world rotation, no
    // recentring, no eye height, no anchor. The headset runs its own SLAM and converts its pose
    // before sending it (see PROTOCOL.md), so the only correct transform left to apply is none.
    // SteamVR's own recentre moves the universe, which is where that belongs.
    bool passThroughDevicePose = true;
    // Which axis of the DEVICE's frame points up. Measured, not assumed: with the headset and
    // both controllers resting on the same desk, all three share a common coordinate (0.00-0.10)
    // while their other two differ by metres - and that coordinate is Z. OpenVR requires Y-up,
    // so this is declared through qWorldFromDriverRotation, the field the API provides for
    // describing the driver's frame. It is not a transform of the pose data.
    std::string deviceUpAxis = "Z";

    // Automatic levelling. The headset firmware has no gravity reference (proven
    // by resetting it while face-down: it declared that attitude to be level), so
    // SteamVR's world is whatever attitude the device had at boot. If it boots on
    // a desk, the world is ~90 degrees out for the whole session.
    //
    // Levelling is therefore triggered by the wearer sensor instead: putting the
    // headset on is the moment the user is almost certainly upright. The attitude
    // is captured once, after the user has settled, and published as
    // qWorldFromDriverRotation so SteamVR's universe becomes upright and forward.
    bool levelOnWear = true;
    // Integrate linear motion even while the headset is off the wearer's head. Off, because
    // the device hallucinates velocity when it is being handled and that accumulates into
    // metres of false displacement - which looks exactly like the controllers being in the
    // wrong place, since they are absolute and the headset is not. The controllers do not
    // depend on this: they carry their own absolute pose.
    bool integrateOffHead = false;
    // Recentre yaw on first wear, so "forward" is the direction the wearer was
    // facing rather than whatever the headset pointed at when the driver started.
    bool recenterYawOnWear = true;
    // Gravity fusion: measure the world's vertical from the accelerometer instead
    // of trusting a boot-referenced attitude. See OrientationTracker::Settings.
    bool gravityFusion = true;
    double gravityKp = 0.1;
    double gravityKi = 0.0;
    double gravitySign = 1.0;
    double gravityTolerance = 0.15;
    double gravityMaxCorrectionDegPerSec = 20.0;
    // Use the headset's own fused attitude as the gravity reference when there is no
    // accelerometer in the telemetry, and the angular rate above which that reference is not
    // trusted (0 disables the gate). Both are wired into OrientationTracker::Settings.
    bool gravityFromDeviceAttitude = true;
    double gravityMaxRateDegPerSec = 120.0;
    // Sensor-mount rotation about the body Z axis. QVR's config for this board
    // states gSensorOrientationCorrectZ = 90.0.
    double deviceZRotateDeg = 90.0;
    // 180 degrees, from Pimax's ConvertQVRto6DOF.
    double deviceYawOffsetDeg = 0.0;
    double deviceBodyYRotateDeg = 180.0;
    double deviceWorldXOffsetDeg = 0.0;
    double deviceWorldZOffsetDeg = 0.0;
    // Measured world-frame correction as w,x,y,z. See docs/TRACKING-6DOF.md.
    double deviceWorldQuat[4] = {1.0, 0.0, 0.0, 0.0};
    // Use the headset's own attitude for pitch and roll, integrating only yaw.
    bool attitudeFromDevice = true;
    // Wait this long after the headset is worn before capturing, so picking it up
    // and looking down at the desk does not become the reference.
    int levelDelayMs = 1500;
    // Only capture while the head is reasonably still.
    double levelMaxAngularRateDegPerSec = 20.0;
};

struct ChaperoneConfig {
    // Driver-provided standing play space. A 3DoF HMD cannot complete SteamVR's
    // room setup, so the driver supplies its own chaperone universe.
    // When false the driver leaves the chaperone alone and SteamVR uses the
    // user's own room setup. Useful when a real chaperone_info.vrchap exists.
    bool provide = true;
    double playAreaX = 3.0;
    double playAreaZ = 3.0;
    uint32_t universeId = 1;
};

struct DeviceConfig {
    std::string serialOverride;
    bool startWithoutHeadset = true; // register the HMD so SteamVR reports it
    int reconnectIntervalMs = 2000;
};

// Wearer detection. The Crystal carries a proximity sensor in the nose cavity.
// It is reported as one byte in every telemetry (0x31) report - offset 0x89 -
// and it is active-low: 0x01 when nothing is in front of it, 0x00 when the
// cavity is blocked. Verified by covering the sensor while the headset lay
// still: nothing else in the 1024-byte record changes with it.
struct DisplayLinkConfig {
    // On reconnect, wait for the headset's DisplayPort output to be enabled and lit before
    // reporting the HMD as present. Reporting early makes SteamVR re-initialise its display
    // path into a dark output and then abort its compositor.
    bool waitForLink = true;
    double waitForLinkSeconds = 10.0;
    // SteamVR's compositor aborts about five seconds after losing its DRM output and is not
    // respawned, so a reconnect cannot rescue the session. Asking SteamVR to restart turns a
    // wedged session into a clean one - but its behaviour differs with an executable
    // argument (one test produced a graceful shutdown, another was ignored), so this is off
    // by default rather than surprising anyone mid-session.
    bool restartOnLoss = false;
    double restartMinSeconds = 2.0;
};

struct BatteryConfig {
    // The headset reports its own charge percentage in the telemetry at 0x6D.
    // SteamVR shows it on the dashboard.
    bool enabled = true;
};

struct ProximityConfig {
    bool enabled = true;
    // How long sensor and eyes must both be clear before presence is dropped. Three seconds covers a
    // blink and a flag dip without leaving the panels lit for long after the headset is set down.
    double unwearSeconds = 3.0;
};

struct EyeTrackingConfig {
    // The Crystal carries a Tobii tracker that the headset only puts on the PC's USB bus when asked
    // over HID. Once present it speaks its own protocol and streams gaze at ~90 Hz. Published to
    // SteamVR through IVRDriverInput's eye tracking component, so overlay and foveated-rendering
    // consumers see it like any other headset's.
    bool enabled = true;
    // Wire stream id to subscribe to: 0x0505 "wearable". 0x0509 "wearable_foveated" needs a
    // calibration on the device first.
    int stream = 0x0505;
    // Measured with the beep-cued axis test: in the tracker's frame +X points to the wearer's
    // RIGHT, +Y up and +Z forward (looking left gave x=-0.30, looking right x=+0.50). OpenVR wants
    // X right, Y up, Z back, so only Z is flipped. The eye columns follow the same frame: 0x02 sits
    // at +X, so it is the right eye, and 0x08 the left.
    int signX = 1;
    int signY = 1;
    int signZ = -1;
    // Distance along the gaze direction at which to place the target point, metres. SteamVR
    // consumes a ray (origin + target), not a direction.
    double targetMeters = 1.0;
    // How often to ask the headset to expose the tracker while it is missing, milliseconds.
    int retryMs = 3000;
    // Only run the tracker while the headset is actually being worn. The tracker is a second USB
    // device with its own illumination, so leaving it powered on a desk is waste and heat. Off when
    // not worn also means off when SteamVR closes, because the reader stops with the driver.
    bool requireWorn = true;
    // Guard against a false "worn" reading: if the stream runs this long without ever seeing an
    // eye, the headset is not actually being worn (the nose-cavity sensor reports worn spuriously
    // when the headset lies on a desk). Seconds; 0 disables.
    int idleSuspendSeconds = 12;

    // Auto IPD, using Pimax's own algorithm as recovered from their EyeTrackingGuide assembly: step
    // the lens motors by 1 mm at a time, bounded to [58, 72] mm, until each pupil sits at the same
    // normalised position in its own sensor image (|(leftX-0.5)-(rightX-0.5)| <= 0.1). It centres
    // the pupils; it never measures a distance, which is why the eye-origin separation is irrelevant.
    // Runs only when the guide asks for it over the control socket: a guided, one-shot procedure. It must not
    // run continuously - the pupil's X position in the sensor image moves with gaze, so a glance
    // reads as asymmetry and the tuner walks the lenses to a limit.
    bool autoIpd = false;
    double autoIpdMinMm = 58.0;
    double autoIpdMaxMm = 72.0;
    double autoIpdStepMm = 1.0;
    int autoIpdIntervalMs = 100;
    double autoIpdTolerance = 0.05;
    // The pupil reading is only meaningful while the wearer fixates something, so the tuner refuses
    // to decide unless the gaze direction is steady to within this spread (unit-vector components).
    double autoIpdMaxGazeSpread = 0.08;
    // Measured on this unit: with the lenses squeezed to 58 mm the pupils read gLx=0.68 (>0.6) and
    // gRx=0.32 (<0.4), which their branches classify as "decrease" - the mirror of our naming. The
    // search direction is therefore inverted here rather than altering the algorithm.
    bool autoIpdInvert = false;
    // A tune that converged is remembered, together with the lens separation it measured. If the
    // hardware still reports that separation, the previous measurement is still true and the motors
    // do not need to run at all.
    bool autoIpdSkipIfUnchanged = true;
    double autoIpdSkipToleranceMm = 0.2;
};

struct ButtonConfig {
    // The headset's volume rocker, republished as HMD input components so it can
    // drive SteamVR bindings instead of only changing the headset's own volume.
    bool enabled = true;
    // Input component paths on the HMD container. SteamVR only binds paths it knows;
    // "/input/system/click" is the one it treats as the headset's system button,
    // which is what opens the dashboard.
    std::string upPath = "/input/system/click";
    std::string downPath = "/input/applicationmenu/click";
};

struct ControllerConfig {
    // The headset does all the controller tracking - its own XR2 runs the SLAM from
    // its cameras and relays each hand over HID, so enabling this publishes what the
    // device already measured. See docs/PROTOCOL.md "Controller reports".
    bool enabled = true;
    // The relayed pose is absolute in the headset's tracking world: this was measured
    // by rotating the headset 53 degrees and translating it a metre while a controller
    // lay still - the controller pose did not move (23 mm of drift, 1.6 degrees).
    // "world" uses it directly. "headset" would mean the pose is body-relative and
    // has to be composed with the HMD pose; kept as a switch so the opposite answer is
    // a config edit rather than a rewrite.
    std::string positionFrame = "world";
    // Yaw about the world's vertical axis, applied to the relayed *orientation* only.
    // Measured, not guessed: with two controllers held 1 m apart perpendicular to gaze,
    // their separation sat 98 degrees from the headset's right axis while staying level,
    // and the headings put the correction at +89 degrees. A yaw-only fix, which also
    // explains the models pointing sideways when the position was already correct. It must
    // not be applied to the position: doing so moved a correctly placed pair 90 degrees to
    // the wearer's left.
    // Yaw about the headset's vertical, applied to the relayed position before it is
    // composed with the headset pose. Measured: with the controllers in front of the
    // headset, SteamVR placed their midpoint 49 cm to the side with the pair arranged
    // front-to-back; rotating -90 degrees puts the midpoint ahead and the pair sideways,
    // which is the only rotation that satisfies both at once.
    float positionYawDeg = 82.0f;
    // Constant offset in metres, in the driver's world frame, applied after the yaw. This is
    // the difference between the device's tracking origin and the point the driver treats as
    // the world origin. Measured with a tape: controllers 30 cm in front of the headset and
    // 25 cm apart read 52.6 cm away and 15 cm to the side, and since the separation was
    // exact the error is a pure translation.
    // World-space anchor between the controllers' map frame and the headset's world frame.
    // The two are different frames: a controller's relayed position does not move when the
    // headset does, and the headset reports no position of its own in that map, so exactly one
    // constant is unknowable from the protocol. Measured by holding a controller against the
    // headset (see docs/CONTROLLERS.md) and pasted here. hasAnchor says whether it has been.
    bool hasAnchor = false;
    float anchorX = 0.0f;
    float anchorY = 0.0f;
    float anchorZ = 0.0f;
    float offsetX = -0.045f;
    float offsetY = 0.010f;
    float offsetZ = -0.269f;
    // The controller reports its IMU's attitude, not the body's. The factory calibration
    // carries the mount transform between them, per hand, and the two are exact mirrors -
    // which is why no single shared correction could work. Copied from
    // persist/pimax/private/controller/config/test_{0,1}/controller_params.json
    // ("ImuToDevice"), 4x4 row-major. Left: 88.42 deg about (+0.364,-0.878,-0.311);
    // right: 88.42 deg about (+0.364,+0.878,+0.311). The live device matches these values.
    float imuToDeviceLeft[16] = {0.15643f, 0.0f,     -0.98769f, -0.00773002f,
                                 -0.62157f, 0.77715f, -0.09845f, -0.02916813f,
                                 0.76758f,  0.62932f,  0.12157f,  0.01790485f,
                                 0.0f,      0.0f,      0.0f,      1.0f};
    float imuToDeviceRight[16] = {0.15643f, 0.0f,     0.98769f,  0.0056f,
                                  0.62157f, 0.77715f, -0.09845f, -0.0365f,
                                  -0.76758f, 0.62932f, 0.12157f,  0.0292f,
                                  0.0f,     0.0f,      0.0f,      1.0f};
    // A controller that stops reporting for this long is published as out of range
    // rather than left frozen mid-air.
    int lostMs = 800;
    // Window, in milliseconds, over which pose velocity is estimated. The relay delivers a
    // sample every ~3 ms carrying ~0.3 mm of SLAM noise, so differencing adjacent samples turns
    // that noise into fake velocity that SteamVR then extrapolates with.
    // 0 (the default) keeps the original single-interval behaviour. Measured on hardware: 0 ms
    // gives 0.63 mm of prediction error at an 11 ms horizon, 30 ms gives 0.35 mm - but under
    // acceleration a 30 ms window is ~2 mm stale, which the wearer feels, so smoothing the
    // derivative is the wrong trade. Available for experiments and for a truly still sensor.
    int velocityWindowMs = 0;
    // When false, velocities are published as zero, so SteamVR has nothing to extrapolate with
    // and the render model sits exactly on the tracked pose. Removes prediction buzz entirely at
    // the cost of up to one frame of lag while moving fast. Measured, not assumed - see
    // docs/CONTROLLERS.md.
    bool publishVelocity = true;
    // Controller type names. Pimax's own SteamVR driver uses these exact strings, so
    // SteamVR's controller models and hints match the hardware.
    // One controller type for both hands; Prop_ControllerRoleHint_Int32 says which.
    // The driver name in the prefix must match our own driver ("pimax"), not Pimax's
    // Windows one - SteamVR resolves "{driver}/input/..." against the driver that
    // registered the type, and a foreign name means no profile and no components.
    // Report the hardware as Valve Index controllers. SteamVR ships that profile and its
    // legacy bindings, so the dashboard, laser pointer and default bindings all work without
    // us authoring any binding files - which is what the reference driver achieves by
    // claiming to be Oculus Touch. The render model is still Pimax's own, set separately.
    // The headset converts its own pose before sending it; controller reports get no such
    // conversion (see PROTOCOL.md). With this false the controller pose is published exactly as
    // it arrives, which is the only way to see whether that asymmetry is real rather than
    // assumed. With it true the same 120 degree conversion the headset applies to itself is
    // applied here, putting controllers in the headset's frame.
    bool useImuToDevice = true;
    // Extra fixed rotation applied to the controller ATTITUDE only, in world space, selected by
    // name. Positions are untouched. This exists because the relayed controller attitude is in a
    // convention that the models do not share, and the candidates are 90-degree steps about a
    // world axis. Options: "none", "x90", "x-90", "y90", "y-90", "z90", "z-90", "x180", "y180",
    // "z180".
    std::string frameFix = "none";
    // A/B switches for the compositor abort. Splitting model and icons shows which of the two
    // uploads overflows the transfer ring. Purely cosmetic; tracking and inputs are untouched.
    bool genericModel = false;
    // Publish the capacitive touch bits. The sensors chatter at ~10-15 Hz while a control is
    // held, and each transition makes SteamVR re-evaluate the controller's component states.
    bool publishTouch = true;
    // Per-sample raw/published pose dump, about 4 lines per second per hand. Useful when the pose is
    // wrong and pure noise otherwise - it was unconditional, which filled users' logs with 7 lines a
    // second of numbers they cannot act on.
    bool debugPose = false;
    // Power the controllers off when SteamVR exits, and when SteamVR asks a controller to enter
    // standby (its "power off" UI action and the turnOffControllersTimeout setting). Off by
    // default: a powered-off controller needs its own button to come back.
    // How often the analog trigger/grip values are pushed. Clicks are boolean and always sent
    // immediately, so this changes only how smoothly an app sees travel - it is a knob for
    // measuring how much work input publishing creates inside SteamVR, not a functional limit.
    double analogRateHz = 125.0;
    bool powerOffOnExit = false;
    bool powerOffOnStandby = false;
    bool genericIcons = false;
    // Haptic pulses are forwarded to the controller's motor. The hardware has no frequency control -
    // amplitude (127 steps) and pulse length are all there is - so this only scales the amplitude an
    // app asked for. Zero disables the motor without changing anything else.
    float hapticScale = 1.0f;
    std::string typeLeft = "knuckles";
    std::string typeRight = "knuckles";
    std::string inputProfile = "{indexcontroller}/input/index_controller_profile.json";
};

struct AppConfig {
    std::string name = "Pimax Crystal OG";
    std::string modelNumber = "P3B";
    std::string manufacturer = "Pimax";
    std::string trackingSystem = "pimax";
    std::string renderModel = "generic_hmd";
    std::string inputProfile;
    double batteryLowHours = 0.0;
    DisplayConfig display;
    DistortionConfig distortion;
    TrackingConfig tracking;
    ChaperoneConfig chaperone;
    ProximityConfig proximity;
    EyeTrackingConfig eyeTracking;
    BatteryConfig battery;
    DisplayLinkConfig displayLink;
    ButtonConfig buttons;
    // The headset's DisplayPort sink, published to SteamVR. Meaning and defaults live with the
    // module that does the work (src/audio/AudioRouter.h) so the config and the runtime cannot
    // describe different things.
    audio::Settings audio;
    ControllerConfig controller;
    DeviceConfig device;
    LogLevel logLevel = LogLevel::Info;
};

// Crystal OG defaults, including the fitted lens curve measured from the
// Pimax compositor output (measurement data, attributed in docs/DISPLAY.md).
AppConfig defaults();

// Parses a config file over the defaults. Missing keys keep their default.
AppConfig load(const std::string &path, bool *loaded = nullptr);

// Standard search order. Returns an empty string when no file exists.
std::string findConfigFile(const std::string &driverRoot);

// The path of the configuration shipped with the driver, and of the user's
// override file. Either may be empty.
std::string shippedConfigPath(const std::string &driverRoot);
std::string userConfigPath();

// Loads defaults, then the shipped configuration, then the user override on
// top. This is what the driver and the tools should call: findConfigFile()
// returns whichever file exists first, so using it means a user override
// silently discards everything the shipped file contains.
AppConfig loadEffective(const std::string &driverRoot, bool *loaded = nullptr);

// Writes the effective configuration as JSON (used by pimax-probe --dump-config).
std::string toJson(const AppConfig &config);

// --- the dashboard's settings ---------------------------------------------------------------------
//
// **Every control in the settings panel that changes a persistent option goes through one of these.** They are
// the only writers of user config in the driver, and they always write the user layer - the file the loader
// reads over the shipped default - so a panel choice and a hand edit land in the same place.
//
// Adding a panel control that keeps state anywhere else (memory, a scratch file, a second JSON) is the bug this
// exists to prevent: the setting silently reverts at the next restart and nobody knows where it went.
//
// Each writes one key and leaves every other key in the file untouched. Deliberately not "save the whole
// AppConfig": a rewrite from the parsed struct drops anything this driver does not model.
bool setUserBool(const char *section, const char *key, bool value);
bool setUserNumber(const char *section, const char *key, double value);
bool setUserString(const char *section, const char *key, const std::string &value);

// What a panel setting currently resolves to, for the startup log line that makes them visible.
std::string describeUserSetting(const char *section, const char *key);

// Chaperone JSON (schema version 5) for Prop_DriverProvidedChaperoneJson_String.
std::string chaperoneJson(const AppConfig &config);

} // namespace pimax::config
