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

#include <cmath>

namespace pimax {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;

    static Quat identity() { return {}; }

    Quat normalized() const {
        const float n = std::sqrt(x * x + y * y + z * z + w * w);
        if (n <= 1e-8f) {
            return identity();
        }
        return {x / n, y / n, z / n, w / n};
    }

    Quat conjugate() const { return {-x, -y, -z, w}; }

    static Quat fromAxisAngle(const Vec3 &axis, float radians) {
        const float n = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
        if (n <= 1e-8f) {
            return identity();
        }
        const float half = radians * 0.5f;
        const float s = std::sin(half) / n;
        return {axis.x * s, axis.y * s, axis.z * s, std::cos(half)};
    }

    static Quat fromYaw(float yawRadians) {
        return fromAxisAngle({0, 1, 0}, yawRadians);
    }

    // Hamilton product: (a * b) applies b first, then a.
    friend Quat operator*(const Quat &a, const Quat &b) {
        return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
    }

    Vec3 rotate(const Vec3 &v) const {
        // v' = q v q*
        const Vec3 u{x, y, z};
        const Vec3 t{2 * (u.y * v.z - u.z * v.y), 2 * (u.z * v.x - u.x * v.z),
                     2 * (u.x * v.y - u.y * v.x)};
        return {v.x + w * t.x + (u.y * t.z - u.z * t.y),
                v.y + w * t.y + (u.z * t.x - u.x * t.z),
                v.z + w * t.z + (u.x * t.y - u.y * t.x)};
    }

    // Heading around +Y for a Y-up tracking space, in radians.
    float yaw() const {
        const float siny = 2.0f * (w * y + x * z);
        const float cosy = 1.0f - 2.0f * (y * y + z * z);
        return std::atan2(siny, cosy);
    }

    // Rotate q forward in time by a body-frame angular velocity (rad/s).
    Quat integrateBodyRate(const Vec3 &omega, float dtSeconds) const {
        const float angle = std::sqrt(omega.x * omega.x + omega.y * omega.y +
                                      omega.z * omega.z) * dtSeconds;
        if (angle < 1e-9f) {
            return *this;
        }
        const float s = std::sin(angle * 0.5f) / (angle / dtSeconds);
        const Quat delta{omega.x * s, omega.y * s, omega.z * s, std::cos(angle * 0.5f)};
        return (*this * delta).normalized();
    }

    // Row-major 3x3 rotation matrix (active rotation, column vectors).
    void toMatrix3x3(float m[3][3]) const {
        const float xx = x * x, yy = y * y, zz = z * z;
        const float xy = x * y, xz = x * z, yz = y * z;
        const float wx = w * x, wy = w * y, wz = w * z;
        m[0][0] = 1 - 2 * (yy + zz);
        m[0][1] = 2 * (xy - wz);
        m[0][2] = 2 * (xz + wy);
        m[1][0] = 2 * (xy + wz);
        m[1][1] = 1 - 2 * (xx + zz);
        m[1][2] = 2 * (yz - wx);
        m[2][0] = 2 * (xz - wy);
        m[2][1] = 2 * (yz + wx);
        m[2][2] = 1 - 2 * (xx + yy);
    }

    // Change of basis: R' = C R C^T for a proper rotation matrix C that maps
    // device axes to OpenVR axes.
    Quat rebase(const float c[3][3]) const {
        float r[3][3];
        toMatrix3x3(r);
        float rc[3][3];
        float out[3][3];
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                rc[i][j] = 0;
                for (int k = 0; k < 3; ++k) {
                    rc[i][j] += c[i][k] * r[k][j];
                }
            }
        }
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                out[i][j] = 0;
                for (int k = 0; k < 3; ++k) {
                    out[i][j] += rc[i][k] * c[j][k]; // C^T = transpose
                }
            }
        }
        return fromMatrix3x3(out);
    }

    static Quat fromMatrix3x3(const float m[3][3]) {
        const float trace = m[0][0] + m[1][1] + m[2][2];
        Quat q;
        if (trace > 0.0f) {
            const float s = std::sqrt(trace + 1.0f) * 2.0f;
            q.w = 0.25f * s;
            q.x = (m[2][1] - m[1][2]) / s;
            q.y = (m[0][2] - m[2][0]) / s;
            q.z = (m[1][0] - m[0][1]) / s;
        } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
            const float s = std::sqrt(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2.0f;
            q.w = (m[2][1] - m[1][2]) / s;
            q.x = 0.25f * s;
            q.y = (m[0][1] + m[1][0]) / s;
            q.z = (m[0][2] + m[2][0]) / s;
        } else if (m[1][1] > m[2][2]) {
            const float s = std::sqrt(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2.0f;
            q.w = (m[0][2] - m[2][0]) / s;
            q.x = (m[0][1] + m[1][0]) / s;
            q.y = 0.25f * s;
            q.z = (m[1][2] + m[2][1]) / s;
        } else {
            const float s = std::sqrt(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2.0f;
            q.w = (m[1][0] - m[0][1]) / s;
            q.x = (m[0][2] + m[2][0]) / s;
            q.y = (m[1][2] + m[2][1]) / s;
            q.z = 0.25f * s;
        }
        return q.normalized();
    }
};

} // namespace pimax
