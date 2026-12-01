#include "Actor.h"

#include <cstring>

bool Bedrock::Actor::Valid() const
{
    return m_address && CanRead(reinterpret_cast<const void*>(m_address), sizeof(uintptr_t));
}

bool Bedrock::Actor::Position(Vec3& out) const
{
    out = {};
    return m_address && g_offsets.entityPosition &&
           ReadValue(m_address + g_offsets.entityPosition, out);
}

bool Bedrock::Actor::Velocity(Vec3& out) const
{
    out = {};
    return m_address && g_offsets.entityVelocity &&
           ReadValue(m_address + g_offsets.entityVelocity, out);
}

bool Bedrock::Actor::Health(float& out) const
{
    out = 0.0f;
    return m_address && g_offsets.entityHealth &&
           ReadValue(m_address + g_offsets.entityHealth, out);
}

bool Bedrock::Actor::Name(std::string& out) const
{
    out.clear();
    if (!m_address || !g_offsets.entityName) return false;

    char buffer[32] = {};
    uintptr_t namePtr = 0;

    if (ReadValue(m_address + g_offsets.entityName, namePtr) &&
        CanRead(reinterpret_cast<const void*>(namePtr), sizeof(buffer)))
    {
        // MSVC std::string long layout stores the character data at the pointer itself.
        std::memcpy(buffer, reinterpret_cast<const void*>(namePtr), sizeof(buffer) - 1);
    }
    else if (CanRead(reinterpret_cast<const void*>(m_address + g_offsets.entityName),
                     sizeof(buffer)))
    {
        std::memcpy(buffer, reinterpret_cast<const void*>(m_address + g_offsets.entityName),
                    sizeof(buffer) - 1);
    }

    buffer[sizeof(buffer) - 1] = '\0';
    if (!buffer[0]) return false;
    out = buffer;
    return true;
}

bool Bedrock::Actor::IsPlayer() const
{
    if (!m_address || !g_offsets.playerVTable) return false;

    uintptr_t vtable = 0;
    return ReadValue(m_address, vtable) &&
           vtable == Offsets::Absolute(g_offsets.playerVTable);
}

bool Bedrock::Actor::OnGround(bool& out) const
{
    out = false;
    return m_address && g_offsets.entityOnGround &&
           ReadValue(m_address + g_offsets.entityOnGround, out);
}

bool Bedrock::Actor::InWater(bool& out) const
{
    out = false;
    return m_address && g_offsets.entityInWater &&
           ReadValue(m_address + g_offsets.entityInWater, out);
}
