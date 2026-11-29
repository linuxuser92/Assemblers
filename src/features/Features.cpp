#include "Features.h"
#include "common.h"
#include "Config.h"
#include "Game.h"
#include "sdk/Actor.h"
#include "sdk/Level.h"
#include "sdk/Player.h"
#include "sdk/Types.h"

#include <cmath>
#include <cstring>

namespace
{
    bool CanWrite(uintptr_t address, size_t size);

    // Safe reads now come from the SDK wrapper instead of being duplicated here.
    using Bedrock::ReadValue;

    template <typename T>
    bool WriteValue(uintptr_t address, const T& value)
    {
        if (!CanWrite(address, sizeof(T))) return false;
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(T));
        return true;
    }

    bool CanWrite(uintptr_t address, size_t size)
    {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof(mbi))) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD writable = PAGE_READWRITE | PAGE_WRITECOPY |
                               PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        return (mbi.Protect & writable) != 0 && address + size <=
               reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    }

    // Position-mode fly state. We track our own Y instead of adding to the physics-updated
    // position, so a held Space jump impulse cannot push the player above the target.
    bool s_positionFlyActive = false;
    uintptr_t s_positionFlyPlayer = 0;
    float s_positionFlyY = 0.0f;
    ULONGLONG s_positionFlyLast = 0;
}

void Features::ApplyTick()
{
    const auto& s = Config::g_settings;
    if (!s.fly && s.speedMultiplier == 1.0f && !s.noFallDamage) return;

    const Bedrock::Player player = Bedrock::Player::Local();
    const uintptr_t address = player.Address();
    if (!address) return;

    const bool jumpHeld = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;

    if ((s.fly || s.speedMultiplier != 1.0f) && g_offsets.entityVelocity)
    {
        Vec3 velocity{};
        if (player.Velocity(velocity))
        {
            // UI says "hold jump": only override vertical velocity while Space is down.
            // Use the magnitude so a negative configured speed still climbs.
            if (s.fly && jumpHeld) velocity.y = std::fabs(s.flySpeed);
            velocity.x *= s.speedMultiplier;
            velocity.z *= s.speedMultiplier;
            if (std::isfinite(velocity.x) && std::isfinite(velocity.y) && std::isfinite(velocity.z))
                WriteValue(address + g_offsets.entityVelocity, velocity);
        }
    }
    if (s.noFallDamage && g_offsets.entityOnGround)
    {
        const bool grounded = true;
        WriteValue(address + g_offsets.entityOnGround, grounded);
    }
}

void Features::ApplyTickPost()
{
    const auto& s = Config::g_settings;

    // Position mode is only used when velocity mode is unavailable. Velocity writes must stay
    // in ApplyTick (before physics); position writes must happen after physics.
    if (!s.fly || g_offsets.entityVelocity || !g_offsets.entityPosition)
    {
        s_positionFlyActive = false;
        s_positionFlyLast = 0;
        return;
    }

    const Bedrock::Player player = Bedrock::Player::Local();
    const uintptr_t address = player.Address();
    if (!address) return;

    Vec3 position{};
    if (!player.Position(position) || !std::isfinite(position.y)) return;

    const ULONGLONG now = GetTickCount64();
    float delta = 0.0f;
    if (s_positionFlyActive && s_positionFlyPlayer == address && s_positionFlyLast)
    {
        delta = static_cast<float>(now - s_positionFlyLast) / 1000.0f;
        if (delta > 0.1f) delta = 0.1f; // clamp after a stall / tab switch
    }
    else
    {
        s_positionFlyY = position.y;
        Log("Fly position mode engaged at Y=%.2f (offset 0x%llX)",
            position.y, static_cast<unsigned long long>(g_offsets.entityPosition));
    }

    if ((GetAsyncKeyState(VK_SPACE) & 0x8000) != 0)
    {
        // Use the magnitude so a negative configured speed still climbs while Space is held.
        s_positionFlyY += std::fabs(s.flySpeed) * delta * 20.0f;
    }

    position.y = s_positionFlyY;
    if (std::isfinite(position.y)) WriteValue(address, position);

    s_positionFlyActive = true;
    s_positionFlyPlayer = address;
    s_positionFlyLast = now;
}

void Features::ApplyWorld()
{
    const auto& s = Config::g_settings;

    if (g_offsets.gammaAddress && s.fullbright)
    {
        const float value = s.brightness;
        WriteValue(g_offsets.gammaAddress, value);
    }

    const Bedrock::Level level = Bedrock::Level::Current();
    if (level.Address() && g_offsets.levelTime && s.setTime)
    {
        const float value = s.timeOfDay;
        WriteValue(level.Address() + g_offsets.levelTime, value);
    }
}

void Features::Restore()
{
    // Values are only written while their feature is enabled, so there is nothing persistent
    // to restore. This hook exists for future patches that need cleanup on unload.
}
