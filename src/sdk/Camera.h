#pragma once

#include "Types.h"
#include "Offsets.h"

#include <DirectXMath.h>
#include <cstdint>

namespace Bedrock
{
    // Read-only wrapper around the camera/render context configured in BedrockMenu.ini.
    // It reuses the same matrix address and transpose settings as the ESP projection code.
    class Camera
    {
    public:
        explicit Camera(uintptr_t address = 0) : m_address(address) {}

        static Camera Current();

        uintptr_t Address() const { return m_address; }
        bool Valid() const;

        bool ViewProjection(DirectX::XMMATRIX& out) const;

        // Projects a world position into screen pixels using the supplied viewport size.
        bool WorldToScreen(const Vec3& world, const Vec2& viewport, Vec2& out) const;
        bool WorldToScreen(const Vec3& world, const Vec2& viewport, ImVec2& out) const;

    private:
        uintptr_t m_address = 0;
    };
}
