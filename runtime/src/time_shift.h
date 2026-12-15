// Time travel's arithmetic, for game_clock.cpp, the settings screen and the launcher. No clock reads here: the caller
// passes the computer's time (unix seconds); tests/time_shift_test.cpp.
//
// The island's time is the computer's plus game.time_travel_offset (seconds). A Switch's clock goes from 2000 to 2060,
// as the settings' year list: the island's time is kept a day inside those years, so its local date stays in them in
// every time zone, and a hand-written offset however large can't overflow.
#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>
#include <utility>

namespace nx {

constexpr int64_t kIslandTimeMin = 946771200;   // 2000-01-02 00:00:00 UTC
constexpr int64_t kIslandTimeMax = 2871676799;  // 2060-12-30 23:59:59 UTC

constexpr int kIslandYearMin = 2000, kIslandYearMax = 2060;

inline int month_days(int year, int month) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    month = std::clamp(month, 1, 12);
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : kDays[month - 1];
}

// The days the date pickers offer in a month: inside kIslandTimeMin / kIslandTimeMax's dates, so a day picked is the
// day the island gets (2000-01-01 and 2060-12-31 would be moved a day in).
inline std::pair<int, int> island_day_range(int year, int month) {
    const int lo = year <= kIslandYearMin && month <= 1 ? 2 : 1;
    const int hi = year >= kIslandYearMax && month >= 12 ? 30 : month_days(year, month);
    return {lo, hi};
}

// A number of seconds from config.ini: the whole value an integer (spaces around it allowed), else `fallback`.
inline int64_t parse_clock_seconds(std::string_view v, int64_t fallback) {
    while (!v.empty() && v.front() == ' ') v.remove_prefix(1);
    while (!v.empty() && v.back() == ' ') v.remove_suffix(1);
    if (!v.empty() && v.front() == '+') v.remove_prefix(1);
    int64_t n = 0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
    return v.empty() || ec != std::errc() || end != v.data() + v.size() ? fallback : n;
}

// A moment kept inside the Switch's years.
inline int64_t clamp_island_time(int64_t t) { return std::clamp(t, kIslandTimeMin, kIslandTimeMax); }

// The offset that puts `real_now` + offset inside the Switch's years (the computer's clock itself may be outside).
inline int64_t clamp_time_offset(int64_t offset, int64_t real_now) {
    real_now = std::clamp(real_now, int64_t(-(int64_t(1) << 40)), int64_t(1) << 40);  // no overflow below
    return std::clamp(offset, kIslandTimeMin - real_now, kIslandTimeMax - real_now);
}

// The offset moved by days, hours and minutes (back when negative), kept inside the Switch's years.
inline int64_t shifted_time_offset(int64_t offset, int64_t real_now, int64_t days, int64_t hours, int64_t minutes) {
    constexpr int64_t kSpan = kIslandTimeMax - kIslandTimeMin;  // a step longer than all of it is all of it
    const int64_t step = std::clamp(days, -kSpan / 86400, kSpan / 86400) * 86400 +
                         std::clamp(hours, -kSpan / 3600, kSpan / 3600) * 3600 +
                         std::clamp(minutes, -kSpan / 60, kSpan / 60) * 60;
    return clamp_time_offset(clamp_time_offset(offset, real_now) + step, real_now);
}

}  // namespace nx
