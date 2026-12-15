// Time travel's arithmetic (runtime/src/time_shift.h): offsets moved by days, hours and minutes, kept inside the
// Switch's years, and config.ini's numbers read whole. Standalone:
//   c++ -std=c++20 -Iruntime/src tests/time_shift_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdio>
#include <limits>

#include "time_shift.h"

using namespace nx;

namespace {

int g_failed = 0;
void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

constexpr int64_t kNow = 1797292800;  // 2026-12-15 00:00:00 UTC
constexpr int64_t kMax = std::numeric_limits<int64_t>::max(), kMin = std::numeric_limits<int64_t>::min();

void parsing() {
    EXPECT(parse_clock_seconds("", 7) == 7);
    EXPECT(parse_clock_seconds("0", 7) == 0);
    EXPECT(parse_clock_seconds("86400", 0) == 86400);
    EXPECT(parse_clock_seconds("-3600", 0) == -3600);
    EXPECT(parse_clock_seconds("+60", 0) == 60);
    EXPECT(parse_clock_seconds("  120  ", 0) == 120);
    EXPECT(parse_clock_seconds("12abc", 5) == 5);
    EXPECT(parse_clock_seconds("abc", 5) == 5);
    EXPECT(parse_clock_seconds("1.5", 5) == 5);
    EXPECT(parse_clock_seconds("99999999999999999999", 5) == 5);  // out of range: not LLONG_MAX
    EXPECT(parse_clock_seconds("-", 5) == 5);
}

void clamping() {
    EXPECT(clamp_time_offset(0, kNow) == 0);
    EXPECT(clamp_time_offset(-86400 * 365, kNow) == -86400 * 365);
    EXPECT(kNow + clamp_time_offset(kMax, kNow) == kIslandTimeMax);
    EXPECT(kNow + clamp_time_offset(kMin, kNow) == kIslandTimeMin);
    // A computer's clock outside the years (a dead CMOS battery: 1970): the island is moved into them.
    EXPECT(0 + clamp_time_offset(0, 0) == kIslandTimeMin);
    EXPECT(clamp_time_offset(0, kMax) <= 0 && clamp_time_offset(0, kMin) >= 0);  // no overflow either way
    EXPECT(clamp_island_time(0) == kIslandTimeMin && clamp_island_time(kMax) == kIslandTimeMax);
    EXPECT(clamp_island_time(kNow) == kNow);
}

void shifting() {
    EXPECT(shifted_time_offset(0, kNow, 1, 0, 0) == 86400);
    EXPECT(shifted_time_offset(0, kNow, -1, 0, 0) == -86400);
    EXPECT(shifted_time_offset(0, kNow, 0, 1, 0) == 3600);
    EXPECT(shifted_time_offset(0, kNow, 0, 0, -10) == -600);
    EXPECT(shifted_time_offset(3600, kNow, 1, -1, 10) == 3600 + 86400 - 3600 + 600);
    // Back and forth: where it started.
    EXPECT(shifted_time_offset(shifted_time_offset(12345, kNow, 3, 0, 0), kNow, -3, 0, 0) == 12345);
    // Past the years' ends: held there, from a hand-written offset too.
    EXPECT(kNow + shifted_time_offset(0, kNow, 1000000, 0, 0) == kIslandTimeMax);
    EXPECT(kNow + shifted_time_offset(0, kNow, -1000000, 0, 0) == kIslandTimeMin);
    EXPECT(kNow + shifted_time_offset(kMax, kNow, 1, 0, 0) == kIslandTimeMax);
    EXPECT(kNow + shifted_time_offset(kMax, kNow, -1, 0, 0) == kIslandTimeMax - 86400);
    EXPECT(kNow + shifted_time_offset(kMin, kNow, 0, 0, 1) == kIslandTimeMin + 60);
    EXPECT(kNow + shifted_time_offset(0, kNow, kMax, kMax, kMax) == kIslandTimeMax);  // no overflow in the step
    EXPECT(kNow + shifted_time_offset(0, kNow, kMin, kMin, kMin) == kIslandTimeMin);
}

void day_ranges() {
    EXPECT(month_days(2024, 2) == 29 && month_days(2023, 2) == 28 && month_days(2000, 2) == 29 && month_days(2100, 2) == 28);
    EXPECT(month_days(2026, 4) == 30 && month_days(2026, 12) == 31);
    EXPECT(island_day_range(2000, 1) == std::make_pair(2, 31));   // 2000-01-01 is outside kIslandTimeMin
    EXPECT(island_day_range(2000, 2) == std::make_pair(1, 29));
    EXPECT(island_day_range(2060, 12) == std::make_pair(1, 30));  // 2060-12-31 is outside kIslandTimeMax
    EXPECT(island_day_range(2060, 11) == std::make_pair(1, 30));
    EXPECT(island_day_range(2026, 2) == std::make_pair(1, 28));
    // The pickers' ends are the clamp's: whole UTC days.
    EXPECT(kIslandTimeMin % 86400 == 0 && (kIslandTimeMax + 1) % 86400 == 0);
}

// The faster clock's tick (game_clock.cpp's speed ticker): 59 s gained a second at 60x, held at the last moment.
void ticking() {
    int64_t offset = kIslandTimeMax - kNow - 30;
    for (int i = 0; i < 5; i++) offset = clamp_time_offset(offset + 59, kNow);
    EXPECT(kNow + offset == kIslandTimeMax);
    offset = clamp_time_offset(offset + 59, kNow + 1);  // a second later in real time: still the last moment
    EXPECT(kNow + 1 + offset == kIslandTimeMax);
}

}  // namespace

int main() {
    parsing();
    clamping();
    shifting();
    day_ranges();
    ticking();
    if (!g_failed) std::printf("time_shift_test: ok\n");
    return g_failed != 0;
}
