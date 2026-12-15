// The screen the game's window opens on, and goes full screen on (video.monitor; display_choice.h), on computers.
// The window is made centered on that display; full screen then covers the display the window is on. Automatic, or a
// display that is not connected now: the window is made as before (where the system puts it).
// Wayland's compositor places windows itself: there the choice is a wish it may not follow.
#include <SDL3/SDL.h>

#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nx/runtime.h>

#include "config.h"
#include "display_choice.h"
#include "platform.h"

namespace nx::plat {

namespace {
// The list as SDL had it on the main thread (at the window's making, and when a display comes or goes): the settings
// screen is drawn on another thread, where SDL's video calls are not to be made.
std::mutex g_mu;
std::vector<std::pair<uint32_t, std::string>> g_displays;
}  // namespace

void refresh_displays() {
    std::vector<std::pair<uint32_t, std::string>> out;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        for (int i = 0; i < n; i++) {
            const char* name = SDL_GetDisplayName(ids[i]);
            out.push_back({ids[i], name ? name : ""});
        }
        SDL_free(ids);
    }
    std::lock_guard lk(g_mu);
    g_displays = std::move(out);
}

std::vector<std::pair<uint32_t, std::string>> displays() {
    std::lock_guard lk(g_mu);
    return g_displays;
}

uint32_t chosen_display() {
    // NX_MONITOR set before the game (a script) wins over the setting, as the other NX_* switches.
    const char* e = config_env_override("NX_MONITOR");
    const std::string value = e ? std::string(e) : config_get("video.monitor", "auto");
    refresh_displays();  // also for the settings' list when no display is chosen
    const DisplayChoice c = parse_display_choice(value);
    if (c.index < 1) return 0;
    const auto list = displays();
    std::vector<std::string> names;
    for (const auto& d : list) names.push_back(d.second);
    const int at = resolve_display(c, names);
    if (at < 0) {
        nx::log("display: %s is not connected; the system's choice instead", value.c_str());
        return 0;
    }
    nx::log("display: %s", value.c_str());
    return list[size_t(at)].first;
}

SDL_Window* create_window_on_chosen_display(const char* title, int w, int h, uint64_t flags) {
    const SDL_DisplayID d = chosen_display();
    SDL_Rect u{};
    if (d && SDL_GetDisplayUsableBounds(d, &u)) fit_window_size(w, h, u.w, u.h);  // its title bar on that screen
    // SDL_CreateWindow's own position when none is given: SDL_WINDOWPOS_UNDEFINED.
    const int pos = d ? int(SDL_WINDOWPOS_CENTERED_DISPLAY(d)) : int(SDL_WINDOWPOS_UNDEFINED);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, pos);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, pos);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, int64_t(flags));
    SDL_Window* window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    return window;
}

}  // namespace nx::plat
