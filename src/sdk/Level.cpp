#include "Level.h"

#include "Offsets.h"

Bedrock::Level Bedrock::Level::Current()
{
    uintptr_t address = 0;
    if (!g_offsets.levelPointer) return Level(0);
    if (!ReadValue(g_offsets.levelPointer, address)) return Level(0);
    return Level(address);
}

bool Bedrock::Level::Valid() const
{
    return m_address && CanRead(reinterpret_cast<const void*>(m_address), sizeof(uintptr_t));
}

bool Bedrock::Level::EntityBounds(uintptr_t& begin, uintptr_t& end) const
{
    begin = 0;
    end = 0;
    if (!m_address || !g_offsets.levelEntityList) return false;

    const uintptr_t listAddress = m_address + g_offsets.levelEntityList;
    if (!ReadValue(listAddress, begin)) return false;
    ReadValue(listAddress + sizeof(uintptr_t), end);

    if (!begin || end <= begin || (end - begin) >= 0x100000) return false;
    return true;
}

std::vector<uintptr_t> Bedrock::Level::Entities(size_t maxEntities) const
{
    std::vector<uintptr_t> result;
    if (!m_address || !g_offsets.levelEntityList) return result;

    const uintptr_t listAddress = m_address + g_offsets.levelEntityList;
    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (!ReadValue(listAddress, begin) ||
        !CanRead(reinterpret_cast<const void*>(begin), sizeof(uintptr_t)))
        return result;
    ReadValue(listAddress + sizeof(uintptr_t), end);

    const size_t stride = g_offsets.entityListStride > 0
                              ? static_cast<size_t>(g_offsets.entityListStride)
                              : sizeof(uintptr_t);
    size_t count = maxEntities;
    if (end > begin && (end - begin) < 0x100000)
        count = static_cast<size_t>(end - begin) / stride;
    if (count > maxEntities) count = maxEntities;

    result.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        uintptr_t entity = 0;
        if (!ReadValue(begin + i * stride, entity)) break;
        if (entity) result.push_back(entity);
    }
    return result;
}

bool Bedrock::Level::Time(float& out) const
{
    out = 0.0f;
    if (!m_address || !g_offsets.levelTime) return false;
    return ReadValue(m_address + g_offsets.levelTime, out);
}
