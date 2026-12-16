// Temporal AA's decisions that need no GPU (nvn_temporal.cpp), apart for tests/temporal_guard_test.cpp: the object
// motion history's room for a draw, and what a GPU hang with DLSS or FSR on does to the next start.
#pragma once

#include <cstdint>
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

// A GPU hang (gpu_hung, nvn_vk.cpp): whether config.ini's DLSS or FSR (`mode`) is turned off for the next start, so
// a hang in their path does not come back at every start before the title screen (#149). Only when they were running
// (`running`: not off, and not failed to start), chosen in config.ini (not by NX_TEMPORAL: `env_chosen`), and the
// guard is on (`guard`: NX_TAA_HANG_GUARD; "0" keeps them on whatever happens).
inline bool temporal_hang_turns_off(const std::string& mode, bool running, bool env_chosen, const char* guard) {
    if (guard && guard[0] == '0') return false;
    return running && !env_chosen && temporal_mode_runs(mode);
}

// The start after (video.temporal_hang = what was turned off): whether the player is told. Not when it is on again
// (chosen again in the launcher, or config.ini edited by hand): the note is only dropped then.
inline bool temporal_hang_tell(const std::string& hung, const std::string& mode) {
    return temporal_mode_runs(hung) && !temporal_mode_runs(mode);
}

}  // namespace nx::nvn
