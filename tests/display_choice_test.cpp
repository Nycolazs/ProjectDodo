// The display the game opens on (runtime/src/display_choice.h): the setting read, the display found again, and
// Automatic when it is gone. Standalone:
//   c++ -std=c++20 -Iruntime/src tests/display_choice_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdio>
#include <cstdlib>

#include "display_choice.h"

using namespace nx;

namespace {

int g_failed = 0;
void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

int pick(std::string_view setting, const std::vector<std::string>& names) {
    return resolve_display(parse_display_choice(setting), names);
}

void parsing() {
    EXPECT(parse_display_choice("auto").index == 0);
    EXPECT(parse_display_choice("").index == 0);
    EXPECT(parse_display_choice("0").index == 0);
    EXPECT(parse_display_choice("0:DELL").index == 0);
    EXPECT(parse_display_choice("-1:DELL").index == 0);
    EXPECT(parse_display_choice("65:DELL").index == 0);  // past kMaxDisplays
    EXPECT(parse_display_choice("99999999999999999999:DELL").index == 0);  // overflow
    EXPECT(parse_display_choice("x:DELL").index == 0);
    EXPECT(parse_display_choice("2x:DELL").index == 0);
    EXPECT(parse_display_choice(" 2:DELL").index == 0);
    EXPECT(parse_display_choice(":DELL").index == 0);
    const DisplayChoice c = parse_display_choice("2:DELL U2720Q");
    EXPECT(c.index == 2 && c.name == "DELL U2720Q");
    EXPECT(parse_display_choice("64:A").index == 64);
    EXPECT(parse_display_choice("3").index == 3 && parse_display_choice("3").name.empty());
    EXPECT(parse_display_choice("1:LG: 27GL850").name == "LG: 27GL850");  // a colon in the name
    EXPECT(parse_display_choice("1:  Odd name  ").name == "Odd name");    // config.ini trims values
}

void values() {
    EXPECT(display_choice_value(2, "DELL U2720Q") == "2:DELL U2720Q");
    EXPECT(display_choice_value(1, " Spaced ") == "1:Spaced");
    EXPECT(display_choice_value(0, "X") == "auto");
    EXPECT(display_choice_value(65, "X") == "auto");
    const DisplayChoice c = parse_display_choice(display_choice_value(3, "LG: 27GL850"));
    EXPECT(c.index == 3 && c.name == "LG: 27GL850");
}

void resolving() {
    const std::vector<std::string> two = {"Built-in Retina Display", "DELL U2720Q"};
    EXPECT(pick("auto", two) == -1);
    EXPECT(pick("2:DELL U2720Q", two) == 1);
    EXPECT(pick("1:Built-in Retina Display", two) == 0);
    // Plugged in again in another order: found by its name.
    EXPECT(pick("1:DELL U2720Q", two) == 1);
    // Gone: Automatic.
    EXPECT(pick("2:DELL U2720Q", {"Built-in Retina Display"}) == -1);
    EXPECT(pick("3:LG", two) == -1);
    EXPECT(pick("1:DELL U2720Q", {}) == -1);
    // Written by hand without a name: the place, while there is one.
    EXPECT(pick("2", two) == 1);
    EXPECT(pick("3", two) == -1);
    // Two of the same model: the number tells them apart; one of them gone, the other.
    const std::vector<std::string> twins = {"DELL P2419H", "DELL P2419H", "LG"};
    EXPECT(pick("2:DELL P2419H", twins) == 1);
    EXPECT(pick("1:DELL P2419H", twins) == 0);
    EXPECT(pick("3:DELL P2419H", twins) == 0);
    EXPECT(pick("2:DELL P2419H", {"DELL P2419H"}) == 0);
    // A name SDL reports with spaces around it matches the trimmed setting.
    EXPECT(pick("1:Panel", {"Panel  "}) == 0);
}

void entries() {
    const std::vector<std::string> two = {"Built-in", "DELL"};
    auto e = display_entries(two, "auto");
    EXPECT(e.size() == 2 && e[0].value == "1:Built-in" && e[1].value == "2:DELL" && e[1].number == 2 && e[1].connected);
    // The saved one under another number now: its entry keeps the saved value, so the list shows it chosen.
    e = display_entries(two, "1:DELL");
    EXPECT(e.size() == 2 && e[1].value == "1:DELL" && e[0].value == "1:Built-in");
    // Not connected: listed after the connected ones, marked.
    e = display_entries(two, "3:LG");
    EXPECT(e.size() == 3 && e[2].value == "3:LG" && !e[2].connected && e[2].name == "LG" && e[2].number == 3);
    e = display_entries({}, "2");
    EXPECT(e.size() == 1 && e[0].value == "2" && !e[0].connected && e[0].name.empty());
    e = display_entries({""}, "auto");  // no name from SDL
    EXPECT(e.size() == 1 && e[0].value == "1:" && e[0].name.empty());
    EXPECT(pick(e[0].value, {""}) == 0);
}

// A window moved to another display fits its usable area, its shape kept, with room for the frame and title bar.
void fitting() {
    int w = 1280, h = 720;
    fit_window_size(w, h, 1920, 1040);  // fits already
    EXPECT(w == 1280 && h == 720);
    w = 2560, h = 1440;
    fit_window_size(w, h, 1366, 728);  // a laptop under its taskbar
    EXPECT(w <= 1366 - 16 && h <= 728 - 64 && h > 0 && std::abs(w * 9 - h * 16) <= 16);
    w = 1920, h = 1080;
    fit_window_size(w, h, 1920, 1080);  // the same size: the title bar still needs room
    EXPECT(h <= 1080 - 64 && w < 1920);
    w = 1280, h = 720;
    fit_window_size(w, h, 0, 0);  // unknown area: left alone
    EXPECT(w == 1280 && h == 720);
    w = 1280, h = 720;
    fit_window_size(w, h, 20, 20);  // absurdly small: still a window
    EXPECT(w >= 1 && h >= 1 && w <= 1280 && h <= 720);
}

}  // namespace

int main() {
    parsing();
    values();
    resolving();
    entries();
    fitting();
    if (!g_failed) std::printf("display_choice_test: ok\n");
    return g_failed != 0;
}
