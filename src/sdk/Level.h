#pragma once

#include "Types.h"

#include <cstdint>
#include <vector>

namespace Bedrock
{
    // Read-only wrapper around the Level pointer configured in BedrockMenu.ini.
    class Level
    {
    public:
        explicit Level(uintptr_t address = 0) : m_address(address) {}

        static Level Current();

        uintptr_t Address() const { return m_address; }
        bool Valid() const;

        // The entity list is stored as { begin, end } pointers at levelEntityList.
        bool EntityBounds(uintptr_t& begin, uintptr_t& end) const;

        // Returns up to maxEntities Actor pointers. Bounded by the configured stride.
        std::vector<uintptr_t> Entities(size_t maxEntities = 512) const;

        // World time is optional; returns false when levelTime is not configured/readable.
        bool Time(float& out) const;

    private:
        uintptr_t m_address = 0;
    };
}
