#include "Memory.h"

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
