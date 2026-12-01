#include "common.h"
#include "features/DetectScoring.h"
#include "sdk/Types.h"
#include "utils/Memory.h"

#include <cmath>
#include <cstring>
#include <iostream>

namespace
{
    int failures = 0;

    void Check(bool condition, const char* name)
    {
        std::cout << (condition ? "[PASS] " : "[FAIL] ") << name << "\n";
        if (!condition) ++failures;
    }
}

int main()
{
    g_thisModule = GetModuleHandle(nullptr);

    // 48 8B 05 10 00 00 00 -> mov rax, [rip+0x10]
    const unsigned char code[] = { 0x48, 0x8B, 0x05, 0x10, 0x00, 0x00, 0x00, 0x90, 0xC3 };
    const uintptr_t found = Memory::Scan(reinterpret_cast<uintptr_t>(code),
                                         sizeof(code), "48 8B 05 ?? ?? ?? ??");
    Check(found == reinterpret_cast<uintptr_t>(code), "wildcard pattern matches at offset 0");
    Check(Memory::Scan(reinterpret_cast<uintptr_t>(code), sizeof(code), "48 8B 05 FF FF FF FF") == 0,
          "non-matching pattern returns 0");
    Check(Memory::Scan(reinterpret_cast<uintptr_t>(code), sizeof(code),
                       "48 8B 05 ?0 ?0 ?0 ?0") == reinterpret_cast<uintptr_t>(code),
          "libhat partial-nibble mask matches");
    Check(Memory::Scan(reinterpret_cast<uintptr_t>(code), sizeof(code), "not a pattern") == 0,
          "invalid pattern returns 0");
    // `48 8B 05` is a 7-byte instruction: REX + opcode + ModRM + disp32.
    Check(Memory::FollowRipRelative(found) == found + 7 + 0x10, "RIP-relative resolution (7-byte)");
    const unsigned char callCode[] = { 0xE8, 0x10, 0x00, 0x00, 0x00 };
    Check(Memory::FollowRipRelative(reinterpret_cast<uintptr_t>(callCode)) ==
          reinterpret_cast<uintptr_t>(callCode) + 5 + 0x10, "RIP-relative resolution (5-byte call)");

    char disasm[128] = {};
    uintptr_t disasmTarget = 0;
    Check(Memory::Disassemble(found, disasm, sizeof(disasm), &disasmTarget),
          "Capstone decodes one x86-64 instruction");
    Check(std::strstr(disasm, "mov") != nullptr, "Capstone instruction text");
    Check(disasmTarget == found + 7 + 0x10, "Capstone resolves RIP-relative target");
    Check(ParseInt("0x1234") == 0x1234, "hex parsing");
    Check(ParseInt("42") == 42, "decimal parsing");

    const Bedrock::Vec3 vector{ 3.0f, 4.0f, 0.0f };
    Check(std::fabs(vector.Length() - 5.0f) < 0.0001f, "SDK Vec3 length");
    Check(std::fabs(vector.DistanceTo({}) - 5.0f) < 0.0001f, "SDK Vec3 distance");
    const Bedrock::Vec3 normalized = vector.Normalized();
    Check(std::fabs(normalized.x - 0.6f) < 0.0001f &&
          std::fabs(normalized.y - 0.8f) < 0.0001f, "SDK Vec3 normalize");

    const Bedrock::AABB box{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } };
    Check(box.Contains({ 0.5f, 0.5f, 0.5f }), "SDK AABB contains point");
    Check(!box.Contains({ 2.0f, 0.5f, 0.5f }), "SDK AABB rejects outside point");
    Check(CanRead(code, sizeof(code)), "CanRead on own memory");
    Check(!CanRead(reinterpret_cast<const void*>(0x1000), 4), "CanRead rejects invalid address");

    // Auto-detect scoring must stay conservative: false offsets break Fly/ESP at runtime.
    const Bedrock::Vec3 player{ 10.0f, 70.0f, -5.0f };
    Check(AutoDetectScore::PositionMatchScore(player, player) > 999.0,
          "exact coordinates score as a strong position match");
    Check(AutoDetectScore::PositionMatchScore(player, { 100.0f, 70.0f, -5.0f }) < 0.0,
          "far coordinates are rejected");
    Check(AutoDetectScore::PositionMatchScore({}, {}) < 0.0,
          "origin is not a plausible player position");
    Check(AutoDetectScore::StablePositionScore(player, { 10.0005f, 70.0f, -5.0f }) > 99.0,
          "stable position read is accepted");
    Check(AutoDetectScore::StablePositionScore(player, { 11.0f, 70.0f, -5.0f }) < 0.0,
          "unstable position read is rejected");

    Check(AutoDetectScore::HealthScore(20.0f) > 99.0 &&
          AutoDetectScore::HealthScore(1.0f) > 0.0 &&
          AutoDetectScore::HealthScore(0.0f) < 0.0 &&
          AutoDetectScore::HealthScore(1000.0f) < 0.0,
          "health score accepts plausible health and rejects unrelated floats");
    Check(AutoDetectScore::VelocityChangeScore({}, { 0.0f, 5.0f, 0.0f }) > 40.0 &&
          AutoDetectScore::VelocityChangeScore({}, { 1000.0f, 0.0f, 0.0f }) < 0.0,
          "velocity score prefers jump movement and rejects impossible deltas");
    Check(AutoDetectScore::MovementPositionScore(player, { 12.0f, 70.0f, -5.0f }) > 19.0 &&
          AutoDetectScore::MovementPositionScore(player, player) < 0.0 &&
          AutoDetectScore::MovementPositionScore(player, { 100.0f, 70.0f, -5.0f }) < 0.0,
          "movement score accepts smooth walking and rejects stationary/teleport fields");
    Check(AutoDetectScore::LevelScore(3, true, 0x80, 8) > 100 &&
          AutoDetectScore::LevelScore(1, true, 0x80, 8) > 100 &&
          AutoDetectScore::LevelScore(3, false, 0x80, 8) < 0 &&
          AutoDetectScore::LevelScore(0, true, 0x80, 8) < 0,
          "level score requires the player in a plausible entity list");

    // Row-major view-projection matrix that maps the player to screen centre.
    const float matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        -10.0f, -70.0f, 5.0f, 1.0f
    };
    ImVec2 screen{};
    Check(AutoDetectScore::ProjectionScore(matrix, false, player, 1920.0f, 1080.0f, screen) > 99.0 &&
          std::fabs(screen.x - 960.0f) < 1.0f && std::fabs(screen.y - 540.0f) < 1.0f,
          "projection score accepts a centred player position");

    std::cout << (failures ? "UNIT TESTS FAILED\n" : "UNIT TESTS PASSED\n");
    return failures ? 1 : 0;
}
