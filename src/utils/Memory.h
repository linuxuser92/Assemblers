#pragma once
#include "common.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Memory
{
    // One x86-64 instruction that references an absolute address, either through a
    // RIP-relative operand or a direct call/jump. Used to turn a known address into a
    // reusable wildcard signature.
    struct CodeReference
    {
        uintptr_t address = 0; // instruction start
        uintptr_t target = 0;  // resolved absolute target
        size_t length = 0;     // bytes copied into `bytes`
        size_t displacementOffset = 0; // first byte of the rel32 field
        bool branch = false;   // direct call/jmp instead of a RIP-relative operand
        std::array<uint8_t, 16> bytes{};

        // The rel32 displacement is wildcarded in generated patterns so a shifted
        // target still matches after a game update.
        bool IsDisplacement(size_t index) const
        {
            return index >= displacementOffset && index < displacementOffset + 4;
        }
    };

    // Finds a byte signature inside [start, start+length) using libhat's SIMD scanner.
    // Pattern format: "48 8B 05 ?? ?? ?? ??" - "??" is a wildcard. libhat also
    // accepts "?" and partial-nibble masks such as "?3".
    // Returns the absolute address of the first match, or 0.
    uintptr_t Scan(uintptr_t start, size_t length, std::string_view pattern);

    // Scans the game module. Returns absolute address or 0.
    uintptr_t ScanGame(std::string_view pattern);

    // Finds up to `maxMatches` matches of `pattern` in [start, start+length).
    // Stops scanning after the limit instead of materializing every occurrence.
    std::vector<uintptr_t> ScanAll(uintptr_t start, size_t length, std::string_view pattern,
                                   size_t maxMatches = 64);

    // Same, restricted to the game module.
    std::vector<uintptr_t> ScanAllGame(std::string_view pattern, size_t maxMatches = 64);

    // True when libhat can parse the pattern. Scan()/ScanGame() return 0 for both an
    // invalid pattern and a valid one with no matches; this distinguishes the two.
    bool IsValidPattern(std::string_view pattern);

    // Converts an address found by ScanGame to an RVA.
    inline uintptr_t ToRva(uintptr_t address) { return address ? address - g_gameBase : 0; }

    // True when the whole range is inside the game module.
    bool IsInGameModule(uintptr_t address, size_t size = 1);

    // Committed memory with execute or write access respectively.
    bool IsExecutableAddress(uintptr_t address, size_t size = 1);
    bool IsWritableAddress(uintptr_t address, size_t size = 1);

    // True when the instruction at `address` has a direct branch target or RIP-relative
    // memory operand. `target` receives the absolute address.
    bool ResolveInstructionReference(uintptr_t address, uintptr_t& target);

    // Returns the largest executable/code section of the game module.
    bool ExecutableRange(uintptr_t& start, size_t& length);

    // Finds instructions in [start, start+length) whose target equals `target`.
    std::vector<CodeReference> FindCodeReferences(uintptr_t start, size_t length,
                                                  uintptr_t target, size_t maxHits = 4);

    // Convenience wrapper that scans the game's executable section.
    std::vector<CodeReference> FindGameReferences(uintptr_t target, size_t maxHits = 4);

    // Builds a wildcard signature for a reference. The displacement is always wildcarded,
    // so the pattern survives a game update that shifts the target.
    std::string ReferencePattern(const CodeReference& reference);

    // Builds a signature that starts at the instruction and appends up to `trailingBytes`
    // of following code. The instruction's displacement stays wildcarded. Used when the
    // bare instruction is too common to identify a unique address.
    std::string BuildReferencePattern(uintptr_t address, uintptr_t codeEnd,
                                      const CodeReference& reference, size_t trailingBytes);

    // Decodes one x86-64 instruction with Capstone. `text` receives "mnemonic operands";
    // `target` receives a branch target or RIP-relative memory target when present.
    bool Disassemble(uintptr_t address, char* text, size_t textSize,
                     uintptr_t* target = nullptr);

    // Resolves a RIP-relative displacement at `instructionAddress` to its absolute target.
    // Uses Capstone first, then a small manual fallback for malformed/short instructions.
    uintptr_t FollowRipRelative(uintptr_t instructionAddress);

    // Finds the game module and caches base/size in common.h globals.
    bool LocateGameModule();
}
