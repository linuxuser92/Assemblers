#pragma once

#include "common.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

// Lightweight Bedrock-style value types. These are intentionally plain structs so they can
// be memcpy'd from game memory without relying on undocumented constructors or vtables.
namespace Bedrock
{
    struct Vec2
    {
        float x = 0.0f;
        float y = 0.0f;

        Vec2() = default;
        Vec2(float x, float y) : x(x), y(y) {}
    };

    struct Vec3
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;

        Vec3() = default;
        Vec3(float x, float y, float z) : x(x), y(y), z(z) {}

        float Length() const;
        float DistanceTo(const Vec3& other) const;
        Vec3 Normalized() const;
    };

    struct AABB
    {
        Vec3 min;
        Vec3 max;

        bool Contains(const Vec3& point) const;
    };

    enum class GameMode : uint8_t
    {
        Survival = 0,
        Creative = 1,
        Adventure = 2,
        Spectator = 3
    };

    // All wrappers use these helpers. They never assume an address is valid.
    template <typename T>
    bool ReadValue(uintptr_t address, T& out)
    {
        if (!address || !CanRead(reinterpret_cast<const void*>(address), sizeof(T))) return false;
        std::memcpy(&out, reinterpret_cast<const void*>(address), sizeof(T));
        return true;
    }
}
