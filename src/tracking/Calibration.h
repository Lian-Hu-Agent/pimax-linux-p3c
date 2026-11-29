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

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pimax::calib {

struct Mat3 {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
};

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

struct Camera {
    std::string name; // trackingA / trackingB / Pi-controllerA / Pi-controllerB
    int id = 0;
    int width = 0;
    int height = 0;
    double fx = 0, fy = 0, cx = 0, cy = 0;
    std::vector<double> radialDistortion; // FISHEYE_4_PARAMETERS: k1..k4
    std::string model;
    Mat3 rotation;        // rowMajorRotationMat, camera -> IMU as shipped
    Vec3 translation;     // metres
    double timeAlignment = 0.0;
};

struct Imu {
    Vec3 accelBias{};
    Vec3 gyroBias{};
    Vec3 accelNoise{};
    Vec3 gyroNoise{};
    Vec3 stateRotation{};
    Vec3 stateTranslation{};
    double delta = 0.002444;
    double movingAccelNoise = 0;
    double movingGyroNoise = 0;
    double stationaryAccelNoise = 0;
    double stationaryGyroNoise = 0;
};

struct DeviceCalibration {
    std::string deviceUid;
    std::string calibrationVersion;
    std::string calibrationDate;
    std::vector<Camera> cameras;
    Imu imu;
};

// Parses Pimax's device_calibration.xml (the factory calibration shipped in
// Runtime/slam/). Returns false with a reason when the file is unreadable or
// does not look like a Pimax calibration.
bool loadXml(const std::string &path, DeviceCalibration &out, std::string &error);

void print(const DeviceCalibration &calibration);

// Basalt (stereo/multi-camera VIO) YAML. `cameras` are the two tracking
// cameras by default; controller cameras can be requested explicitly.
std::string toBasaltYaml(const DeviceCalibration &calibration,
                         const std::vector<std::string> &cameraNames = {"trackingA",
                                                                        "trackingB"});

// OpenCV/Kalibr-style YAML with the Kannala-Brandt model, for ORB-SLAM3 or
// custom OpenCV pipelines.
std::string toOpenCvYaml(const DeviceCalibration &calibration,
                         const std::vector<std::string> &cameraNames = {"trackingA",
                                                                        "trackingB"});

bool writeFile(const std::string &path, const std::string &contents, std::string &error);

} // namespace pimax::calib
