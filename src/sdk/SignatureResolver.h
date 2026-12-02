#pragma once

#include "Offsets.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Resolves the root RVAs that are still zero by scanning the configured [Patterns].
// Manual/profile values always win; a pattern is only allowed to fill a missing field.
namespace SignatureResolver
{
    enum class Target
    {
        Tick,
        LocalPlayer,
        Gamma,
        Level,
        Camera,
    };

    enum class State
    {
        Unset,      // no pattern and no manual value
        Manual,     // no pattern, but an RVA is already configured
        Invalid,    // pattern did not parse
        NotFound,   // no byte match in the game module
        Ambiguous,  // matches resolve to more than one address
        Rejected,   // matches exist but none land in a valid slot/function
        Applied,    // missing RVA filled from a pattern
        Matches,    // pattern result equals the manual RVA
        KeptManual  // manual RVA differs from the pattern result
    };

    struct Entry
    {
        Target target = Target::Tick;
        const char* name = "";
        std::string pattern;
        uint64_t manualRva = 0;
        uint64_t resolvedRva = 0;
        uintptr_t match = 0;
        State state = State::Unset;
        std::string detail;
    };

    struct Report
    {
        std::vector<Entry> entries;
        int patternCount = 0;
        int applied = 0;
        int resolved = 0;
        bool changed = false;
    };

    // Scans every configured pattern and fills missing RVAs in `editor`. When
    // `logResults` is true, one line per active pattern is written to BedrockMenu.log.
    Report Resolve(OffsetEditor& editor, bool logResults = false);

    // Builds patterns for known RVAs by finding a unique instruction that references
    // them. Existing pattern fields are kept unless `overwrite` is true.
    int LearnPatterns(OffsetEditor& editor, bool overwrite = false);

    const char* TargetName(Target target);
    const char* TargetKey(Target target);
    const char* StateLabel(State state);
    uint64_t CurrentRva(const OffsetEditor& editor, Target target);
}
