#include "Player.h"

#include "Offsets.h"

Bedrock::Player Bedrock::Player::Local()
{
    uintptr_t address = 0;
    if (!g_offsets.localPlayerPointer) return Player(0);
    if (!ReadValue(g_offsets.localPlayerPointer, address)) return Player(0);
    return Player(address);
}

bool Bedrock::Player::IsLocalPlayer() const
{
    return Local().Address() == m_address;
}
