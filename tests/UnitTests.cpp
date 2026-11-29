#include "common.h"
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

    std::cout << (failures ? "UNIT TESTS FAILED\n" : "UNIT TESTS PASSED\n");
    return failures ? 1 : 0;
}
