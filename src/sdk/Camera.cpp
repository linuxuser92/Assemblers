#include "Camera.h"

#include <cmath>
#include <cstring>

Bedrock::Camera Bedrock::Camera::Current()
{
    uintptr_t address = 0;
    if (!g_offsets.cameraPointer) return Camera(0);

    // Some builds store the pointer at the configured address; others store the struct inline.
    if (ReadValue(g_offsets.cameraPointer, address) && address) return Camera(address);
    if (CanRead(reinterpret_cast<const void*>(g_offsets.cameraPointer), sizeof(uintptr_t)))
        return Camera(g_offsets.cameraPointer);
    return Camera(0);
}

bool Bedrock::Camera::Valid() const
{
    return m_address && CanRead(reinterpret_cast<const void*>(m_address), sizeof(uintptr_t));
}

bool Bedrock::Camera::ViewProjection(DirectX::XMMATRIX& out) const
{
    out = DirectX::XMMatrixIdentity();
    if (!m_address || !g_offsets.viewProj) return false;

    const uintptr_t matrixAddress = m_address + g_offsets.viewProj;
    if (!CanRead(reinterpret_cast<const void*>(matrixAddress), 64)) return false;

    DirectX::XMMATRIX raw = DirectX::XMMatrixIdentity();
    std::memcpy(&raw, reinterpret_cast<const void*>(matrixAddress), 64);
    out = g_offsets.matrixTransposed ? DirectX::XMMatrixTranspose(raw) : raw;
    return true;
}

bool Bedrock::Camera::WorldToScreen(const Vec3& world, const Vec2& viewport, Vec2& out) const
{
    out = {};
    DirectX::XMMATRIX viewProj;
    if (!ViewProjection(viewProj)) return false;

    const DirectX::XMVECTOR clip = DirectX::XMVector4Transform(
        DirectX::XMVectorSet(world.x, world.y, world.z, 1.0f), viewProj);

    const float w = DirectX::XMVectorGetW(clip);
    if (w <= 0.0001f || !std::isfinite(w)) return false;

    const float ndcX = DirectX::XMVectorGetX(clip) / w;
    const float ndcY = DirectX::XMVectorGetY(clip) / w;
    if (!std::isfinite(ndcX) || !std::isfinite(ndcY)) return false;

    out.x = (ndcX * 0.5f + 0.5f) * viewport.x;
    out.y = (0.5f - ndcY * 0.5f) * viewport.y;
    return true;
}

bool Bedrock::Camera::WorldToScreen(const Vec3& world, const Vec2& viewport, ImVec2& out) const
{
    Vec2 projected;
    if (!WorldToScreen(world, viewport, projected)) return false;
    out.x = projected.x;
    out.y = projected.y;
    return true;
}
