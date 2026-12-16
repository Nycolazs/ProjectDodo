// Temporal AA's decisions that need no GPU (nvn_temporal.cpp), apart for tests/temporal_guard_test.cpp: the object
// motion history's room for a draw, and what a GPU hang with DLSS or FSR on does to the next start.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>

namespace nx::nvn {

// The object motion history (ObjectMotion::kPerFrame vertices a frame): whether a draw's `range` vertices times its
// `instances` fit in what the frame has left after `used`. Counted in 64 bits: a product past 2^32 wrapped to a small
// number, passed, and the draw's vertex shaders wrote far past the buffer (NVIDIA loses the device on that). A draw
// with nothing to keep (an empty or wrapped range) does not fit.
inline bool motion_slots_fit(uint32_t range, uint32_t instances, uint32_t used, uint32_t per_frame) {
    const uint64_t need = uint64_t(range) * uint64_t(instances);
    return need != 0 && used <= per_frame && need <= uint64_t(per_frame - used);
}

// video.temporal's values that run DLSS or FSR (nvn_temporal.cpp, backend_of).
inline bool temporal_mode_runs(const std::string& mode) { return mode == "fsr" || mode == "dlaa" || mode == "dlss"; }

// How long after DLSS's or FSR's first frame a GPU hang is taken as theirs: 300 presents, 10 s at 30 fps (5 s at 60).
// #149 hung on their first or second frame, and a hang is seen one or two submits late (two in flight), or after the
// 2 s fence timeout (60 frames at 30 fps): all well inside. A hang later in the session (a game shader on another
// island, hours in) is not blamed on them.
constexpr uint64_t kTemporalHangFrames = 300;

// `first`: the present of DLSS's or FSR's first frame in this session (`ran`: there was one), `now`: the present the
// GPU hung at.
inline bool temporal_hang_in_window(bool ran, uint64_t first, uint64_t now) {
    return ran && now >= first && now - first <= kTemporalHangFrames;
}

// A GPU hang (gpu_hung, nvn_vk.cpp): whether config.ini's DLSS or FSR (`mode`) is turned off for the next start, so
// a hang in their first frames does not come back at every start before the title screen (#149). Only when they had
// just started (`fresh`: temporal_hang_in_window, and not off or failed to start), chosen in config.ini (not by
// NX_TEMPORAL: `env_chosen`), and the guard is on (`guard`: NX_TAA_HANG_GUARD; "0" keeps them on whatever happens).
inline bool temporal_hang_turns_off(const std::string& mode, bool fresh, bool env_chosen, const char* guard) {
    if (guard && guard[0] == '0') return false;
    return fresh && !env_chosen && temporal_mode_runs(mode);
}

// video.temporal_hang: what was turned off, the mode and "+fg" when AMD frame generation went with it.
inline std::string temporal_hang_note(const std::string& mode, bool frame_gen) {
    return mode + (frame_gen ? "+fg" : "");
}
inline std::string temporal_hang_mode(const std::string& note) { return note.substr(0, note.find('+')); }
inline bool temporal_hang_frame_gen(const std::string& note) {
    return note.size() > 3 && note.compare(note.size() - 3, 3, "+fg") == 0;
}

// The start after: whether the player is told. Not when it is on again (chosen again in the launcher, or config.ini
// edited by hand): the note is only dropped then.
inline bool temporal_hang_tell(const std::string& note, const std::string& mode) {
    return temporal_mode_runs(temporal_hang_mode(note)) && !temporal_mode_runs(mode);
}

// A translated text's "{}", one after the other, by `args` (missing ones left as they are).
inline std::string fill_braces(std::string text, std::initializer_list<std::string> args) {
    size_t at = 0;
    for (const std::string& a : args) {
        at = text.find("{}", at);
        if (at == std::string::npos) break;
        text.replace(at, 2, a);
        at += a.size();
    }
    return text;
}

}  // namespace nx::nvn
