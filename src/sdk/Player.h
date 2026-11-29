#pragma once

#include "Actor.h"

namespace Bedrock
{
    // Wrapper around the local Player pointer slot configured in BedrockMenu.ini.
    class Player : public Actor
    {
    public:
        using Actor::Actor;

        static Player Local();

        // True when this wrapper points at the same address as the current LocalPlayer slot.
        bool IsLocalPlayer() const;
    };
}
