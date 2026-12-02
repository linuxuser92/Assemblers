#include "common.h"
#include "features/DetectScoring.h"
#include "sdk/SignatureResolver.h"
#include "sdk/Types.h"
#include "utils/Memory.h"

#include <algorithm>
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
    Check(Memory::IsValidPattern("48 8B 05 ?? ?? ?? ??"), "pattern validator accepts signatures");
    Check(!Memory::IsValidPattern("not a pattern"), "pattern validator rejects malformed text");
    // `48 8B 05` is a 7-byte instruction: REX + opcode + ModRM + disp32.
    Check(Memory::FollowRipRelative(found) == found + 7 + 0x10, "RIP-relative resolution (7-byte)");
    const unsigned char callCode[] = { 0xE8, 0x10, 0x00, 0x00, 0x00 };
    Check(Memory::FollowRipRelative(reinterpret_cast<uintptr_t>(callCode)) ==
          reinterpret_cast<uintptr_t>(callCode) + 5 + 0x10, "RIP-relative resolution (5-byte call)");

    const unsigned char twice[] = {
        0x48, 0x8B, 0x05, 0x10, 0x00, 0x00, 0x00, 0x90,
        0x48, 0x8B, 0x05, 0x20, 0x00, 0x00, 0x00, 0xC3
    };
    const auto all = Memory::ScanAll(reinterpret_cast<uintptr_t>(twice), sizeof(twice),
                                     "48 8B 05 ?? ?? ?? ??", 8);
    Check(all.size() == 2 && all[0] == reinterpret_cast<uintptr_t>(twice) &&
          all[1] == reinterpret_cast<uintptr_t>(twice) + 8,
          "ScanAll returns every signature match");

    const uintptr_t global = reinterpret_cast<uintptr_t>(code) + 7 + 0x10;
    const auto references = Memory::FindCodeReferences(reinterpret_cast<uintptr_t>(code),
                                                       sizeof(code), global, 4);
    const auto exact = std::find_if(references.begin(), references.end(),
        [&](const Memory::CodeReference& reference) {
            return reference.address == reinterpret_cast<uintptr_t>(code);
        });
    Check(exact != references.end(), "FindCodeReferences locates a RIP-relative operand");
    if (exact != references.end())
    {
        Check(Memory::ReferencePattern(*exact) == "48 8B 05 ?? ?? ?? ??",
              "ReferencePattern wildcards the relative displacement");
        Check(Memory::BuildReferencePattern(exact->address,
                                            reinterpret_cast<uintptr_t>(code) + sizeof(code),
                                            *exact, 2) ==
                  "48 8B 05 ?? ?? ?? ?? 90 C3",
              "BuildReferencePattern appends disambiguating bytes");
    }

    uintptr_t instructionTarget = 0;
    Check(Memory::ResolveInstructionReference(found, instructionTarget) &&
          instructionTarget == found + 7 + 0x10,
          "ResolveInstructionReference resolves a RIP target");
    Check(Memory::IsWritableAddress(reinterpret_cast<uintptr_t>(twice), sizeof(twice)),
          "IsWritableAddress accepts a writable stack buffer");
    Check(Memory::IsExecutableAddress(reinterpret_cast<uintptr_t>(&main), 1),
          "IsExecutableAddress accepts test code");

    // Exercise the resolver against a synthetic game module. `direct:` patterns point at
    // the data address itself, so no live game process is needed for this check.
    alignas(8) unsigned char module[64] = {};
    module[16] = 0xDE;
    module[17] = 0xAD;
    module[18] = 0xBE;
    module[19] = 0xEF;
    g_gameBase = reinterpret_cast<uintptr_t>(module);
    g_gameSize = sizeof(module);

    OffsetEditor editor;
    std::strcpy(editor.localPlayerPattern, "direct: DE AD BE EF");
    auto report = SignatureResolver::Resolve(editor, false);
    Check(report.applied == 1 && editor.localPlayer == 16 &&
          report.entries[1].state == SignatureResolver::State::Applied,
          "signature resolver fills a missing RVA from a pattern");

    editor.localPlayer = 0x40;
    report = SignatureResolver::Resolve(editor, false);
    Check(editor.localPlayer == 0x40 &&
          report.entries[1].state == SignatureResolver::State::KeptManual,
          "signature resolver never overwrites a manual RVA");

    editor.localPlayer = 0;
    std::strcpy(editor.localPlayerPattern, "not a pattern");
    report = SignatureResolver::Resolve(editor, false);
    Check(report.entries[1].state == SignatureResolver::State::Invalid,
          "signature resolver reports invalid patterns");

    module[32] = 0xCA;
    module[33] = 0xFE;
    module[40] = 0xCA;
    module[41] = 0xFE;
    editor.localPlayer = 0;
    std::strcpy(editor.localPlayerPattern, "direct: CA FE");
    report = SignatureResolver::Resolve(editor, false);
    Check(report.entries[1].state == SignatureResolver::State::Ambiguous &&
          editor.localPlayer == 0,
          "signature resolver rejects ambiguous targets");

    module[60] = 0x11;
    module[61] = 0x22;
    module[62] = 0x33;
    module[63] = 0x44;
    std::strcpy(editor.localPlayerPattern, "direct: 11 22 33 44");
    report = SignatureResolver::Resolve(editor, false);
    Check(report.entries[1].state == SignatureResolver::State::Rejected &&
          editor.localPlayer == 0,
          "signature resolver rejects targets outside the valid slot size");

    g_gameBase = 0;
    g_gameSize = 0;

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
