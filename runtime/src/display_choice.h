// The screen the game's window and full screen open on (video.monitor), on computers. No SDL calls here: the
// platforms (display_pick.cpp), the settings screen and the launcher list the displays and ask; tests/display_choice_test.cpp.
//
// The setting is "auto" (the system's choice: today's behaviour), or "<n>:<name>", the n-th display (from 1) in SDL's
// list and its name when it was chosen. Display ids change from one start to the next and the order can change when
// screens are plugged in again, so the name is what is kept; the number tells two screens of the same model apart.
// A display that is no longer there is Automatic again, without touching the setting: it comes back with the screen.
#pragma once

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace nx {

constexpr int kMaxDisplays = 64;

struct DisplayChoice {
    int index = 0;  // from 1; 0: automatic
    std::string name;
};

// Without the spaces around it: config.ini keeps its values trimmed.
inline std::string_view display_name_trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

inline DisplayChoice parse_display_choice(std::string_view v) {
    DisplayChoice c;
    const size_t colon = v.find(':');
    const std::string_view num = v.substr(0, colon);
    int n = 0;
    const auto [end, ec] = std::from_chars(num.data(), num.data() + num.size(), n);
    if (num.empty() || ec != std::errc() || end != num.data() + num.size() || n < 1 || n > kMaxDisplays) return c;
    c.index = n;
    if (colon != std::string_view::npos) c.name = std::string(display_name_trim(v.substr(colon + 1)));
    return c;
}

inline std::string display_choice_value(int index, std::string_view name) {
    if (index < 1 || index > kMaxDisplays) return "auto";
    return std::to_string(index) + ":" + std::string(display_name_trim(name));
}

// Where in `names` (the displays connected now, in SDL's order) the chosen one is; -1: automatic (none chosen, or it is
// gone). The same name at the same place first; else the first display with that name (the screens were re-plugged in
// another order); a setting with no name (written by hand: "2") is that place, while there is one.
inline int resolve_display(const DisplayChoice& c, const std::vector<std::string>& names) {
    if (c.index < 1) return -1;
    const size_t at = size_t(c.index - 1);
    if (c.name.empty()) return at < names.size() ? int(at) : -1;
    if (at < names.size() && display_name_trim(names[at]) == c.name) return int(at);
    for (size_t i = 0; i < names.size(); i++)
        if (display_name_trim(names[i]) == c.name) return int(i);
    return -1;
}

// A window's size (in the display's coordinates) made to fit the display's usable area, without its taskbar or menu
// bar, keeping its shape and leaving room for the system's frame and title bar, so a window centered there has them on
// the screen. An area SDL could not tell (0 or less) leaves it as it is.
inline void fit_window_size(int& w, int& h, int usable_w, int usable_h) {
    constexpr int kFrameW = 16, kFrameH = 64;
    if (usable_w <= 0 || usable_h <= 0 || w <= 0 || h <= 0) return;
    const int room_w = std::max(usable_w - kFrameW, 160), room_h = std::max(usable_h - kFrameH, 90);
    if (w <= room_w && h <= room_h) return;
    const double s = std::min(double(room_w) / w, double(room_h) / h);
    w = std::max(1, int(w * s)), h = std::max(1, int(h * s));
}

// The settings' list after Automatic: the displays connected now (number from 1, name), then the saved one when it is
// not connected, so the setting still shows what it holds. The saved display's entry carries the saved value (it may
// be under another number now), so the list shows it chosen.
struct DisplayEntry {
    std::string value;  // for video.monitor
    int number = 0;     // from 1
    std::string name;
    bool connected = true;
};

inline std::vector<DisplayEntry> display_entries(const std::vector<std::string>& names, std::string_view saved) {
    std::vector<DisplayEntry> out;
    for (size_t i = 0; i < names.size() && int(i) < kMaxDisplays; i++)
        out.push_back({display_choice_value(int(i) + 1, names[i]), int(i) + 1, std::string(display_name_trim(names[i])), true});
    const DisplayChoice c = parse_display_choice(saved);
    if (c.index < 1) return out;
    const int at = resolve_display(c, names);
    if (at >= 0 && at < int(out.size())) out[size_t(at)].value = std::string(saved);
    else out.push_back({std::string(saved), c.index, c.name, false});
    return out;
}

}  // namespace nx
