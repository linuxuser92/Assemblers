#include "SignatureResolver.h"

#include "utils/Memory.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace
{
    struct TargetInfo
    {
        SignatureResolver::Target target;
        const char* name;
        const char* key;
        bool executable;
        size_t readSize;
    };

    constexpr TargetInfo kTargets[] = {
        { SignatureResolver::Target::Tick, "Tick", "Tick", true, 1 },
        { SignatureResolver::Target::LocalPlayer, "LocalPlayer", "LocalPlayer", false, 8 },
        { SignatureResolver::Target::Gamma, "Gamma", "Gamma", false, 4 },
        { SignatureResolver::Target::Level, "Level", "Level", false, 8 },
        { SignatureResolver::Target::Camera, "Camera", "Camera", false, 8 },
    };

    const TargetInfo& Info(SignatureResolver::Target target)
    {
        for (const TargetInfo& info : kTargets)
        {
            if (info.target == target) return info;
        }
        return kTargets[0];
    }

    uint64_t* AddressField(OffsetEditor& editor, SignatureResolver::Target target)
    {
        switch (target)
        {
        case SignatureResolver::Target::Tick: return &editor.tick;
        case SignatureResolver::Target::LocalPlayer: return &editor.localPlayer;
        case SignatureResolver::Target::Gamma: return &editor.gamma;
        case SignatureResolver::Target::Level: return &editor.level;
        case SignatureResolver::Target::Camera: return &editor.camera;
        }
        return nullptr;
    }

    const uint64_t* AddressField(const OffsetEditor& editor, SignatureResolver::Target target)
    {
        return AddressField(const_cast<OffsetEditor&>(editor), target);
    }

    char* PatternField(OffsetEditor& editor, SignatureResolver::Target target)
    {
        switch (target)
        {
        case SignatureResolver::Target::Tick: return editor.tickPattern;
        case SignatureResolver::Target::LocalPlayer: return editor.localPlayerPattern;
        case SignatureResolver::Target::Gamma: return editor.gammaPattern;
        case SignatureResolver::Target::Level: return editor.levelPattern;
        case SignatureResolver::Target::Camera: return editor.cameraPattern;
        }
        return nullptr;
    }

    const char* PatternField(const OffsetEditor& editor, SignatureResolver::Target target)
    {
        return PatternField(const_cast<OffsetEditor&>(editor), target);
    }

    std::string Trim(const std::string& value)
    {
        size_t begin = 0;
        size_t end = value.size();
        while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
        while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
        return value.substr(begin, end - begin);
    }

    bool StartsWithNoCase(const std::string& value, const char* prefix)
    {
        const size_t length = std::strlen(prefix);
        if (value.size() < length) return false;
        for (size_t i = 0; i < length; ++i)
        {
            if (std::tolower(static_cast<unsigned char>(value[i])) !=
                std::tolower(static_cast<unsigned char>(prefix[i])))
            {
                return false;
            }
        }
        return true;
    }

    struct PatternSpec
    {
        std::string bytes;
        bool forceDirect = false;
        bool forceReference = false;
    };

    PatternSpec ParsePattern(const char* text)
    {
        PatternSpec spec;
        if (!text) return spec;

        std::string value = Trim(text);
        // Optional explicit modes. The default auto-detects a RIP-relative/branch operand
        // and otherwise treats the match address itself as the RVA.
        if (StartsWithNoCase(value, "direct:"))
        {
            spec.forceDirect = true;
            value = Trim(value.substr(7));
        }
        else if (StartsWithNoCase(value, "data:"))
        {
            spec.forceDirect = true;
            value = Trim(value.substr(5));
        }
        else if (StartsWithNoCase(value, "rip:"))
        {
            spec.forceReference = true;
            value = Trim(value.substr(4));
        }
        else if (StartsWithNoCase(value, "code:"))
        {
            spec.forceReference = true;
            value = Trim(value.substr(5));
        }

        spec.bytes = std::move(value);
        return spec;
    }

    bool ResolveMatch(const PatternSpec& spec, uintptr_t match, uintptr_t& target)
    {
        target = 0;
        if (!match) return false;

        if (spec.forceDirect)
        {
            target = match;
            return true;
        }

        // Only decode a reference when the pattern itself matched executable memory.
        // A direct data pattern must not be mistaken for a random instruction.
        uintptr_t referenced = 0;
        if (Memory::IsExecutableAddress(match, 1) &&
            Memory::ResolveInstructionReference(match, referenced) && referenced &&
            Memory::IsInGameModule(referenced, 1))
        {
            target = referenced;
            return true;
        }

        if (spec.forceReference) return false;

        // A data pattern that is not a decodable reference uses the match itself.
        target = match;
        return true;
    }

    bool ValidateTarget(SignatureResolver::Target target, uintptr_t address,
                        std::string& detail)
    {
        const TargetInfo& info = Info(target);
        if (!Memory::IsInGameModule(address, info.readSize))
        {
            detail = "outside game module";
            return false;
        }

        if (info.executable)
        {
            if (!Memory::IsExecutableAddress(address, info.readSize))
            {
                detail = "not executable";
                return false;
            }
            return true;
        }

        if (!Memory::IsWritableAddress(address, info.readSize) ||
            !CanRead(reinterpret_cast<const void*>(address), info.readSize))
        {
            detail = "not a writable data slot";
            return false;
        }

        if (target == SignatureResolver::Target::Gamma)
        {
            float value = 0.0f;
            std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
            if (!std::isfinite(value) || value < -100.0f || value > 100.0f)
            {
                detail = "not a plausible gamma float";
                return false;
            }
        }

        return true;
    }

    void CopyPattern(char* destination, size_t size, const std::string& value)
    {
        if (!destination || !size) return;
        std::strncpy(destination, value.c_str(), size - 1);
        destination[size - 1] = '\0';
    }
}

namespace SignatureResolver
{
    Report Resolve(OffsetEditor& editor, bool logResults)
    {
        Report report;

        for (const TargetInfo& info : kTargets)
        {
            Entry entry{};
            entry.target = info.target;
            entry.name = info.name;

            const char* patternText = PatternField(editor, info.target);
            const uint64_t manualRva = *AddressField(editor, info.target);
            entry.manualRva = manualRva;

            const PatternSpec spec = ParsePattern(patternText);
            entry.pattern = spec.bytes;
            if (spec.bytes.empty())
            {
                entry.state = manualRva ? State::Manual : State::Unset;
                report.entries.push_back(std::move(entry));
                continue;
            }

            ++report.patternCount;

            if (!Memory::IsValidPattern(spec.bytes))
            {
                entry.state = State::Invalid;
                entry.detail = "pattern syntax is invalid";
                report.entries.push_back(std::move(entry));
                continue;
            }

            // Enough headroom to spot ambiguity even for a short pattern. ScanAll stops at
            // the limit, so this costs nothing for normal, specific signatures.
            const std::vector<uintptr_t> hits = Memory::ScanAllGame(spec.bytes, 4096);
            if (hits.empty())
            {
                entry.state = State::NotFound;
                entry.detail = "no byte match in the game module";
                report.entries.push_back(std::move(entry));
                continue;
            }

            std::vector<uintptr_t> targets;
            uintptr_t firstMatch = 0;
            for (uintptr_t hit : hits)
            {
                uintptr_t target = 0;
                if (!ResolveMatch(spec, hit, target)) continue;

                std::string reason;
                if (!ValidateTarget(info.target, target, reason)) continue;

                if (std::find(targets.begin(), targets.end(), target) == targets.end())
                    targets.push_back(target);
                if (!firstMatch) firstMatch = hit;
            }

            if (targets.empty())
            {
                entry.state = State::Rejected;
                entry.detail = "matches exist but none point at a valid target";
                report.entries.push_back(std::move(entry));
                continue;
            }
            if (targets.size() > 1)
            {
                entry.state = State::Ambiguous;
                entry.detail = "matches resolve to multiple addresses; refine the pattern";
                report.entries.push_back(std::move(entry));
                continue;
            }

            entry.match = firstMatch;
            entry.resolvedRva = static_cast<uint64_t>(targets.front() - g_gameBase);
            ++report.resolved;

            if (manualRva == entry.resolvedRva)
            {
                entry.state = State::Matches;
            }
            else if (manualRva != 0)
            {
                entry.state = State::KeptManual;
                entry.detail = "manual/profile RVA differs; pattern was not applied";
            }
            else
            {
                *AddressField(editor, info.target) = entry.resolvedRva;
                entry.state = State::Applied;
                ++report.applied;
                report.changed = true;
            }

            report.entries.push_back(std::move(entry));
        }

        if (logResults)
        {
            for (const Entry& entry : report.entries)
            {
                if (entry.pattern.empty()) continue;
                Log("Signature %s: %s (match=0x%llX rva=0x%llX) %s",
                    entry.name, StateLabel(entry.state),
                    static_cast<unsigned long long>(entry.match),
                    static_cast<unsigned long long>(entry.resolvedRva),
                    entry.detail.c_str());
            }
            if (report.patternCount)
            {
                Log("Signature resolver: %d/%d resolved, %d applied",
                    report.resolved, report.patternCount, report.applied);
            }
        }

        return report;
    }

    int LearnPatterns(OffsetEditor& editor, bool overwrite)
    {
        if (!g_gameBase || !g_gameSize) return 0;

        uintptr_t codeStart = 0;
        size_t codeLength = 0;
        if (!Memory::ExecutableRange(codeStart, codeLength)) return 0;

        const uintptr_t codeEnd = codeStart + codeLength;
        int learned = 0;

        for (const TargetInfo& info : kTargets)
        {
            char* destination = PatternField(editor, info.target);
            if (!destination || (destination[0] && !overwrite)) continue;

            const uint64_t rva = *AddressField(editor, info.target);
            if (!rva || rva >= g_gameSize) continue;

            const uintptr_t target = g_gameBase + static_cast<uintptr_t>(rva);
            const std::vector<Memory::CodeReference> references =
                Memory::FindCodeReferences(codeStart, codeLength, target, 48);

            std::string chosen;
            for (const Memory::CodeReference& reference : references)
            {
                const size_t maxTrailing = reference.length < 16 ? 16 - reference.length : 0;
                for (size_t trailing = 0; trailing <= maxTrailing; ++trailing)
                {
                    const std::string candidate =
                        Memory::BuildReferencePattern(reference.address, codeEnd,
                                                      reference, trailing);
                    if (!Memory::IsValidPattern(candidate)) continue;

                    const std::vector<uintptr_t> matches =
                        Memory::ScanAllGame(candidate, 2);
                    if (matches.size() != 1 || matches.front() != reference.address) continue;

                    // A raw byte scan can produce references in the middle of another
                    // instruction. Only keep a signature that decodes back to the RVA it
                    // was learned from.
                    uintptr_t resolved = 0;
                    if (!Memory::ResolveInstructionReference(matches.front(), resolved) ||
                        resolved != target)
                    {
                        continue;
                    }

                    chosen = candidate;
                    break;
                }
                if (!chosen.empty()) break;
            }

            if (chosen.empty())
            {
                Log("Signature learn: no unique code reference found for %s RVA 0x%llX",
                    info.name, static_cast<unsigned long long>(rva));
                continue;
            }

            CopyPattern(destination, 256, chosen);
            ++learned;
            Log("Signature learn: %s -> %s (RVA 0x%llX)", info.name, chosen.c_str(),
                static_cast<unsigned long long>(rva));
        }

        return learned;
    }

    const char* TargetName(Target target)
    {
        return Info(target).name;
    }

    const char* TargetKey(Target target)
    {
        return Info(target).key;
    }

    const char* StateLabel(State state)
    {
        switch (state)
        {
        case State::Unset: return "NO PATTERN";
        case State::Manual: return "MANUAL";
        case State::Invalid: return "INVALID";
        case State::NotFound: return "NO MATCH";
        case State::Ambiguous: return "AMBIGUOUS";
        case State::Rejected: return "REJECTED";
        case State::Applied: return "AUTO";
        case State::Matches: return "OK";
        case State::KeptManual: return "MANUAL WINS";
        }
        return "UNKNOWN";
    }

    uint64_t CurrentRva(const OffsetEditor& editor, Target target)
    {
        return *AddressField(editor, target);
    }
}
