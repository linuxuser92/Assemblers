#include "Features.h"
#include "common.h"
#include "Config.h"
#include "Game.h"
#include "sdk/Actor.h"
#include "sdk/Level.h"
#include "sdk/Player.h"
#include "sdk/Types.h"

#include <algorithm>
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

    // Jesus state. The water surface is captured when the InWater flag first flips on, then
    // re-asserted after physics so gravity cannot pull the player under.
    bool s_jesusActive = false;
    uintptr_t s_jesusPlayer = 0;
    float s_jesusSurfaceY = 0.0f;

    // Health-mode Kill Aura. Writes are rate-limited and only applied to a living, in-range
    // entity so a bad health offset cannot be triggered on every tick.
    ULONGLONG s_killAuraLast = 0;
    uintptr_t s_killAuraTarget = 0;

    void ResetJesus()
    {
        s_jesusActive = false;
        s_jesusPlayer = 0;
        s_jesusSurfaceY = 0.0f;
    }

    void ApplyJesusPre(const Bedrock::Player& player, uintptr_t address)
    {
        const auto& s = Config::g_settings;
        // Fly owns the Y axis when both are enabled; mixing the two would fight every tick.
        if (!s.jesus || s.fly || !g_offsets.entityPosition || !g_offsets.entityInWater || !address)
        {
            ResetJesus();
            return;
        }

        bool inWater = false;
        Vec3 position{};
        if (!player.InWater(inWater) || !player.Position(position) ||
            !std::isfinite(position.y))
        {
            ResetJesus();
            return;
        }

        if (!inWater)
        {
            ResetJesus();
            return;
        }

        if (!s_jesusActive || s_jesusPlayer != address)
        {
            s_jesusSurfaceY = position.y + std::fabs(s.jesusHeight);
            Log("Jesus engaged at Y=%.2f (surface %.2f)", position.y, s_jesusSurfaceY);
        }
        s_jesusActive = true;
        s_jesusPlayer = address;

        // Treat the player as grounded while over water. This is safe even when No fall damage
        // already writes the same field, and avoids the sinking swim state.
        if (g_offsets.entityOnGround)
        {
            const bool grounded = true;
            WriteValue(address + g_offsets.entityOnGround, grounded);
        }

        // Remove downward velocity so the post-tick position hold is not fighting gravity.
        if (g_offsets.entityVelocity)
        {
            Vec3 velocity{};
            if (player.Velocity(velocity) && std::isfinite(velocity.y) && velocity.y < 0.0f)
            {
                velocity.y = 0.0f;
                WriteValue(address + g_offsets.entityVelocity, velocity);
            }
        }
    }

    void ApplyJesusPost(const Bedrock::Player& player, uintptr_t address)
    {
        const auto& s = Config::g_settings;
        if (!s.jesus || s.fly || !s_jesusActive || !g_offsets.entityPosition ||
            !address || address != s_jesusPlayer)
        {
            return;
        }

        Vec3 position{};
        if (!player.Position(position) || !std::isfinite(position.y)) return;

        position.y = s_jesusSurfaceY;
        WriteValue(address + g_offsets.entityPosition, position);

        // Re-assert grounded after the original tick as well; physics may have cleared it.
        if (g_offsets.entityOnGround)
        {
            const bool grounded = true;
            WriteValue(address + g_offsets.entityOnGround, grounded);
        }
    }

    void ApplyKillAura()
    {
        const auto& s = Config::g_settings;
        if (!s.killAura || !g_offsets.localPlayerPointer || !g_offsets.levelPointer ||
            !g_offsets.levelEntityList || !g_offsets.entityPosition || !g_offsets.entityHealth)
        {
            s_killAuraLast = 0;
            s_killAuraTarget = 0;
            return;
        }

        const uintptr_t local = Bedrock::Player::Local().Address();
        if (!local) return;

        const float cps = (std::min)((std::max)(1.0f, s.killAuraCps), 20.0f);
        const ULONGLONG interval = static_cast<ULONGLONG>(1000.0f / cps);
        const ULONGLONG now = GetTickCount64();
        if (s_killAuraLast && now - s_killAuraLast < interval) return;

        const float range = (std::min)((std::max)(0.5f, s.killAuraRange), 16.0f);
        const std::vector<EntityInfo> entities = g_game.Entities(range);

        const EntityInfo* best = nullptr;
        for (const EntityInfo& entity : entities)
        {
            if (entity.address == local || !entity.hasHealth || !(entity.health > 0.0f)) continue;
            if (entity.isPlayer ? !s.killAuraPlayers : !s.killAuraMobs) continue;
            if (!best || entity.distance < best->distance) best = &entity;
        }

        if (!best)
        {
            s_killAuraTarget = 0;
            return;
        }

        const float zero = 0.0f;
        if (!WriteValue(best->address + g_offsets.entityHealth, zero)) return;

        s_killAuraLast = now;
        if (s_killAuraTarget != best->address)
        {
            s_killAuraTarget = best->address;
            Log("Kill Aura: target 0x%llX dist %.2fm (health mode)",
                static_cast<unsigned long long>(best->address), best->distance);
        }
    }
}

void Features::ApplyTick()
{
    const auto& s = Config::g_settings;
    if (!s.fly && !s.jesus && s.speedMultiplier == 1.0f && !s.noFallDamage) return;

    const Bedrock::Player player = Bedrock::Player::Local();
    const uintptr_t address = player.Address();
    if (!address) return;

    ApplyJesusPre(player, address);

    // Fly no longer writes velocity. Speed multiplier remains a separate velocity feature.
    if (s.speedMultiplier != 1.0f && g_offsets.entityVelocity)
    {
        Vec3 velocity{};
        if (player.Velocity(velocity))
        {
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
    const Bedrock::Player player = Bedrock::Player::Local();
    const uintptr_t address = player.Address();

    // Jesus must run even when Fly is off; it holds the Y axis after physics.
    if (address) ApplyJesusPost(player, address);

    // Combat runs after physics so a health write is not immediately overwritten.
    ApplyKillAura();

    // Fly is position-only: it never needs EntityVelocity or an ability/CanFly flag.
    // Position is re-asserted after physics so gravity cannot cancel the climb.
    if (!s.fly || !g_offsets.entityPosition)
    {
        s_positionFlyActive = false;
        s_positionFlyLast = 0;
        return;
    }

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
        Log("Fly (position mode) engaged at Y=%.2f (offset 0x%llX)",
            position.y, static_cast<unsigned long long>(g_offsets.entityPosition));
    }

    const bool climb = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
    const bool descend = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (climb || descend)
    {
        // Use the magnitude so a negative configured speed still moves in the expected direction.
        const float step = std::fabs(s.flySpeed) * delta * 20.0f;
        s_positionFlyY += climb ? step : -step;
    }

    position.y = s_positionFlyY;
    if (std::isfinite(position.y))
        WriteValue(address + g_offsets.entityPosition, position);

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
