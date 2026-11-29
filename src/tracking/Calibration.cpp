// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "Calibration.h"

#include "common/Number.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

namespace pimax::calib {

namespace {

using Attributes = std::map<std::string, std::string>;

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

Attributes parseAttributes(const std::string &text) {
    Attributes out;
    size_t i = 0;
    while (i < text.size()) {
        const auto eq = text.find('=', i);
        if (eq == std::string::npos) {
            break;
        }
        auto keyEnd = eq;
        while (keyEnd > i && std::isspace(static_cast<unsigned char>(text[keyEnd - 1]))) {
            --keyEnd;
        }
        auto keyStart = keyEnd;
        while (keyStart > i && (std::isalnum(static_cast<unsigned char>(text[keyStart - 1])) ||
                                text[keyStart - 1] == '_' || text[keyStart - 1] == '-')) {
            --keyStart;
        }
        const std::string key = text.substr(keyStart, keyEnd - keyStart);
        const auto quote = text.find('"', eq);
        if (quote == std::string::npos) {
            break;
        }
        const auto close = text.find('"', quote + 1);
        if (close == std::string::npos) {
            break;
        }
        out[key] = text.substr(quote + 1, close - quote - 1);
        i = close + 1;
    }
    return out;
}

std::vector<double> numbers(const std::string &value) {
    std::vector<double> out;
    std::istringstream ss(value);
    double v = 0;
    while (ss >> v) {
        out.push_back(v);
    }
    return out;
}

std::string attr(const Attributes &a, const std::string &key, const std::string &fallback = {}) {
    const auto it = a.find(key);
    return it == a.end() ? fallback : it->second;
}

double attrNumber(const Attributes &a, const std::string &key, double fallback = 0.0) {
    const auto it = a.find(key);
    if (it == a.end()) {
        return fallback;
    }
    return pimax::parseDouble(it->second);
}

// Returns the contents of the first <tag ...>...</tag> block, or empty.
std::string block(const std::string &xml, const std::string &tag, size_t from, size_t *endOut) {
    const std::string open = "<" + tag;
    const std::string close = "</" + tag + ">";
    const auto start = xml.find(open, from);
    if (start == std::string::npos) {
        return {};
    }
    // Pimax writes several elements self-closing (<Calibration ... />). Return
    // that element as-is instead of looking for a close tag that never comes.
    const auto tagEnd = xml.find('>', start);
    if (tagEnd == std::string::npos) {
        return {};
    }
    if (tagEnd > start && xml[tagEnd - 1] == '/') {
        if (endOut) {
            *endOut = tagEnd + 1;
        }
        return xml.substr(start, tagEnd + 1 - start);
    }
    const auto stop = xml.find(close, start);
    if (stop == std::string::npos) {
        return {};
    }
    if (endOut) {
        *endOut = stop + close.size();
    }
    return xml.substr(start, stop - start);
}


void applyRig(const std::string &cameraBlock, Camera &camera) {
    const std::string rig = block(cameraBlock, "Rig", 0, nullptr);
    const Attributes attributes = parseAttributes(rig);
    const auto translation = numbers(attr(attributes, "translation"));
    if (translation.size() >= 3) {
        camera.translation = {translation[0], translation[1], translation[2]};
    }
    const auto rotation = numbers(attr(attributes, "rowMajorRotationMat"));
    if (rotation.size() >= 9) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                camera.rotation.m[r][c] = rotation[r * 3 + c];
            }
        }
    }
}

void applyImu(const std::string &xml, Imu &imu) {
    const std::string sf = block(xml, "SFConfig", 0, nullptr);
    if (sf.empty()) {
        return;
    }
    const std::string stateBlock = block(sf, "Stateinit", 0, nullptr);
    const Attributes state = parseAttributes(stateBlock);
    imu.movingAccelNoise = 0;
    imu.movingGyroNoise = 0;
    const auto set3 = [](const Attributes &a, const char *key, Vec3 &target) {
        const auto values = numbers(attr(a, key));
        if (values.size() >= 3) {
            target = {values[0], values[1], values[2]};
        }
    };
    set3(state, "aBias", imu.accelBias);
    set3(state, "wBias", imu.gyroBias);
    set3(state, "ka", imu.accelNoise);
    set3(state, "kg", imu.gyroNoise);
    set3(state, "ombc", imu.stateRotation);
    set3(state, "tbc", imu.stateTranslation);
    imu.delta = attrNumber(state, "delta", imu.delta);

    const std::string noiseBlock = block(sf, "IMUNoise", 0, nullptr);
    const Attributes noise = parseAttributes(noiseBlock);
    imu.movingAccelNoise = attrNumber(noise, "movingAccelNoise", 0);
    imu.movingGyroNoise = attrNumber(noise, "movingGyroNoise", 0);
    imu.stationaryAccelNoise = attrNumber(noise, "stationaryAccelNoise", 0);
    imu.stationaryGyroNoise = attrNumber(noise, "stationaryGyroNoise", 0);
}
} // namespace

bool loadXml(const std::string &path, DeviceCalibration &out, std::string &error) {
    const std::string xml = readFile(path);
    if (xml.empty()) {
        error = "file is empty or unreadable";
        return false;
    }
    const auto deviceStart = xml.find("<DeviceConfiguration");
    if (deviceStart == std::string::npos) {
        error = "no <DeviceConfiguration> element";
        return false;
    }
    const auto deviceTagEnd = xml.find('>', deviceStart);
    const Attributes deviceAttrs =
        parseAttributes(xml.substr(deviceStart, deviceTagEnd - deviceStart));
    out.deviceUid = attr(deviceAttrs, "deviceUID");
    out.calibrationVersion = attr(deviceAttrs, "pimax_calibration_version");
    out.calibrationDate = attr(deviceAttrs, "calibration_date");

    size_t cursor = deviceStart;
    while (true) {
        size_t blockEnd = 0;
        const std::string cameraBlock = block(xml, "Camera", cursor, &blockEnd);
        if (cameraBlock.empty()) {
            break;
        }
        Camera camera;
        const auto tagEnd = cameraBlock.find('>');
        const Attributes cameraAttrs =
            parseAttributes(cameraBlock.substr(0, tagEnd));
        camera.name = attr(cameraAttrs, "cam_name", attr(cameraAttrs, "name"));
        camera.id = static_cast<int>(attrNumber(cameraAttrs, "id", 0));

        const std::string calibration = block(cameraBlock, "Calibration", 0, nullptr);
        const Attributes c = parseAttributes(calibration);
        const auto size = numbers(attr(c, "size"));
        if (size.size() >= 2) {
            camera.width = static_cast<int>(size[0]);
            camera.height = static_cast<int>(size[1]);
        }
        const auto principal = numbers(attr(c, "principal_point"));
        if (principal.size() >= 2) {
            camera.cx = principal[0];
            camera.cy = principal[1];
        }
        const auto focal = numbers(attr(c, "focal_length"));
        if (focal.size() >= 2) {
            camera.fx = focal[0];
            camera.fy = focal[1];
        }
        camera.model = attr(c, "model", "FISHEYE_4_PARAMETERS");
        camera.radialDistortion = numbers(attr(c, "radial_distortion"));

        const std::string time = block(cameraBlock, "TimeAlignment", 0, nullptr);
        camera.timeAlignment = attrNumber(parseAttributes(time), "delta", 0.0);
        applyRig(cameraBlock, camera);

        out.cameras.push_back(camera);
        cursor = blockEnd;
    }
    applyImu(xml, out.imu);
    if (out.cameras.empty()) {
        error = "no <Camera> elements";
        return false;
    }
    return true;
}

void print(const DeviceCalibration &calibration) {
    std::printf("device uid      %s\n", calibration.deviceUid.c_str());
    std::printf("calibration     %s (%s)\n", calibration.calibrationVersion.c_str(),
                calibration.calibrationDate.c_str());
    std::printf("imu             delta=%.6f s  aBias=(%.4f %.4f %.4f) "
                "wBias=(%.4f %.4f %.4f)\n",
                calibration.imu.delta, calibration.imu.accelBias.x,
                calibration.imu.accelBias.y, calibration.imu.accelBias.z,
                calibration.imu.gyroBias.x, calibration.imu.gyroBias.y,
                calibration.imu.gyroBias.z);
    std::printf("imu noise       moving a=%.4f g=%.4f  stationary a=%.4f g=%.4f\n",
                calibration.imu.movingAccelNoise, calibration.imu.movingGyroNoise,
                calibration.imu.stationaryAccelNoise, calibration.imu.stationaryGyroNoise);
    for (const auto &cam : calibration.cameras) {
        std::printf("\ncamera %-16s id=%d %dx%d  fx=%.3f fy=%.3f cx=%.3f cy=%.3f\n",
                    cam.name.c_str(), cam.id, cam.width, cam.height, cam.fx, cam.fy,
                    cam.cx, cam.cy);
        std::printf("  model %s  k=", cam.model.c_str());
        for (double k : cam.radialDistortion) {
            std::printf("%.6f ", k);
        }
        std::printf("\n  t=(%.5f %.5f %.5f)  timeDelta=%.6f\n", cam.translation.x,
                    cam.translation.y, cam.translation.z, cam.timeAlignment);
        std::printf("  R=\n");
        for (int r = 0; r < 3; ++r) {
            std::printf("    % .6f % .6f % .6f\n", cam.rotation.m[r][0],
                        cam.rotation.m[r][1], cam.rotation.m[r][2]);
        }
    }
}

namespace {
const Camera *findCamera(const DeviceCalibration &calibration, const std::string &name) {
    for (const auto &camera : calibration.cameras) {
        if (camera.name == name) {
            return &camera;
        }
    }
    return nullptr;
}

double quatFromMatrix(double q[4], const Mat3 &r) {
    const double trace = r.m[0][0] + r.m[1][1] + r.m[2][2];
    if (trace > 0) {
        const double s = std::sqrt(trace + 1.0) * 2.0;
        q[0] = 0.25 * s;
        q[1] = (r.m[2][1] - r.m[1][2]) / s;
        q[2] = (r.m[0][2] - r.m[2][0]) / s;
        q[3] = (r.m[1][0] - r.m[0][1]) / s;
    } else if (r.m[0][0] > r.m[1][1] && r.m[0][0] > r.m[2][2]) {
        const double s = std::sqrt(1.0 + r.m[0][0] - r.m[1][1] - r.m[2][2]) * 2.0;
        q[0] = (r.m[2][1] - r.m[1][2]) / s;
        q[1] = 0.25 * s;
        q[2] = (r.m[0][1] + r.m[1][0]) / s;
        q[3] = (r.m[0][2] + r.m[2][0]) / s;
    } else if (r.m[1][1] > r.m[2][2]) {
        const double s = std::sqrt(1.0 + r.m[1][1] - r.m[0][0] - r.m[2][2]) * 2.0;
        q[0] = (r.m[0][2] - r.m[2][0]) / s;
        q[1] = (r.m[0][1] + r.m[1][0]) / s;
        q[2] = 0.25 * s;
        q[3] = (r.m[1][2] + r.m[2][1]) / s;
    } else {
        const double s = std::sqrt(1.0 + r.m[2][2] - r.m[0][0] - r.m[1][1]) * 2.0;
        q[0] = (r.m[1][0] - r.m[0][1]) / s;
        q[1] = (r.m[0][2] + r.m[2][0]) / s;
        q[2] = (r.m[1][2] + r.m[2][1]) / s;
        q[3] = 0.25 * s;
    }
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; ++i) {
        q[i] /= n;
    }
    return n;
}
} // namespace

std::string toBasaltYaml(const DeviceCalibration &calibration,
                         const std::vector<std::string> &cameraNames) {
    std::ostringstream out;
    out << "# Generated by pimax-probe from device_calibration.xml\n";
    out << "# Basalt multi-camera VIO calibration. T_imu_cam is the transform\n";
    out << "# from the camera frame to the IMU frame, taken from the factory Rig\n";
    out << "# block (verify sign/order on hardware).\n";
    out << "cam-calibration:\n";
    out << "  - cam_time_offset_ns: 0\n";
    out << "    vignette:\n";
    out << "      model_type: radial\n";
    out << "    T_imu_cam:\n";
    std::vector<const Camera *> cameras;
    for (const auto &name : cameraNames) {
        if (const Camera *cam = findCamera(calibration, name)) {
            cameras.push_back(cam);
            double q[4] = {1, 0, 0, 0};
            quatFromMatrix(q, cam->rotation);
            out << "      - [" << q[0] << ", " << q[1] << ", " << q[2] << ", " << q[3]
                << ", " << cam->translation.x << ", " << cam->translation.y << ", "
                << cam->translation.z << "]\n";
        }
    }
    out << "    intrinsics:\n";
    for (const Camera *cam : cameras) {
        out << "      - camera_type: kb4\n";
        out << "        resolution: [" << cam->width << ", " << cam->height << "]\n";
        out << "        intrinsics: [" << cam->fx << ", " << cam->fy << ", " << cam->cx
            << ", " << cam->cy << "]\n";
        out << "        distortion: [";
        for (size_t k = 0; k < 4; ++k) {
            out << (k < cam->radialDistortion.size() ? cam->radialDistortion[k] : 0.0);
            if (k < 3) out << ", ";
        }
        out << "]\n";
    }
    out << "\n# IMU noise (discrete-time figures shipped by Pimax).\n";
    out << "imu-noise:\n";
    out << "  accel: " << calibration.imu.movingAccelNoise << "\n";
    out << "  gyro: " << calibration.imu.movingGyroNoise << "\n";
    out << "  accel_bias: [" << calibration.imu.accelBias.x << ", "
        << calibration.imu.accelBias.y << ", " << calibration.imu.accelBias.z << "]\n";
    out << "  gyro_bias: [" << calibration.imu.gyroBias.x << ", "
        << calibration.imu.gyroBias.y << ", " << calibration.imu.gyroBias.z << "]\n";
    return out.str();
}

std::string toOpenCvYaml(const DeviceCalibration &calibration,
                         const std::vector<std::string> &cameraNames) {
    std::ostringstream out;
    out << "%YAML:1.0\n";
    out << "# Generated by pimax-probe from device_calibration.xml\n";
    out << "camera_model: \"kannala_brandt\"\n";
    for (size_t i = 0; i < cameraNames.size(); ++i) {
        const Camera *cam = findCamera(calibration, cameraNames[i]);
        if (!cam) {
            continue;
        }
        out << "cam" << i << ":\n";
        out << "  name: \"" << cam->name << "\"\n";
        out << "  resolution: [" << cam->width << ", " << cam->height << "]\n";
        out << "  K: [" << cam->fx << ", 0, " << cam->cx << ", 0, " << cam->fy << ", "
            << cam->cy << ", 0, 0, 1]\n";
        out << "  D: [";
        for (size_t k = 0; k < cam->radialDistortion.size(); ++k) {
            out << cam->radialDistortion[k];
            if (k + 1 < cam->radialDistortion.size()) out << ", ";
        }
        out << "]\n";
        double q[4] = {1, 0, 0, 0};
        quatFromMatrix(q, cam->rotation);
        out << "  q_cam_imu: [" << q[1] << ", " << q[2] << ", " << q[3] << ", " << q[0]
            << "]\n";
        out << "  t_cam_imu: [" << cam->translation.x << ", " << cam->translation.y << ", "
            << cam->translation.z << "]\n";
    }
    out << "imu:\n";
    out << "  delta: " << calibration.imu.delta << "\n";
    out << "  acc_n: " << calibration.imu.movingAccelNoise << "\n";
    out << "  gyr_n: " << calibration.imu.movingGyroNoise << "\n";
    return out.str();
}

bool writeFile(const std::string &path, const std::string &contents, std::string &error) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    out << contents;
    return true;
}

} // namespace pimax::calib
