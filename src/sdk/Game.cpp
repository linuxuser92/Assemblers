#include "Game.h"
#include "common.h"

#include "Actor.h"
#include "Camera.h"
#include "Level.h"
#include "Player.h"
#include "Types.h"

#include <algorithm>
#include <cctype>
#include <cmath>

Game g_game;

bool Game::Init()
{
    if (!g_gameBase || !g_gameSize)
    {
        Log("Game::Init failed: game module not located.");
        return false;
    }
    Log("Game::Init OK (base 0x%llX, size 0x%llX)",
        static_cast<unsigned long long>(g_gameBase), static_cast<unsigned long long>(g_gameSize));
    return true;
}

uintptr_t Game::Level() const
{
    return Bedrock::Level::Current().Address();
}

uintptr_t Game::LocalPlayer() const
{
    return Bedrock::Player::Local().Address();
}

Vec3 Game::LocalPosition() const
{
    Vec3 result{};
    Bedrock::Player::Local().Position(result);
    return result;
}

Vec3 Game::LocalVelocity() const
{
    Vec3 result{};
    Bedrock::Player::Local().Velocity(result);
    return result;
}

bool Game::ReadEntity(uintptr_t address, EntityInfo& out, Vec3 origin) const
{
    const Bedrock::Actor actor(address);
    if (!actor.Valid() || !CanRead(reinterpret_cast<const void*>(address), 0x1000)) return false;

    Vec3 pos{};
    if (!actor.Position(pos)) return false;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;

    out.address = address;
    out.position = pos;
    out.distance = origin.DistanceTo(pos);

    // Player filtering uses the configured PlayerVTable RVA inside the SDK wrapper.
    out.isPlayer = actor.IsPlayer();

    // Health is optional; health bars are skipped when this offset is missing.
    float health = 0.0f;
    if (actor.Health(health) && std::isfinite(health) && health >= 0.0f && health <= 1000.0f)
    {
        out.hasHealth = true;
        out.health = health;
    }

    // Name reading stays best-effort inside Actor::Name().
    std::string name;
    if (actor.Name(name) && !name.empty() &&
        std::isprint(static_cast<unsigned char>(name[0])))
    {
        out.name = name;
    }
    return true;
}

std::vector<EntityInfo> Game::Entities(float maxDistance) const
{
    std::vector<EntityInfo> result;
    const Bedrock::Level level = Bedrock::Level::Current();
    if (!level.Address()) return result;

    const Vec3 origin = LocalPosition();
    constexpr size_t kMaxEntities = 512;
    for (uintptr_t entity : level.Entities(kMaxEntities))
    {
        EntityInfo info;
        if (ReadEntity(entity, info, origin) && info.distance <= maxDistance)
            result.push_back(info);
    }
    return result;
}

bool Game::WorldToScreen(Vec3 world, ImVec2& out) const
{
    const Bedrock::Vec2 viewport{ m_viewportX, m_viewportY };
    return Bedrock::Camera::Current().WorldToScreen(world, viewport, out);
}
