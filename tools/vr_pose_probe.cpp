// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
//
// Samples what SteamVR actually believes about each device, so driver work can be checked
// against the runtime instead of against the driver's own logs. Runs as a background app by
// default, or as a scene app (--scene) which is closer to a real title.
//
// Prints, per second: each device's pose, the separation between the controllers, and that
// separation expressed in the headset's own frame - which is what a known physical
// arrangement is compared against.
#include <openvr.h>

#include <cmath>
#include <ctime>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <numbers>

namespace {

struct P {
    double x = 0, y = 0, z = 0;
};

P sub(const P &a, const P &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot(const P &a, const P &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(const P &a) { return std::sqrt(dot(a, a)); }
P mul(const P &a, double k) { return {a.x * k, a.y * k, a.z * k}; }

// Rotate v by a quaternion (w,x,y,z).
P rotate(const vr::HmdQuaternion_t &q, const P &v) {
    const P u{q.x, q.y, q.z};
    const P t{2 * (u.y * v.z - u.z * v.y), 2 * (u.z * v.x - u.x * v.z),
              2 * (u.x * v.y - u.y * v.x)};
    return {v.x + q.w * t.x + (u.y * t.z - u.z * t.y),
            v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
            v.z + q.w * t.z + (u.x * t.y - u.y * t.x)};
}

vr::HmdQuaternion_t quatFromMatrix(const vr::HmdMatrix34_t &m) {
    vr::HmdQuaternion_t q{1, 0, 0, 0};
    const double tr = m.m[0][0] + m.m[1][1] + m.m[2][2];
    if (tr > 0.0) {
        const double s = std::sqrt(tr + 1.0) * 2.0;
        q.w = 0.25 * s;
        q.x = (m.m[2][1] - m.m[1][2]) / s;
        q.y = (m.m[0][2] - m.m[2][0]) / s;
        q.z = (m.m[1][0] - m.m[0][1]) / s;
    } else if (m.m[0][0] > m.m[1][1] && m.m[0][0] > m.m[2][2]) {
        const double s = std::sqrt(1.0 + m.m[0][0] - m.m[1][1] - m.m[2][2]) * 2.0;
        q.w = (m.m[2][1] - m.m[1][2]) / s;
        q.x = 0.25 * s;
        q.y = (m.m[0][1] + m.m[1][0]) / s;
        q.z = (m.m[0][2] + m.m[2][0]) / s;
    } else if (m.m[1][1] > m.m[2][2]) {
        const double s = std::sqrt(1.0 + m.m[1][1] - m.m[0][0] - m.m[2][2]) * 2.0;
        q.w = (m.m[0][2] - m.m[2][0]) / s;
        q.x = (m.m[0][1] + m.m[1][0]) / s;
        q.y = 0.25 * s;
        q.z = (m.m[1][2] + m.m[2][1]) / s;
    } else {
        const double s = std::sqrt(1.0 + m.m[2][2] - m.m[0][0] - m.m[1][1]) * 2.0;
        q.w = (m.m[1][0] - m.m[0][1]) / s;
        q.x = (m.m[0][2] + m.m[2][0]) / s;
        q.y = (m.m[1][2] + m.m[2][1]) / s;
        q.z = 0.25 * s;
    }
    return q;
}

} // namespace

int main(int argc, char **argv) {
    bool scene = false;
    bool motion = false;
    bool frame = false;
    bool trace = false;
    const char *tracePath = nullptr;
    double seconds = 6.0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--scene") == 0) scene = true;
        else if (std::strcmp(argv[i], "--motion") == 0) motion = true;
        else if (std::strcmp(argv[i], "--trace") == 0 && i + 2 < argc) {
            trace = true;
            tracePath = argv[++i];
        }
        else if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) seconds = atof(argv[++i]);
        else if (std::strcmp(argv[i], "--frame") == 0) frame = true;
    }

    vr::EVRInitError err = vr::VRInitError_None;
    vr::IVRSystem *sys = vr::VR_Init(&err, scene ? vr::VRApplication_Scene
                                                 : vr::VRApplication_Background);
    if (sys == nullptr) {
        std::printf("VR_Init failed: %d\n", static_cast<int>(err));
        return 1;
    }

    uint32_t hmd = vr::k_unTrackedDeviceIndexInvalid;
    uint32_t left = vr::k_unTrackedDeviceIndexInvalid;
    uint32_t right = vr::k_unTrackedDeviceIndexInvalid;
    for (uint32_t d = 0; d < vr::k_unMaxTrackedDeviceCount; ++d) {
        switch (sys->GetTrackedDeviceClass(d)) {
            case vr::TrackedDeviceClass_HMD: hmd = d; break;
            case vr::TrackedDeviceClass_Controller: {
                const auto role = sys->GetControllerRoleForTrackedDeviceIndex(d);
                if (role == vr::TrackedControllerRole_LeftHand) left = d;
                if (role == vr::TrackedControllerRole_RightHand) right = d;
                break;
            }
            default: break;
        }
    }
    std::printf("devices: hmd=%u left=%u right=%u (scene=%d)\n", hmd, left, right, scene ? 1 : 0);

    if (frame) {
        // What SteamVR believes the floor is, relative to its standing universe. A pure Y
        // translation means the universe is upright and only the floor height is set; any
        // rotation here means SteamVR is carrying a tilted room, independent of the driver.
        const vr::HmdMatrix34_t st = sys->GetSeatedZeroPoseToStandingAbsoluteTrackingPose();
        const float m00 = st.m[0][0], m01 = st.m[0][1], m02 = st.m[0][2];
        const float m10 = st.m[1][0], m11 = st.m[1][1], m12 = st.m[1][2];
        const float m20 = st.m[2][0], m21 = st.m[2][1], m22 = st.m[2][2];
        const float trace3 = m00 + m11 + m22;
        const float angle = std::acos(std::fmax(-1.0f, std::fmin(1.0f, (trace3 - 1.0f) * 0.5f)));
        const float ax = m21 - m12, ay = m02 - m20, az = m10 - m01;
        const float norm = std::sqrt(ax * ax + ay * ay + az * az);
        std::printf("seated->standing rotation: %.3f deg about (%.3f %.3f %.3f)\n",
                    angle * static_cast<float>(180.0 / std::numbers::pi), norm > 1e-6f ? ax / norm : 0.0f,
                    norm > 1e-6f ? ay / norm : 0.0f, norm > 1e-6f ? az / norm : 0.0f);
        std::printf("seated->standing translation: (%.3f %.3f %.3f)\n", st.m[0][3], st.m[1][3],
                    st.m[2][3]);

        vr::TrackedDevicePose_t ps[vr::k_unMaxTrackedDeviceCount] = {};
        vr::TrackedDevicePose_t pc[vr::k_unMaxTrackedDeviceCount] = {};
        sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0.0f, ps,
                                            vr::k_unMaxTrackedDeviceCount);
        sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseSeated, 0.0f, pc,
                                            vr::k_unMaxTrackedDeviceCount);
        const auto &a = ps[hmd].mDeviceToAbsoluteTracking;
        const auto &b = pc[hmd].mDeviceToAbsoluteTracking;
        std::printf("hmd standing: (%.3f %.3f %.3f)  seated: (%.3f %.3f %.3f)\n", a.m[0][3],
                    a.m[1][3], a.m[2][3], b.m[0][3], b.m[1][3], b.m[2][3]);
        if (vr::VRChaperone() != nullptr) {
            vr::HmdQuad_t quad{};
            if (vr::VRChaperone()->GetPlayAreaRect(&quad)) {
                std::printf("play area corners (standing):");
                for (int i = 0; i < 4; ++i) {
                    std::printf(" (%.2f %.2f %.2f)", quad.vCorners[i].v[0],
                                quad.vCorners[i].v[1], quad.vCorners[i].v[2]);
                }
                std::printf("\n");
            }
            std::printf("play area size: %.2f x %.2f\n",
                        vr::VRChaperone()->GetPlayAreaSize(nullptr, nullptr) ? 0.0f : 0.0f, 0.0f);
        }
    }

    vr::TrackedDevicePose_t lastPoses[vr::k_unMaxTrackedDeviceCount] = {};
    std::vector<P> hmdPos, leftPos, rightPos;
    vr::HmdQuaternion_t hmdQ{1, 0, 0, 0};
    int validFrames = 0;
    const int frames = static_cast<int>(seconds * 90.0);
    for (int f = 0; f < frames; ++f) {
        vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
        sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0.0f, poses,
                                            vr::k_unMaxTrackedDeviceCount);
        for (uint32_t d = 0; d < vr::k_unMaxTrackedDeviceCount; ++d) lastPoses[d] = poses[d];
        const auto &h = poses[hmd];
        const auto &l = poses[left];
        const auto &r = poses[right];
        if (trace && (f % 45) == 0 && h.bPoseIsValid && l.bPoseIsValid && r.bPoseIsValid) {
            const vr::HmdQuaternion_t qi{hmdQ.w, -hmdQ.x, -hmdQ.y, -hmdQ.z};
            const P hp{h.mDeviceToAbsoluteTracking.m[0][3], h.mDeviceToAbsoluteTracking.m[1][3],
                       h.mDeviceToAbsoluteTracking.m[2][3]};
            const P lp{l.mDeviceToAbsoluteTracking.m[0][3], l.mDeviceToAbsoluteTracking.m[1][3],
                       l.mDeviceToAbsoluteTracking.m[2][3]};
            const P rp{r.mDeviceToAbsoluteTracking.m[0][3], r.mDeviceToAbsoluteTracking.m[1][3],
                       r.mDeviceToAbsoluteTracking.m[2][3]};
            const P ll = rotate(qi, sub(lp, hp));
            const P rr = rotate(qi, sub(rp, hp));
            if (FILE *fp = std::fopen(tracePath, "a")) {
                std::fprintf(fp, "%.2f %.4f %.4f %.4f %.4f %.4f %.4f\n", f / 90.0, ll.x, ll.y,
                             ll.z, rr.x, rr.y, rr.z);
                std::fclose(fp);
            }
        }
        if (h.bPoseIsValid && l.bPoseIsValid && r.bPoseIsValid) {
            ++validFrames;
            hmdQ = quatFromMatrix(h.mDeviceToAbsoluteTracking);
            hmdPos.push_back({h.mDeviceToAbsoluteTracking.m[0][3],
                              h.mDeviceToAbsoluteTracking.m[1][3],
                              h.mDeviceToAbsoluteTracking.m[2][3]});
            leftPos.push_back({l.mDeviceToAbsoluteTracking.m[0][3],
                               l.mDeviceToAbsoluteTracking.m[1][3],
                               l.mDeviceToAbsoluteTracking.m[2][3]});
            rightPos.push_back({r.mDeviceToAbsoluteTracking.m[0][3],
                                r.mDeviceToAbsoluteTracking.m[1][3],
                                r.mDeviceToAbsoluteTracking.m[2][3]});
        }
        vr::VREvent_t ev;
        while (sys->PollNextEvent(&ev, sizeof(ev))) {
        }
        usleep(11000);
    }

    std::printf("valid frames: %d of %d\n", validFrames, frames);
    std::printf("hmd   valid=%d pos=(%7.3f %7.3f %7.3f)\n", lastPoses[hmd].bPoseIsValid ? 1 : 0,
                lastPoses[hmd].mDeviceToAbsoluteTracking.m[0][3],
                lastPoses[hmd].mDeviceToAbsoluteTracking.m[1][3],
                lastPoses[hmd].mDeviceToAbsoluteTracking.m[2][3]);
    std::printf("left  valid=%d pos=(%7.3f %7.3f %7.3f)\n", lastPoses[left].bPoseIsValid ? 1 : 0,
                lastPoses[left].mDeviceToAbsoluteTracking.m[0][3],
                lastPoses[left].mDeviceToAbsoluteTracking.m[1][3],
                lastPoses[left].mDeviceToAbsoluteTracking.m[2][3]);
    std::printf("right valid=%d pos=(%7.3f %7.3f %7.3f)\n", lastPoses[right].bPoseIsValid ? 1 : 0,
                lastPoses[right].mDeviceToAbsoluteTracking.m[0][3],
                lastPoses[right].mDeviceToAbsoluteTracking.m[1][3],
                lastPoses[right].mDeviceToAbsoluteTracking.m[2][3]);

    if (!leftPos.empty()) {
        P sepMean{0, 0, 0}, midMean{0, 0, 0};
        for (size_t i = 0; i < leftPos.size(); ++i) {
            const P s = sub(rightPos[i], leftPos[i]);
            const P m = mul({(leftPos[i].x + rightPos[i].x) * 0.5,
                             (leftPos[i].y + rightPos[i].y) * 0.5,
                             (leftPos[i].z + rightPos[i].z) * 0.5},
                            1.0);
            sepMean.x += s.x; sepMean.y += s.y; sepMean.z += s.z;
            midMean.x += m.x; midMean.y += m.y; midMean.z += m.z;
        }
        const double n = static_cast<double>(leftPos.size());
        sepMean = mul(sepMean, 1.0 / n);
        midMean = mul(midMean, 1.0 / n);
        const P hmdMean = hmdPos.back();
        // Express both in the headset's frame, which is what the physical arrangement is
        // described in: "in front of me", "to my sides", "level".
        const vr::HmdQuaternion_t inv{hmdQ.w, -hmdQ.x, -hmdQ.y, -hmdQ.z};
        const P sepLocal = rotate(inv, sepMean);
        const P midLocal = rotate(inv, sub(midMean, hmdMean));
        if (motion && leftPos.size() > 20) {
        // Displacement between the first and last tenth of the run, expressed in the
        // headset's frame. The wearer moves one controller in a direction they can name, so
        // this measures the mapping instead of inferring it from a static arrangement.
        const size_t n = leftPos.size() / 10;
        P l0{0, 0, 0}, l1{0, 0, 0}, r0{0, 0, 0}, r1{0, 0, 0};
        for (size_t i = 0; i < n; ++i) {
            l0.x += leftPos[i].x; l0.y += leftPos[i].y; l0.z += leftPos[i].z;
            r0.x += rightPos[i].x; r0.y += rightPos[i].y; r0.z += rightPos[i].z;
        }
        for (size_t i = leftPos.size() - n; i < leftPos.size(); ++i) {
            l1.x += leftPos[i].x; l1.y += leftPos[i].y; l1.z += leftPos[i].z;
            r1.x += rightPos[i].x; r1.y += rightPos[i].y; r1.z += rightPos[i].z;
        }
        const double inv_n = 1.0 / static_cast<double>(n);
        l0 = mul(l0, inv_n); l1 = mul(l1, inv_n);
        r0 = mul(r0, inv_n); r1 = mul(r1, inv_n);
        const vr::HmdQuaternion_t qi{hmdQ.w, -hmdQ.x, -hmdQ.y, -hmdQ.z};
        const P dl = rotate(qi, sub(l1, l0));
        const P dr = rotate(qi, sub(r1, r0));
        std::printf("left  moved (headset frame) = (%7.3f %7.3f %7.3f)  |d| = %.3f m\n", dl.x,
                    dl.y, dl.z, len(dl));
        std::printf("right moved (headset frame) = (%7.3f %7.3f %7.3f)  |d| = %.3f m\n", dr.x,
                    dr.y, dr.z, len(dr));
        std::printf("   (x = your right, y = up, -z = straight ahead)\n");
    }
    {
        const auto hq = quatFromMatrix(lastPoses[hmd].mDeviceToAbsoluteTracking);
        const P hx = rotate(hq, P{1, 0, 0});
        const P hy = rotate(hq, P{0, 1, 0});
        const P hz = rotate(hq, P{0, 0, 1});
        std::printf("hmd axes: +X=(%6.3f %6.3f %6.3f) +Y=(%6.3f %6.3f %6.3f) "
                    "+Z=(%6.3f %6.3f %6.3f)\n", hx.x, hx.y, hx.z, hy.x, hy.y, hy.z, hz.x,
                    hz.y, hz.z);
    }
    // Report each controller's own axes in world space. Their physical orientation is known
    // (lying upside down), so this tests the orientation mapping without the wearer having
    // to move anything or name a direction.
    for (int which = 0; which < 2; ++which) {
        const uint32_t d = which == 0 ? left : right;
        const auto q = quatFromMatrix(lastPoses[d].mDeviceToAbsoluteTracking);
        const P ax = rotate(q, P{1, 0, 0});
        const P ay = rotate(q, P{0, 1, 0});
        const P az = rotate(q, P{0, 0, 1});
        std::printf("%s axes: local+X=(%6.3f %6.3f %6.3f) +Y=(%6.3f %6.3f %6.3f) "
                    "+Z=(%6.3f %6.3f %6.3f)\n",
                    which == 0 ? "left " : "right", ax.x, ax.y, ax.z, ay.x, ay.y, ay.z, az.x,
                    az.y, az.z);
    }
    std::printf("separation (world)  = (%7.3f %7.3f %7.3f)  |s| = %.3f m\n", sepMean.x,
                    sepMean.y, sepMean.z, len(sepMean));
        std::printf("separation (headset)= (%7.3f %7.3f %7.3f)   -> x=sideways y=up -z=ahead\n",
                    sepLocal.x, sepLocal.y, sepLocal.z);
        std::printf("midpoint   (headset)= (%7.3f %7.3f %7.3f)  |d| = %.3f m\n", midLocal.x,
                    midLocal.y, midLocal.z, len(midLocal));
    }

    vr::VR_Shutdown();
    return 0;
}
