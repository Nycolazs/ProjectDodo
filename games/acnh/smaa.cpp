// video.antialiasing = smaa: the game's own SMAA. 3.0.3's agl has it (FilterAA type 2, main+3941d70, with its shaders
// in agl_technique_pfx.sharcb and its lookup textures in main), but ships it off: env.baglfila sets enable false and
// the post effects' filter_aa is clear. The Switch 2 Edition runs an SMAA of its own in the same place (main+3c1ee00
// there, before the UI is drawn). Two detours turn 3.0.3's on: FilterAA's init makes the lookup textures, and before
// each post-effect draw the type, enable and filter_aa are set again (the env files are applied again on every scene
// change). Read at start: the textures are made once, at boot.
// The draw runs for every post effects, and their config may be shared. This narrows the forcing: SMAA is forced only
// on post effects whose own FilterAA+0x988 is above 0 and whose FilterAA's init was seen (its lookup textures made),
// and the three fields are put back after the draw, so nothing is left set for other users (smaa_scope.h). It was set
// for all, and never put back, when the full-screen menus' animated backgrounds were seen black with SMAA on (#71;
// AA off or FXAA does not do it). Not yet confirmed to fix them: the log lines "SMAA on (the game's own) for the post
// effects at ..." and "SMAA left off for the post effects at ..." tell which case it is (the menus' post effects left
// off, or the same post effects as the field's, where SMAA itself would be the cause). The settings call SMAA
// experimental.
#include <cstdint>
#include <string>

#include <nx/guest.h>
#include <nx/runtime.h>

#include "acnh_types.h"
#include "config.h"
#include "mods.h"
#include "smaa_scope.h"

namespace nx {

namespace {

constexpr uint64_t kFilterAAInit = 0x393b6e0, kPostEffectsDraw = 0x3939550;

SmaaScope g_scope;

void filter_aa_init(CPU& c, uint64_t address, Fn original, int) {
    const uint64_t self = c.x[0];  // the FilterAA (x0 is lost by the call)
    as<agl::FilterAAInit>(c.x[1])->smaa_textures = true;
    call_past_detour(c, address, original);
    if (g_scope.init_seen(self))
        log("acnh: SMAA: more FilterAA inits than are kept; the post effects of the rest stay off");
    log("acnh: SMAA's lookup textures made (FilterAA at %#llx)", (unsigned long long)self);
}

void post_effects_draw(CPU& c, uint64_t address, Fn original, int) {
    const uint64_t self = c.x[0];
    auto* p = as<agl::PostEffects>(self);
    const SmaaSkip skip = smaa_skip(p->config != nullptr, p->aa.param_988, g_scope.initialized(self));
    bool full = false;
    if (g_scope.first_seen(self, skip, &full)) {
        const unsigned long long at = self;
        if (skip == SmaaSkip::none) log("acnh: SMAA on (the game's own) for the post effects at %#llx", at);
        else
            log("acnh: SMAA left off for the post effects at %#llx: %s", at,
                skip == SmaaSkip::no_config   ? "no config"
                : skip == SmaaSkip::param_988 ? "its FilterAA+0x988 is not above 0"
                                              : "its FilterAA's init was not seen");
    } else if (full) {
        log("acnh: SMAA: more post effects than are logged; the rest are not");
    }
    if (skip != SmaaSkip::none) return call_past_detour(c, address, original);
    const SmaaFields saved = smaa_force(*p);
    call_past_detour(c, address, original);
    smaa_restore(*p, saved);
}

}  // namespace

void smaa_install(uint64_t main) {  // game.cpp, 3.0.3 only
    const char* e = config_env_override("NX_AA");
    if ((e ? std::string(e) : config_get("video.antialiasing", "off")) != "smaa") return;
    if (!set_detour(main + kFilterAAInit, filter_aa_init, 0) || !set_detour(main + kPostEffectsDraw, post_effects_draw, 0))
        log("acnh: SMAA unavailable: no function at main+%llx or main+%llx", (unsigned long long)kFilterAAInit,
            (unsigned long long)kPostEffectsDraw);
}

}  // namespace nx
