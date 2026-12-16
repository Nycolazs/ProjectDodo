// Temporal AA's decisions without a GPU (nvn_temporal_guard.h): the object motion history's room for a draw, and
// DLSS / FSR turned off for the next start after a GPU hang in their path (#149). Standalone:
//   c++ -std=c++20 -Iruntime/src/nvn tests/temporal_guard_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdint>
#include <cstdio>

#include "nvn_temporal_guard.h"

using nx::nvn::motion_slots_fit;
using nx::nvn::temporal_hang_tell;
using nx::nvn::temporal_hang_turns_off;
using nx::nvn::temporal_mode_runs;

namespace {

int g_failed = 0;

void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

constexpr uint32_t kPerFrame = 4u << 20;  // ObjectMotion::kPerFrame (nvn_temporal.cpp)

void slots() {
    // What fits, to the last vertex.
    EXPECT(motion_slots_fit(1000, 1, 0, kPerFrame));
    EXPECT(motion_slots_fit(kPerFrame, 1, 0, kPerFrame));
    EXPECT(!motion_slots_fit(kPerFrame + 1, 1, 0, kPerFrame));
    EXPECT(motion_slots_fit(100, 10, kPerFrame - 1000, kPerFrame));
    EXPECT(!motion_slots_fit(100, 11, kPerFrame - 1000, kPerFrame));
    EXPECT(!motion_slots_fit(1, 1, kPerFrame, kPerFrame));
    // Products past 2^32 that wrapped to 0 or to a few vertices in 32 bits: never fit.
    EXPECT(!motion_slots_fit(1u << 31, 2, 0, kPerFrame));         // 2^32: 0 in 32 bits
    EXPECT(!motion_slots_fit(0x80000001u, 2, 0, kPerFrame));      // 2^32 + 2: 2 in 32 bits
    EXPECT(!motion_slots_fit(0x10000001u, 16, 0, kPerFrame));     // 2^32 + 16
    EXPECT(!motion_slots_fit(0xffffffffu, 0xffffffffu, 0, kPerFrame));
    // Nothing to keep (an index range that wrapped to 0, no instances), and a count already past the budget.
    EXPECT(!motion_slots_fit(0, 1, 0, kPerFrame));
    EXPECT(!motion_slots_fit(16, 0, 0, kPerFrame));
    EXPECT(!motion_slots_fit(1, 1, kPerFrame + 5, kPerFrame));
    // Whatever fits stays inside the frame's half: write_off (1 + half * kPerFrame + used) + range * instances.
    for (uint32_t used : {0u, 1u, kPerFrame / 2, kPerFrame - 1})
        for (uint32_t range : {1u, 3u, 4096u, 1u << 20, 1u << 22, 1u << 31})
            for (uint32_t inst : {1u, 2u, 7u, 1024u, 1u << 16})
                if (motion_slots_fit(range, inst, used, kPerFrame))
                    EXPECT(uint64_t(used) + uint64_t(range) * inst <= kPerFrame);
}

void hang_guard() {
    EXPECT(temporal_mode_runs("fsr") && temporal_mode_runs("dlaa") && temporal_mode_runs("dlss"));
    EXPECT(!temporal_mode_runs("off") && !temporal_mode_runs("") && !temporal_mode_runs("smaa"));
    // #149: DLSS or FSR from config.ini, their pass had run: off for the next start.
    EXPECT(temporal_hang_turns_off("dlaa", true, false, nullptr));
    EXPECT(temporal_hang_turns_off("fsr", true, false, nullptr));
    EXPECT(temporal_hang_turns_off("fsr", true, false, "1"));
    // Not theirs to answer for: not running (off, failed to start, the pass never ran), or another setting.
    EXPECT(!temporal_hang_turns_off("fsr", false, false, nullptr));
    EXPECT(!temporal_hang_turns_off("off", true, false, nullptr));
    EXPECT(!temporal_hang_turns_off("smaa", true, false, nullptr));
    // NX_TEMPORAL chose it (a script, a test): config.ini is not what runs, it is left alone.
    EXPECT(!temporal_hang_turns_off("dlaa", true, true, nullptr));
    // NX_TAA_HANG_GUARD=0: kept on whatever happens.
    EXPECT(!temporal_hang_turns_off("dlaa", true, false, "0"));
    EXPECT(!temporal_hang_turns_off("fsr", true, false, "0"));

    // The start after: told when it is off; not when chosen again meanwhile, nor without a note.
    EXPECT(temporal_hang_tell("dlaa", "off"));
    EXPECT(temporal_hang_tell("fsr", "off"));
    EXPECT(!temporal_hang_tell("fsr", "fsr"));
    EXPECT(!temporal_hang_tell("fsr", "dlaa"));
    EXPECT(!temporal_hang_tell("", "off"));
    EXPECT(!temporal_hang_tell("garbage", "off"));
}

}  // namespace

int main() {
    slots();
    hang_guard();
    if (g_failed) {
        std::printf("%d case(s) failed\n", g_failed);
        return 1;
    }
    std::printf("temporal_guard: all cases passed\n");
    return 0;
}
