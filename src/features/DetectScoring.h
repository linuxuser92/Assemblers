#pragma once

#include "sdk/Types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

// Pure heuristics used by AutoDetect. Keeping them free of Win32/game reads makes them
// unit-testable and stops false-positive rules drifting between scan paths.
namespace AutoDetectScore
{
    inline bool Finite(float value)
    {
        return std::isfinite(value);
    }

    inline bool IsPlausiblePlayerPosition(const Bedrock::Vec3& p)
    {
        if (!Finite(p.x) || !Finite(p.y) || !Finite(p.z)) return false;
        if (std::fabs(p.x) > 1000000.0f || std::fabs(p.z) > 1000000.0f) return false;
        if (p.y < -300.0f || p.y > 1200.0f) return false;
        // A real player is rarely exactly at the origin.
        if (std::fabs(p.x) < 0.01f && std::fabs(p.y) < 0.01f && std::fabs(p.z) < 0.01f)
            return false;
        return true;
    }

    inline bool IsSameVec3(const Bedrock::Vec3& a, const Bedrock::Vec3& b,
                           float epsilon = 0.001f)
    {
        return std::fabs(a.x - b.x) < epsilon &&
               std::fabs(a.y - b.y) < epsilon &&
               std::fabs(a.z - b.z) < epsilon;
    }

    inline bool IsPlausibleVelocity(const Bedrock::Vec3& v)
    {
        if (!Finite(v.x) || !Finite(v.y) || !Finite(v.z)) return false;
        return std::fabs(v.x) < 500.0f &&
               std::fabs(v.y) < 500.0f &&
               std::fabs(v.z) < 500.0f;
    }

    inline float MaxAbs(const Bedrock::Vec3& v)
    {
        float result = std::fabs(v.x);
        result = (std::max)(result, std::fabs(v.y));
        result = (std::max)(result, std::fabs(v.z));
        return result;
    }

    // Returns -1 when the candidate is implausible or too far from the supplied coordinates.
    // A higher score is a closer match; 1000 is an exact match.
    inline double PositionMatchScore(const Bedrock::Vec3& observed,
                                     const Bedrock::Vec3& expected,
                                     double maxDistance = 25.0)
    {
        if (!IsPlausiblePlayerPosition(observed) || !IsPlausiblePlayerPosition(expected))
            return -1.0;

        const double dx = static_cast<double>(observed.x) - expected.x;
        const double dy = static_cast<double>(observed.y) - expected.y;
        const double dz = static_cast<double>(observed.z) - expected.z;
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (distance > maxDistance) return -1.0;
        return 1000.0 - distance;
    }

    // A position offset must read the same plausible Vec3 twice in a row.
    inline double StablePositionScore(const Bedrock::Vec3& first,
                                      const Bedrock::Vec3& second)
    {
        if (!IsPlausiblePlayerPosition(first) || !IsSameVec3(first, second, 0.002f))
            return -1.0;

        const Bedrock::Vec3 delta{ second.x - first.x, second.y - first.y,
                                   second.z - first.z };
        return 100.0 - static_cast<double>(MaxAbs(delta));
    }

    // Bedrock players normally have 20 health; absorption/saturation can add a little more.
    // Reject 0, NaN, and obviously unrelated floats such as coordinates or timestamps.
    inline double HealthScore(float value)
    {
        if (!Finite(value) || value < 1.0f || value > 40.0f) return -1.0;
        return 100.0 - std::fabs(static_cast<double>(value) - 20.0) * 4.0;
    }

    // A jump changes vertical velocity first. Reject impossible per-frame deltas so a stale
    // or bogus offset cannot win by producing a huge score.
    inline double VelocityChangeScore(const Bedrock::Vec3& before,
                                      const Bedrock::Vec3& after)
    {
        if (!IsPlausibleVelocity(before) || !IsPlausibleVelocity(after)) return -1.0;

        const double dx = static_cast<double>(after.x) - before.x;
        const double dy = static_cast<double>(after.y) - before.y;
        const double dz = static_cast<double>(after.z) - before.z;
        if (std::fabs(dx) > 50.0 || std::fabs(dy) > 50.0 || std::fabs(dz) > 50.0)
            return -1.0;

        return std::fabs(dy) * 10.0 + std::fabs(dx) + std::fabs(dz);
    }

    // Walking changes X/Z smoothly. Score horizontal movement highest and penalise vertical
    // drift; teleports and stationary fields are rejected.
    inline double MovementPositionScore(const Bedrock::Vec3& before,
                                        const Bedrock::Vec3& after)
    {
        if (!IsPlausiblePlayerPosition(before) || !IsPlausiblePlayerPosition(after))
            return -1.0;

        const double dx = static_cast<double>(after.x) - before.x;
        const double dy = static_cast<double>(after.y) - before.y;
        const double dz = static_cast<double>(after.z) - before.z;
        const double horizontal = std::sqrt(dx * dx + dz * dz);
        if (horizontal < 0.005f && std::fabs(dy) < 0.005f) return -1.0;
        if (std::fabs(dx) > 10.0 || std::fabs(dy) > 10.0 || std::fabs(dz) > 10.0)
            return -1.0;

        return horizontal * 10.0 - std::fabs(dy) * 0.5;
    }

    // Requires the candidate list to actually contain the selected player. A list of random
    // plausible vectors is not enough to accept a Level guess.
    inline int LevelScore(int plausibleEntities, bool containsPlayer,
                          uintptr_t span, int stride)
    {
        if (stride != 8 && stride != 16) return -1;
        // Single-player worlds can contain only the local player, so one entity is enough
        // as long as it is the selected player.
        if (plausibleEntities < 1 || !containsPlayer) return -1;
        if (span < static_cast<uintptr_t>(stride)) return -1;
        if (span / static_cast<uintptr_t>(stride) > 4096) return -1;
        return plausibleEntities + 100;
    }

    // Row-major projection matching XMMatrix4Transform(before transpose). Returns -1 for
    // matrices that cannot project the player into the viewport.
    inline double ProjectionScore(const float* values, bool transposed,
                                  const Bedrock::Vec3& point,
                                  float viewportX, float viewportY, ImVec2& screen)
    {
        if (!values || viewportX <= 0.0f || viewportY <= 0.0f) return -1.0;
        if (!IsPlausiblePlayerPosition(point)) return -1.0;

        for (int i = 0; i < 16; ++i)
            if (!Finite(values[i]) || std::fabs(values[i]) > 1000000.0f) return -1.0;

        const auto at = [&](int row, int column) {
            return transposed ? values[column * 4 + row] : values[row * 4 + column];
        };

        const float clipX = point.x * at(0, 0) + point.y * at(1, 0) +
                            point.z * at(2, 0) + at(3, 0);
        const float clipY = point.x * at(0, 1) + point.y * at(1, 1) +
                            point.z * at(2, 1) + at(3, 1);
        const float clipW = point.x * at(0, 3) + point.y * at(1, 3) +
                            point.z * at(2, 3) + at(3, 3);
        if (!Finite(clipW) || clipW <= 0.0001f) return -1.0;

        const float ndcX = clipX / clipW;
        const float ndcY = clipY / clipW;
        if (!Finite(ndcX) || !Finite(ndcY)) return -1.0;
        if (ndcX < -1.5f || ndcX > 1.5f || ndcY < -1.5f || ndcY > 1.5f) return -1.0;

        screen.x = (ndcX * 0.5f + 0.5f) * viewportX;
        screen.y = (0.5f - ndcY * 0.5f) * viewportY;

        const double distance = std::sqrt(static_cast<double>(ndcX * ndcX + ndcY * ndcY));
        // Keep the original off-screen tolerance; a first-person player position can be
        // well away from the centre, but a bad matrix still scores much lower.
        if (distance > 1.5f) return -1.0;
        return 1.0 / (0.01 + distance);
    }
}
