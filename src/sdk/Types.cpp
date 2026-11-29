#include "Types.h"

#include <cmath>

float Bedrock::Vec3::Length() const
{
    return std::sqrt(x * x + y * y + z * z);
}

float Bedrock::Vec3::DistanceTo(const Vec3& other) const
{
    const float dx = x - other.x;
    const float dy = y - other.y;
    const float dz = z - other.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

Bedrock::Vec3 Bedrock::Vec3::Normalized() const
{
    const float length = Length();
    if (length <= 0.000001f || !std::isfinite(length)) return {};
    return { x / length, y / length, z / length };
}

bool Bedrock::AABB::Contains(const Vec3& point) const
{
    return point.x >= min.x && point.x <= max.x &&
           point.y >= min.y && point.y <= max.y &&
           point.z >= min.z && point.z <= max.z;
}
