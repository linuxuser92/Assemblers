#include "Memory.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <psapi.h>

#include <capstone/capstone.h>
#include <libhat/scanner.hpp>
#include <libhat/signature.hpp>

namespace Memory
{
    namespace
    {
        constexpr size_t kMaxInstructionBytes = 16;

        size_t ReadableInstructionLength(uintptr_t address)
        {
            size_t length = kMaxInstructionBytes;
            while (length > 1 && !CanRead(reinterpret_cast<const void*>(address), length))
                --length;
            return CanRead(reinterpret_cast<const void*>(address), 1) ? length : 0;
        }
    }

    bool LocateGameModule()
    {
        g_gameModule = GetModuleHandleW(L"Minecraft.Windows.exe");
        if (!g_gameModule)
        {
            // Some builds ship as Minecraft.exe / Minecraft.UWP.exe.
            g_gameModule = GetModuleHandleW(L"Minecraft.exe");
        }
        if (!g_gameModule) return false;

        MODULEINFO info = {};
        if (!GetModuleInformation(GetCurrentProcess(), g_gameModule, &info, sizeof(info))) return false;

        g_gameBase = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
        g_gameSize = info.SizeOfImage;
        return g_gameBase != 0 && g_gameSize != 0;
    }

    uintptr_t Scan(uintptr_t start, size_t length, std::string_view pattern)
    {
        if (!start || !length) return 0;

        auto parsed = hat::parse_signature(pattern);
        if (!parsed.has_value()) return 0;

        auto* begin = reinterpret_cast<std::byte*>(start);
        const hat::scan_result result = hat::find_pattern(
            begin, begin + length, parsed.value(), hat::scan_alignment::X1,
            hat::scan_hint::x86_64);
        return result.has_result() ? reinterpret_cast<uintptr_t>(result.get()) : 0;
    }

    uintptr_t ScanGame(std::string_view pattern)
    {
        if (!g_gameBase || !g_gameSize) return 0;
        return Scan(g_gameBase, g_gameSize, pattern);
    }

    std::vector<uintptr_t> ScanAll(uintptr_t start, size_t length, std::string_view pattern,
                                   size_t maxMatches)
    {
        std::vector<uintptr_t> matches;
        if (!start || !length || !maxMatches) return matches;

        auto parsed = hat::parse_signature(pattern);
        if (!parsed.has_value()) return matches;

        const hat::signature& signature = parsed.value();
        if (signature.empty() || signature.size() > length) return matches;

        const auto* bytes = reinterpret_cast<const uint8_t*>(start);
        const size_t size = signature.size();
        const size_t last = length - size;

        // Anchor on the first fully-fixed byte so memchr does the heavy lifting.
        size_t anchor = size;
        for (size_t i = 0; i < size; ++i)
        {
            if (signature[i].all())
            {
                anchor = i;
                break;
            }
        }

        for (size_t offset = 0; offset <= last;)
        {
            if (anchor != size)
            {
                const uint8_t mask = std::to_integer<uint8_t>(signature[anchor].mask());
                const uint8_t value = std::to_integer<uint8_t>(signature[anchor].value());
                const auto* hit = static_cast<const uint8_t*>(
                    std::memchr(bytes + offset + anchor, value, last - offset + 1));
                if (!hit) break;
                offset = static_cast<size_t>(hit - bytes) - anchor;
            }

            bool matched = true;
            for (size_t i = 0; i < size; ++i)
            {
                const uint8_t mask = std::to_integer<uint8_t>(signature[i].mask());
                const uint8_t value = std::to_integer<uint8_t>(signature[i].value());
                if ((bytes[offset + i] & mask) != value)
                {
                    matched = false;
                    break;
                }
            }

            if (matched)
            {
                matches.push_back(start + offset);
                if (matches.size() >= maxMatches) break;
                offset += size;
            }
            else
            {
                ++offset;
            }
        }

        return matches;
    }

    std::vector<uintptr_t> ScanAllGame(std::string_view pattern, size_t maxMatches)
    {
        if (!g_gameBase || !g_gameSize) return {};
        return ScanAll(g_gameBase, g_gameSize, pattern, maxMatches);
    }

    bool IsValidPattern(std::string_view pattern)
    {
        auto parsed = hat::parse_signature(pattern);
        return parsed.has_value() && !parsed.value().empty();
    }

    bool IsInGameModule(uintptr_t address, size_t size)
    {
        if (!g_gameBase || !g_gameSize || !address || size == 0) return false;
        const uintptr_t moduleEnd = g_gameBase + g_gameSize;
        if (address < g_gameBase || address >= moduleEnd) return false;
        return size <= moduleEnd - address;
    }

    namespace
    {
        bool CheckProtection(uintptr_t address, size_t size, DWORD accessMask)
        {
            if (!address || !size) return false;

            MEMORY_BASIC_INFORMATION mbi = {};
            if (!VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof(mbi)))
                return false;
            if (mbi.State != MEM_COMMIT) return false;
            if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            if ((mbi.Protect & accessMask) == 0) return false;

            const uintptr_t regionEnd =
                reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            return address + size <= regionEnd;
        }
    }

    bool IsExecutableAddress(uintptr_t address, size_t size)
    {
        constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                     PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        return CheckProtection(address, size, executable);
    }

    bool IsWritableAddress(uintptr_t address, size_t size)
    {
        constexpr DWORD writable = PAGE_READWRITE | PAGE_WRITECOPY |
                                   PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        return CheckProtection(address, size, writable);
    }

    bool ResolveInstructionReference(uintptr_t address, uintptr_t& target)
    {
        target = 0;
        if (!address) return false;

        char text[96] = {};
        uintptr_t decoded = 0;
        if (!Disassemble(address, text, sizeof(text), &decoded) || !decoded) return false;

        target = decoded;
        return true;
    }

    bool ExecutableRange(uintptr_t& start, size_t& length)
    {
        start = 0;
        length = 0;
        if (!g_gameBase || !g_gameSize) return false;

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_gameBase);
        if (!CanRead(dos, sizeof(*dos)) || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        if (dos->e_lfanew <= 0) return false;

        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            g_gameBase + static_cast<uintptr_t>(dos->e_lfanew));
        if (!CanRead(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE) return false;

        const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
        size_t bestSize = 0;
        uintptr_t bestStart = 0;
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        {
            const DWORD characteristics = section->Characteristics;
            if ((characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 ||
                (characteristics & IMAGE_SCN_CNT_CODE) == 0)
            {
                continue;
            }

            const size_t size = (std::max)(static_cast<size_t>(section->Misc.VirtualSize),
                                           static_cast<size_t>(section->SizeOfRawData));
            if (size > bestSize)
            {
                bestSize = size;
                bestStart = g_gameBase + section->VirtualAddress;
            }
        }

        if (!bestSize) return false;

        const uintptr_t moduleEnd = g_gameBase + g_gameSize;
        if (bestStart >= moduleEnd) return false;
        bestSize = (std::min)(bestSize, static_cast<size_t>(moduleEnd - bestStart));
        if (!CanRead(reinterpret_cast<const void*>(bestStart), bestSize)) return false;

        start = bestStart;
        length = bestSize;
        return true;
    }

    std::vector<CodeReference> FindCodeReferences(uintptr_t start, size_t length,
                                                  uintptr_t target, size_t maxHits)
    {
        std::vector<CodeReference> references;
        if (!start || !length || !target || !maxHits) return references;

        const auto* bytes = reinterpret_cast<const uint8_t*>(start);
        const uintptr_t end = start + length;
        for (uintptr_t address = start; address + 5 <= end; ++address)
        {
            const size_t available = static_cast<size_t>(end - address);
            const uint8_t* code = bytes + (address - start);

            // Skip legacy prefixes and REX. A direct call/jmp may have legacy prefixes,
            // while RIP-relative operands may additionally carry REX.
            size_t index = 0;
            while (index < available && index < 14 &&
                   (code[index] == 0x66 || code[index] == 0x67 || code[index] == 0xF0 ||
                    code[index] == 0xF2 || code[index] == 0xF3 ||
                    (code[index] >= 0x40 && code[index] <= 0x4F)))
            {
                ++index;
            }
            if (index >= available) continue;

            if (code[index] == 0xE8 || code[index] == 0xE9)
            {
                if (available < index + 5) continue;
                int32_t displacement = 0;
                std::memcpy(&displacement, code + index + 1, sizeof(displacement));
                const size_t instructionLength = index + 5;
                const uintptr_t resolved =
                    address + instructionLength +
                    static_cast<uintptr_t>(static_cast<int64_t>(displacement));
                if (resolved != target) continue;

                CodeReference reference{};
                reference.address = address;
                reference.target = target;
                reference.length = instructionLength;
                reference.displacementOffset = index + 1;
                reference.branch = true;
                std::memcpy(reference.bytes.data(), code,
                            (std::min)(instructionLength, reference.bytes.size()));
                references.push_back(reference);
                if (references.size() >= maxHits) break;
                continue;
            }

            // Any instruction whose first operand is RIP-relative has ModRM mod=00, rm=101.
            // This includes one-byte opcodes such as mov/movss and two/three-byte 0F forms.
            size_t modrmIndex = 0;
            if (code[index] == 0x0F)
            {
                if (available < index + 2) continue;
                if (code[index + 1] == 0x38 || code[index + 1] == 0x3A)
                    modrmIndex = index + 3;
                else
                    modrmIndex = index + 2;
            }
            else
            {
                modrmIndex = index + 1;
            }

            if (available < modrmIndex + 5) continue;
            const uint8_t modrm = code[modrmIndex];
            if ((modrm & 0xC7) != 0x05) continue;

            const size_t displacementOffset = modrmIndex + 1;
            const size_t instructionLength = displacementOffset + 4;
            int32_t displacement = 0;
            std::memcpy(&displacement, code + displacementOffset, sizeof(displacement));
            const uintptr_t resolved =
                address + instructionLength +
                static_cast<uintptr_t>(static_cast<int64_t>(displacement));
            if (resolved != target) continue;

            CodeReference reference{};
            reference.address = address;
            reference.target = target;
            reference.length = instructionLength;
            reference.displacementOffset = displacementOffset;
            std::memcpy(reference.bytes.data(), code,
                        (std::min)(instructionLength, reference.bytes.size()));
            references.push_back(reference);
            if (references.size() >= maxHits) break;
        }

        return references;
    }

    std::vector<CodeReference> FindGameReferences(uintptr_t target, size_t maxHits)
    {
        uintptr_t start = 0;
        size_t length = 0;
        if (!ExecutableRange(start, length)) return {};
        return FindCodeReferences(start, length, target, maxHits);
    }

    std::string ReferencePattern(const CodeReference& reference)
    {
        if (!reference.length || reference.length > reference.bytes.size()) return {};

        std::string pattern;
        pattern.reserve(reference.length * 3);
        char token[4] = {};
        for (size_t i = 0; i < reference.length; ++i)
        {
            if (reference.IsDisplacement(i))
            {
                std::snprintf(token, sizeof(token), "??");
            }
            else
            {
                std::snprintf(token, sizeof(token), "%02X", reference.bytes[i]);
            }
            if (!pattern.empty()) pattern.push_back(' ');
            pattern += token;
        }
        return pattern;
    }

    std::string BuildReferencePattern(uintptr_t address, uintptr_t codeEnd,
                                      const CodeReference& reference, size_t trailingBytes)
    {
        if (!address || codeEnd <= address || !reference.length) return {};

        const size_t available = static_cast<size_t>(codeEnd - address);
        const size_t wanted = reference.length + trailingBytes;
        const size_t length = (std::min)({ wanted, available, reference.bytes.size() });
        if (length < reference.length) return {};

        const auto* code = reinterpret_cast<const uint8_t*>(address);
        std::string pattern;
        pattern.reserve(length * 3);
        char token[4] = {};
        for (size_t i = 0; i < length; ++i)
        {
            if (i < reference.length && reference.IsDisplacement(i))
                std::snprintf(token, sizeof(token), "??");
            else
                std::snprintf(token, sizeof(token), "%02X", code[i]);
            if (!pattern.empty()) pattern.push_back(' ');
            pattern += token;
        }
        return pattern;
    }

    bool Disassemble(uintptr_t address, char* text, size_t textSize, uintptr_t* target)
    {
        if (target) *target = 0;
        if (text && textSize) text[0] = '\0';

        const size_t maxLength = ReadableInstructionLength(address);
        if (!maxLength) return false;

        csh handle = 0;
        if (cs_open(CS_ARCH_X86, CS_MODE_64, &handle) != CS_ERR_OK) return false;
        cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON);

        cs_insn* insn = cs_malloc(handle);
        if (!insn)
        {
            cs_close(&handle);
            return false;
        }

        const uint8_t* code = reinterpret_cast<const uint8_t*>(address);
        size_t size = maxLength;
        uint64_t insnAddress = address;
        const bool ok = cs_disasm_iter(handle, &code, &size, &insnAddress, insn);

        if (ok)
        {
            if (text && textSize)
                std::snprintf(text, textSize, "%s %s", insn->mnemonic, insn->op_str);

            if (target && insn->detail)
            {
                const cs_x86& x86 = insn->detail->x86;
                const bool isBranch = insn->id == X86_INS_CALL || insn->id == X86_INS_LCALL ||
                                      insn->id == X86_INS_JMP || insn->id == X86_INS_LJMP ||
                                      (insn->mnemonic[0] == 'j' && insn->mnemonic[1] != '\0');

                for (uint16_t i = 0; i < x86.op_count; ++i)
                {
                    const cs_x86_op& op = x86.operands[i];
                    if (isBranch && op.type == X86_OP_IMM)
                    {
                        *target = static_cast<uintptr_t>(op.imm);
                        break;
                    }
                    if (op.type == X86_OP_MEM && op.mem.base == X86_REG_RIP)
                    {
                        *target = static_cast<uintptr_t>(
                            insn->address + insn->size +
                            static_cast<uint64_t>(static_cast<int64_t>(op.mem.disp)));
                        break;
                    }
                }
            }
        }

        cs_free(insn, 1);
        cs_close(&handle);
        return ok;
    }

    uintptr_t FollowRipRelative(uintptr_t instructionAddress)
    {
        uintptr_t capstoneTarget = 0;
        if (Disassemble(instructionAddress, nullptr, 0, &capstoneTarget) && capstoneTarget)
            return capstoneTarget;

        if (!CanRead(reinterpret_cast<const void*>(instructionAddress), 15)) return 0;
        const auto* bytes = reinterpret_cast<const uint8_t*>(instructionAddress);

        size_t i = 0;
        // Legacy prefixes and REX.
        while (i < 15 && (bytes[i] == 0x66 || bytes[i] == 0x67 || bytes[i] == 0xF0 ||
                          bytes[i] == 0xF2 || bytes[i] == 0xF3 ||
                          (bytes[i] >= 0x40 && bytes[i] <= 0x4F)))
            ++i;
        if (i >= 15) return 0;

        // Direct call/jmp rel32: `E8/E9 xx xx xx xx` (5-byte instruction).
        if (bytes[i] == 0xE8 || bytes[i] == 0xE9)
        {
            if (!CanRead(bytes + i + 1, sizeof(int32_t))) return 0;
            int32_t displacement = 0;
            std::memcpy(&displacement, bytes + i + 1, sizeof(displacement));
            return instructionAddress + i + 5 + static_cast<uintptr_t>(static_cast<int64_t>(displacement));
        }

        // x86-64 ModRM memory operand with mod=00, rm=101 => RIP-relative disp32.
        if (bytes[i] == 0x0F)
        {
            ++i;
            if (i < 15 && (bytes[i] == 0x38 || bytes[i] == 0x3A)) ++i;
            ++i; // opcode
        }
        else
        {
            ++i; // opcode
        }
        if (i >= 15) return 0;

        const uint8_t modrm = bytes[i++];
        if ((modrm >> 6) != 0 || (modrm & 7) != 5) return 0;
        if (!CanRead(bytes + i, sizeof(int32_t))) return 0;

        int32_t displacement = 0;
        std::memcpy(&displacement, bytes + i, sizeof(displacement));
        return instructionAddress + i + sizeof(int32_t) +
               static_cast<uintptr_t>(static_cast<int64_t>(displacement));
    }
}
