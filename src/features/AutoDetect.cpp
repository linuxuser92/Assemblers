#include "AutoDetect.h"
#include "DetectScoring.h"
#include "sdk/Types.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_set>
#include <utility>

namespace
{
    // Vec3 and all safe reads are provided by the SDK wrapper (sdk/Types.h).
    using Bedrock::ReadValue;
    using ReadVec3Fn = bool (*)(uintptr_t, Vec3&);
    constexpr ReadVec3Fn ReadVec3 = Bedrock::ReadValue<Vec3>;

    // Thin wrappers keep the scan code readable while the rules themselves live in the
    // unit-tested AutoDetectScore header.
    bool Finite(float value) { return AutoDetectScore::Finite(value); }
    bool PlausiblePlayerPosition(const Vec3& p)
    {
        return AutoDetectScore::IsPlausiblePlayerPosition(p);
    }
    bool SameVec3(const Vec3& a, const Vec3& b)
    {
        return AutoDetectScore::IsSameVec3(a, b);
    }
    bool PlausibleVelocity(const Vec3& v)
    {
        return AutoDetectScore::IsPlausibleVelocity(v);
    }
    float MaxAbs(const Vec3& v) { return AutoDetectScore::MaxAbs(v); }
}

std::vector<AutoDetect::PlayerCandidate> AutoDetect::FindPlayerCandidates()
{
    std::vector<PlayerCandidate> results;
    if (!g_gameBase || !g_gameSize) return results;

    std::unordered_set<uintptr_t> seen;
    const uintptr_t end = g_gameBase + g_gameSize;

    // Walk committed readable regions instead of calling VirtualQuery per qword.
    for (uintptr_t region = g_gameBase; region < end; )
    {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<const void*>(region), &mbi, sizeof(mbi)) ||
            mbi.RegionSize == 0)
        {
            region += 0x1000;
            continue;
        }

        const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                               PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & readable) != 0)
        {
            const uintptr_t regionEnd = base + mbi.RegionSize;

            for (uintptr_t address = base; address + sizeof(uintptr_t) <= regionEnd;
                 address += sizeof(uintptr_t))
            {
                uintptr_t pointer = 0;
                std::memcpy(&pointer, reinterpret_cast<const void*>(address),
                            sizeof(pointer));
                if (pointer == 0 || (pointer & 0x3) != 0) continue;
                if (!seen.insert(pointer).second) continue;

                Vec3 position{};
                if (!ReadVec3(pointer, position)) continue;
                if (!PlausiblePlayerPosition(position)) continue;

                results.push_back({ static_cast<uint64_t>(address - g_gameBase),
                                    pointer, position });
                if (results.size() >= 64) return results;
            }
        }

        region = base + mbi.RegionSize;
    }

    return results;
}

bool AutoDetect::DetectEntityPosition(uintptr_t player, const Vec3& expected, uint64_t& offset)
{
    offset = 0;
    if (!player || !PlausiblePlayerPosition(expected))
    {
        Log("AutoDetect: position detection needs valid X/Y/Z (enable Show coordinates)");
        return false;
    }

    // Only accept a vector that closely matches known coordinates. The old "largest plausible
    // vector" fallback picked unrelated fields (e.g. 0x1A0 with Y=0) and broke Fly.
    // A second-best check avoids selecting an arbitrary tie when several fields happen
    // to be near the supplied coordinates.
    double bestScore = -1.0;
    double secondBestScore = -1.0;
    uint64_t bestOffset = 0;

    for (uint64_t candidate = 0; candidate <= 0x800; candidate += 4)
    {
        Vec3 first{};
        if (!ReadVec3(player + candidate, first)) continue;

        Vec3 second{};
        if (!ReadVec3(player + candidate, second)) continue;
        if (AutoDetectScore::StablePositionScore(first, second) < 0.0) continue;

        const double score = AutoDetectScore::PositionMatchScore(first, expected);
        if (score < 0.0) continue; // coordinates can tick, but only a little

        if (score > bestScore)
        {
            secondBestScore = bestScore;
            bestScore = score;
            bestOffset = candidate;
        }
        else if (score > secondBestScore)
        {
            secondBestScore = score;
        }
    }

    // 975 means the match is within 25 blocks; require it to be clearly better than any
    // other plausible field instead of taking a coin-flip tie.
    if (!bestOffset || bestScore < 975.0 ||
        (secondBestScore >= 0.0 && bestScore - secondBestScore < 0.5))
    {
        Log("AutoDetect: no unambiguous position vector matched the current coordinates "
            "(best %.2f, next %.2f)", bestScore, secondBestScore);
        return false;
    }

    offset = bestOffset;
    Log("AutoDetect: position offset 0x%llX (distance %.2f, next best %.2f)",
        static_cast<unsigned long long>(bestOffset), 1000.0 - bestScore, secondBestScore);
    return true;
}

bool AutoDetect::DetectEntityPositionFromPlayer(uintptr_t player, uint64_t& offset)
{
    offset = 0;
    if (!player) return false;

    for (const auto& candidate : FindPlayerCandidates())
    {
        if (candidate.player != player) continue;
        if (DetectEntityPosition(player, candidate.position, offset)) return true;
    }

    Log("AutoDetect: no candidate position matched LocalPlayer 0x%llX",
        static_cast<unsigned long long>(player));
    return false;
}

bool AutoDetect::DetectEntityHealth(uintptr_t player, uint64_t& offset)
{
    offset = 0;
    if (!player) return false;

    double bestScore = -1.0;
    double secondBestScore = -1.0;
    uint64_t bestOffset = 0;

    for (uint64_t candidate = 0; candidate <= 0x800; candidate += 4)
    {
        float first = 0.0f;
        if (!ReadValue(player + candidate, first)) continue;

        float second = 0.0f;
        if (!ReadValue(player + candidate, second)) continue;
        if (std::fabs(first - second) > 0.001f) continue;

        // Bedrock entities normally have 20.0 health. HealthScore rejects coordinates,
        // timestamps and other unrelated floats that used to win this scan.
        const double score = AutoDetectScore::HealthScore(first);
        if (score < 0.0) continue;

        if (score > bestScore)
        {
            secondBestScore = bestScore;
            bestScore = score;
            bestOffset = candidate;
        }
        else if (score > secondBestScore)
        {
            secondBestScore = score;
        }
    }

    if (!bestOffset || bestScore < 20.0 ||
        (secondBestScore >= 0.0 && bestScore - secondBestScore < 2.0))
    {
        Log("AutoDetect: no unambiguous health-like float found in the player object "
            "(best %.2f, next %.2f)", bestScore, secondBestScore);
        return false;
    }

    offset = bestOffset;
    Log("AutoDetect: health offset 0x%llX (score %.2f, next best %.2f)",
        static_cast<unsigned long long>(bestOffset), bestScore, secondBestScore);
    return true;
}

std::vector<AutoDetect::VelocityCandidate> AutoDetect::FindVelocityCandidates(
    uintptr_t player, const Vec3& excludePosition)
{
    std::vector<VelocityCandidate> results;
    if (!player) return results;

    const bool havePosition = PlausiblePlayerPosition(excludePosition);

    // Entity velocity is normally within the first few hundred bytes of the object.
    for (uint64_t offset = 0; offset <= 0x600; offset += 4)
    {
        Vec3 value{};
        if (!ReadVec3(player + offset, value)) continue;

        Vec3 repeated{};
        if (!ReadVec3(player + offset, repeated) || !SameVec3(value, repeated)) continue;
        if (!PlausibleVelocity(value)) continue;

        // Standing velocity is all-zero. Only exclude it when we actually know the player's
        // position; otherwise we would discard every useful candidate before a jump.
        if (MaxAbs(value) > 20.0f) continue; // position-like, not velocity
        if (havePosition && SameVec3(value, excludePosition)) continue;

        results.push_back({ offset, value });
        if (results.size() >= 128) break;
    }

    Log("AutoDetect: %zu velocity candidates (standing still = zero is expected)",
        results.size());
    return results;
}

void AutoDetect::StartVelocityScan(VelocitySession& session, uintptr_t player,
                                   const Vec3& excludePosition)
{
    session.active = true;
    session.stage = 0; // wait for Space to be released before sampling the press
    session.player = player;
    session.candidates = FindVelocityCandidates(player, excludePosition);
    session.before.clear();
    session.before.reserve(session.candidates.size());
    for (const auto& candidate : session.candidates)
        session.before.push_back(candidate.value);
    session.sampleStart = 0;
    session.bestOffset = 0;
    session.bestScore = 0.0;
    session.rejectedSamples = 0;

    Log("AutoDetect: velocity scan started (%zu candidates); release then hold Space",
        session.candidates.size());
}

bool AutoDetect::UpdateVelocityScan(VelocitySession& session, bool jumpHeld, uint64_t& offset)
{
    if (!session.active) return false;

    if (session.stage == 0)
    {
        if (!jumpHeld) session.stage = 1;
        return false;
    }

    if (session.stage == 1)
    {
        if (!jumpHeld) return false;
        session.stage = 2;
        session.sampleStart = GetTickCount64();
        session.bestOffset = 0;
        session.bestScore = 0.0;
        session.rejectedSamples = 0;
    }

    // Sample every frame while Space is held. The old one-frame check often ran before
    // physics had updated velocity, so it failed even when the user jumped correctly.
    constexpr ULONGLONG kSampleWindowMs = 750;
    size_t rejected = 0;

    for (size_t i = 0; i < session.candidates.size(); ++i)
    {
        Vec3 after{};
        if (!ReadVec3(session.player + session.candidates[i].offset, after)) continue;

        // Reject garbage floats: a bogus value used to produce impossible scores.
        if (!PlausibleVelocity(after)) { ++rejected; continue; }

        const Vec3& before = session.before[i];
        const double score = AutoDetectScore::VelocityChangeScore(before, after);
        if (score < 0.0)
        {
            ++rejected;
            continue; // impossible for one jump frame
        }

        if (score > session.bestScore)
        {
            session.bestScore = score;
            session.bestOffset = session.candidates[i].offset;
        }
    }

    session.rejectedSamples += rejected;

    const ULONGLONG elapsed = GetTickCount64() - session.sampleStart;
    if (jumpHeld && elapsed < kSampleWindowMs) return false; // keep sampling

    session.active = false;
    if (session.rejectedSamples)
        Log("AutoDetect: rejected %zu impossible velocity samples", session.rejectedSamples);

    // 0.2 rejects single-frame float noise; a real jump produces a much larger change.
    if (session.bestScore > 0.2 && session.bestScore < 500.0 && session.bestOffset != 0)
    {
        offset = session.bestOffset;
        Log("AutoDetect: velocity offset 0x%llX (score %.3f over %llu ms)",
            static_cast<unsigned long long>(session.bestOffset), session.bestScore,
            static_cast<unsigned long long>(elapsed));
        return true;
    }

    Log("AutoDetect: no velocity value changed over %llu ms (%zu candidates); best 0x%llX=%.3f; "
        "stand on the ground and jump again",
        static_cast<unsigned long long>(elapsed), session.candidates.size(),
        static_cast<unsigned long long>(session.bestOffset), session.bestScore);
    return false;
}

void AutoDetect::CancelVelocityScan(VelocitySession& session)
{
    session.active = false;
    session.stage = 0;
    session.candidates.clear();
    session.before.clear();
    session.sampleStart = 0;
    session.bestOffset = 0;
    session.bestScore = 0.0;
    session.rejectedSamples = 0;
}

const char* AutoDetect::VelocityScanStatus(const VelocitySession& session)
{
    if (!session.active) return "idle";
    if (session.stage == 0) return "Release Space...";
    if (session.stage == 1) return "Hold Space now...";
    return "Sampling jump...";
}

std::vector<AutoDetect::VelocityCandidate> AutoDetect::FindPositionCandidates(
    uintptr_t player, uint64_t excludeVelocityOffset)
{
    std::vector<VelocityCandidate> results;
    if (!player) return results;

    // A position vector must be plausible and stable while standing still. Velocity is excluded
    // using the offset the user already detected, so walking cannot select it instead.
    for (uint64_t offset = 0; offset <= 0x800; offset += 4)
    {
        if (offset == excludeVelocityOffset) continue;

        Vec3 first{};
        if (!ReadVec3(player + offset, first)) continue;

        Vec3 second{};
        if (!ReadVec3(player + offset, second)) continue;
        if (AutoDetectScore::StablePositionScore(first, second) < 0.0) continue;

        results.push_back({ offset, first });
        if (results.size() >= 128) break;
    }

    Log("AutoDetect: %zu movement-position candidates (velocity 0x%llX excluded)",
        results.size(), static_cast<unsigned long long>(excludeVelocityOffset));
    return results;
}

void AutoDetect::StartPositionScan(PositionSession& session, uintptr_t player,
                                   uint64_t excludeVelocityOffset)
{
    session.active = true;
    session.stage = 0;
    session.player = player;
    session.excludeOffset = excludeVelocityOffset;
    session.candidates = FindPositionCandidates(player, excludeVelocityOffset);
    session.sampleStart = 0;
    session.bestOffset = 0;
    session.bestScore = 0.0;
    session.rejectedSamples = 0;

    Log("AutoDetect: position movement scan started (%zu candidates); walk with W/A/S/D",
        session.candidates.size());
}

bool AutoDetect::UpdatePositionScan(PositionSession& session, bool moveHeld, uint64_t& offset)
{
    if (!session.active) return false;

    if (session.stage == 0)
    {
        if (!moveHeld) session.stage = 1;
        return false;
    }

    if (session.stage == 1)
    {
        if (!moveHeld) return false;
        session.stage = 2;
        session.sampleStart = GetTickCount64();
        session.bestOffset = 0;
        session.bestScore = 0.0;
        session.rejectedSamples = 0;
    }

    // Sample while the user walks. Position changes smoothly; velocity was excluded above.
    constexpr ULONGLONG kSampleWindowMs = 900;
    size_t rejected = 0;

    for (const auto& candidate : session.candidates)
    {
        Vec3 current{};
        if (!ReadVec3(session.player + candidate.offset, current)) continue;

        const double score = AutoDetectScore::MovementPositionScore(candidate.value, current);
        if (score < 0.0)
        {
            const Vec3 delta{ current.x - candidate.value.x, current.y - candidate.value.y,
                              current.z - candidate.value.z };
            if (MaxAbs(delta) > 10.0f) ++rejected;
            continue;
        }

        if (score > session.bestScore)
        {
            session.bestScore = score;
            session.bestOffset = candidate.offset;
        }
    }

    session.rejectedSamples += rejected;
    const ULONGLONG elapsed = GetTickCount64() - session.sampleStart;
    if (moveHeld && elapsed < kSampleWindowMs) return false;

    session.active = false;
    if (session.rejectedSamples)
        Log("AutoDetect: rejected %zu impossible position samples", session.rejectedSamples);

    // MovementPositionScore is horizontal blocks * 10, so this accepts real walking but
    // still rejects a field that barely moved or jumped more than 10 blocks.
    if (session.bestScore > 0.5 && session.bestScore < 100.0 && session.bestOffset != 0)
    {
        offset = session.bestOffset;
        Log("AutoDetect: position offset 0x%llX (movement score %.3f over %llu ms)",
            static_cast<unsigned long long>(session.bestOffset), session.bestScore,
            static_cast<unsigned long long>(elapsed));
        return true;
    }

    Log("AutoDetect: no position vector moved over %llu ms (%zu candidates); best 0x%llX=%.3f",
        static_cast<unsigned long long>(elapsed), session.candidates.size(),
        static_cast<unsigned long long>(session.bestOffset), session.bestScore);
    return false;
}

void AutoDetect::CancelPositionScan(PositionSession& session)
{
    session.active = false;
    session.stage = 0;
    session.player = 0;
    session.candidates.clear();
    session.excludeOffset = 0;
    session.sampleStart = 0;
    session.bestOffset = 0;
    session.bestScore = 0.0;
    session.rejectedSamples = 0;
}

const char* AutoDetect::PositionScanStatus(const PositionSession& session)
{
    if (!session.active) return "idle";
    if (session.stage == 0) return "Release movement keys...";
    if (session.stage == 1) return "Walk with W/A/S/D...";
    return "Sampling movement...";
}

std::vector<AutoDetect::GlobalPointer> AutoDetect::FindGlobalPointers(size_t limit)
{
    std::vector<GlobalPointer> results;
    if (!g_gameBase || !g_gameSize) return results;

    std::unordered_set<uintptr_t> seen;
    const uintptr_t end = g_gameBase + g_gameSize;

    for (uintptr_t region = g_gameBase; region < end; )
    {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<const void*>(region), &mbi, sizeof(mbi)) ||
            mbi.RegionSize == 0)
        {
            region += 0x1000;
            continue;
        }

        const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                               PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & readable) != 0)
        {
            const uintptr_t regionEnd = base + mbi.RegionSize;
            for (uintptr_t address = base; address + sizeof(uintptr_t) <= regionEnd;
                 address += sizeof(uintptr_t))
            {
                uintptr_t pointer = 0;
                std::memcpy(&pointer, reinterpret_cast<const void*>(address),
                            sizeof(pointer));
                if (pointer == 0 || (pointer & 0x3) != 0) continue;
                if (!CanRead(reinterpret_cast<const void*>(pointer), 8)) continue;
                if (!seen.insert(pointer).second) continue;

                results.push_back({ static_cast<uint64_t>(address - g_gameBase), pointer });
                if (results.size() >= limit) return results;
            }
        }

        region = base + mbi.RegionSize;
    }

    return results;
}

namespace
{
    uint64_t FindPositionOffset(uintptr_t player, const Vec3& position)
    {
        for (uint64_t offset = 0; offset <= 0x600; offset += 4)
        {
            Vec3 value{};
            if (!ReadVec3(player + offset, value)) continue;
            if (SameVec3(value, position)) return offset;
        }
        return 0;
    }

    struct LevelHit
    {
        uint64_t rva = 0;
        uint64_t listOffset = 0;
        int stride = 8;
        int score = 0;
    };

    LevelHit DetectLevel(const std::vector<AutoDetect::GlobalPointer>& globals,
                         uintptr_t player, uint64_t entityPositionOffset)
    {
        LevelHit best;
        if (!entityPositionOffset) return best;

        for (const auto& global : globals)
        {
            for (uint64_t offset = 0; offset <= 0x1000; offset += 8)
            {
                uintptr_t listAddress = global.value + offset;
                uintptr_t begin = 0;
                uintptr_t end = 0;
                if (!CanRead(reinterpret_cast<const void*>(listAddress), sizeof(uintptr_t) * 2))
                    continue;
                std::memcpy(&begin, reinterpret_cast<const void*>(listAddress),
                            sizeof(begin));
                std::memcpy(&end, reinterpret_cast<const void*>(listAddress + sizeof(uintptr_t)),
                            sizeof(end));
                const uintptr_t span = end - begin;
                if (end <= begin || span > 0x100000 || span < 8) continue;
                if (!CanRead(reinterpret_cast<const void*>(begin), 8)) continue;

                for (const int stride : { 8, 16 })
                {
                    if (span % static_cast<uintptr_t>(stride) != 0) continue;

                    int count = 0;
                    bool containsPlayer = false;
                    for (size_t i = 0; i < 64; ++i)
                    {
                        const uintptr_t entry = begin + i * static_cast<size_t>(stride);
                        if (!CanRead(reinterpret_cast<const void*>(entry), sizeof(uintptr_t)))
                            break;
                        uintptr_t entity = 0;
                        std::memcpy(&entity, reinterpret_cast<const void*>(entry),
                                    sizeof(entity));
                        if (!entity || (entity & 0x3)) continue;

                        Vec3 pos{};
                        if (!ReadVec3(entity + entityPositionOffset, pos)) continue;
                        if (!PlausiblePlayerPosition(pos)) continue;
                        ++count;
                        if (entity == player) containsPlayer = true;
                    }

                    const int score = AutoDetectScore::LevelScore(count, containsPlayer,
                                                                   span, stride);
                    if (score > best.score)
                        best = { global.rva, offset, stride, score };
                }
            }
        }

        return best;
    }

    struct CameraHit
    {
        uint64_t rva = 0;
        uint64_t viewProj = 0;
        bool transposed = false;
        double score = 0.0;
    };

    CameraHit DetectCamera(const std::vector<AutoDetect::GlobalPointer>& globals,
                           const Vec3& playerPosition, float viewportX, float viewportY)
    {
        CameraHit best;
        if (viewportX <= 0.0f || viewportY <= 0.0f) return best;

        for (const auto& global : globals)
        {
            for (uint64_t offset = 0; offset <= 0x1000; offset += 16)
            {
                const uintptr_t matrixAddress = global.value + offset;
                if (!CanRead(reinterpret_cast<const void*>(matrixAddress), 64)) continue;

                float values[16] = {};
                std::memcpy(values, reinterpret_cast<const void*>(matrixAddress),
                            sizeof(values));

                for (const bool transposed : { false, true })
                {
                    ImVec2 screen{};
                    const double score = AutoDetectScore::ProjectionScore(
                        values, transposed, playerPosition, viewportX, viewportY, screen);
                    if (score < 0.0) continue;
                    if (score > best.score)
                        best = { global.rva, offset, transposed, score };
                }
            }
        }

        return best;
    }
}

bool AutoDetect::DetectEsp(const PlayerCandidate& player, float viewportX, float viewportY,
                           EspDetection& out)
{
    out = {};
    out.localPlayer = player.rva;

    const uint64_t positionOffset = FindPositionOffset(player.player, player.position);
    out.entityPosition = positionOffset;

    const auto globals = FindGlobalPointers();

    const LevelHit level = DetectLevel(globals, player.player, positionOffset);
    if (level.score > 0)
    {
        out.level = level.rva;
        out.levelEntityList = level.listOffset;
        out.entityListStride = level.stride;
    }

    const CameraHit camera = DetectCamera(globals, player.position, viewportX, viewportY);
    if (camera.score > 0.0)
    {
        out.camera = camera.rva;
        out.viewProj = camera.viewProj;
        out.matrixTransposed = camera.transposed;
    }

    Log("AutoDetect ESP: pos=0x%llX level=0x%llX list=0x%llX stride=%d camera=0x%llX view=0x%llX transposed=%d",
        static_cast<unsigned long long>(out.entityPosition),
        static_cast<unsigned long long>(out.level),
        static_cast<unsigned long long>(out.levelEntityList),
        out.entityListStride,
        static_cast<unsigned long long>(out.camera),
        static_cast<unsigned long long>(out.viewProj),
        out.matrixTransposed ? 1 : 0);

    return out.entityPosition != 0 && out.level != 0 &&
           out.levelEntityList != 0 && out.camera != 0 && out.viewProj != 0;
}
