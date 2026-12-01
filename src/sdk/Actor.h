#pragma once

#include "Types.h"
#include "Offsets.h"

#include <cstdint>
#include <string>

namespace Bedrock
{
    // Read-only wrapper around an Actor/Entity pointer. All field locations come from
    // Offsets, so no version-specific address is baked into this class.
    class Actor
    {
    public:
        explicit Actor(uintptr_t address = 0) : m_address(address) {}

        uintptr_t Address() const { return m_address; }
        bool Valid() const;

        bool Position(Vec3& out) const;
        bool Velocity(Vec3& out) const;
        bool Health(float& out) const;
        bool Name(std::string& out) const;
        bool IsPlayer() const;
        bool OnGround(bool& out) const;
        bool InWater(bool& out) const;

    protected:
        uintptr_t m_address = 0;
    };
}
