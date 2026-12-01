#pragma once

#include "common.h"
#include "sdk/Game.h"

#include <cstdint>
#include <vector>

namespace AutoDetect
{
    struct PlayerCandidate
    {
        uint64_t rva = 0;       // RVA of the global slot that holds the player pointer
        uintptr_t player = 0;  // pointer value read from that slot
        Vec3 position{};        // position read from the player object
    };

    struct VelocityCandidate
    {
        uint64_t offset = 0;    // offset from the player object
        Vec3 value{};           // Vec3 at that offset
    };

    struct VelocitySession
    {
        bool active = false;
        int stage = 0;          // 0 = wait for release, 1 = wait for press, 2 = sampling
        uintptr_t player = 0;
        std::vector<VelocityCandidate> candidates;
        std::vector<Vec3> before;
        ULONGLONG sampleStart = 0;
        uint64_t bestOffset = 0;
        double bestScore = 0.0;
        size_t rejectedSamples = 0;
    };

    struct PositionSession
    {
        bool active = false;
        int stage = 0;          // 0 = wait for release, 1 = wait for movement, 2 = sampling
        uintptr_t player = 0;
        std::vector<VelocityCandidate> candidates;
        uint64_t excludeOffset = 0;
        ULONGLONG sampleStart = 0;
        uint64_t bestOffset = 0;
        double bestScore = 0.0;
        size_t rejectedSamples = 0;
    };

    // Read-only scans. Safe to call from the render thread on a button click.
    std::vector<PlayerCandidate> FindPlayerCandidates();
    std::vector<VelocityCandidate> FindVelocityCandidates(uintptr_t player,
                                                          const Vec3& excludePosition);

    // Finds the entity position offset inside the player object. `expected` must be a
    // plausible in-game position; movement-based detection is the fallback when it is unknown.
    bool DetectEntityPosition(uintptr_t player, const Vec3& expected, uint64_t& offset);

    // Matches the player position discovered by FindPlayerCandidates(), so the user does not
    // have to type coordinates manually.
    bool DetectEntityPositionFromPlayer(uintptr_t player, uint64_t& offset);

    // Finds a likely health float inside the player object (usually 20.0f at full health).
    bool DetectEntityHealth(uintptr_t player, uint64_t& offset);

    void StartVelocityScan(VelocitySession& session, uintptr_t player,
                           const Vec3& excludePosition);

    // Call every frame. Returns true once a velocity offset was detected.
    bool UpdateVelocityScan(VelocitySession& session, bool jumpHeld, uint64_t& offset);

    void CancelVelocityScan(VelocitySession& session);
    const char* VelocityScanStatus(const VelocitySession& session);

    // Movement-based position detection. The user walks with W/A/S/D so the scan can pick
    // the Vec3 that changes smoothly, without needing typed coordinates.
    std::vector<VelocityCandidate> FindPositionCandidates(uintptr_t player,
                                                          uint64_t excludeVelocityOffset);
    void StartPositionScan(PositionSession& session, uintptr_t player,
                           uint64_t excludeVelocityOffset);
    bool UpdatePositionScan(PositionSession& session, bool moveHeld, uint64_t& offset);
    void CancelPositionScan(PositionSession& session);
    const char* PositionScanStatus(const PositionSession& session);

    struct GlobalPointer
    {
        uint64_t rva = 0;
        uintptr_t value = 0;
    };

    struct EspDetection
    {
        uint64_t localPlayer = 0;
        uint64_t entityPosition = 0;
        uint64_t level = 0;
        uint64_t levelEntityList = 0;
        int entityListStride = 8;
        uint64_t camera = 0;
        uint64_t viewProj = 0;
        bool matrixTransposed = false;
    };

    std::vector<GlobalPointer> FindGlobalPointers(size_t limit = 256);

    // Fills every ESP-related field using the already selected player.
    bool DetectEsp(const PlayerCandidate& player, float viewportX, float viewportY,
                   EspDetection& out);
}
