// Which post effects smaa.cpp turns the game's SMAA on for, and the fields it sets and puts back around their draw
// (smaa.cpp, tests/smaa_scope_test.cpp).
#ifndef NX_GAMES_ACNH_SMAA_SCOPE_H
#define NX_GAMES_ACNH_SMAA_SCOPE_H

#include <cstdint>
#include <mutex>

#include "types/agl.h"

namespace nx {

constexpr int32_t kSmaaType = 2;  // FilterAA's antialias_type for SMAA

enum class SmaaSkip { none, no_config, param_988, no_init };

// SMAA is forced only on post effects with a config, whose own FilterAA+0x988 is above 0 (the draw and SMAA check it;
// NaN is not), and whose FilterAA's init was seen, so that its lookup textures were made.
inline SmaaSkip smaa_skip(bool has_config, float param_988, bool init_seen) {
    if (!has_config) return SmaaSkip::no_config;
    if (!(param_988 > 0)) return SmaaSkip::param_988;
    if (!init_seen) return SmaaSkip::no_init;
    return SmaaSkip::none;
}

// What a post effects' draw is given before smaa.cpp changes it.
struct SmaaFields {
    int32_t antialias_type;
    bool enable;
    agl::PostEffectsConfig* config;  // put back in this one even if the draw points the post effects elsewhere
    bool filter_aa;                  // in the config, which other post effects may share
};

inline SmaaFields smaa_force(agl::PostEffects& p) {
    const SmaaFields saved{p.aa.antialias_type, p.aa.enable, p.config, p.config->filter_aa};
    p.aa.antialias_type = kSmaaType, p.aa.enable = true, p.config->filter_aa = true;
    return saved;
}

inline void smaa_restore(agl::PostEffects& p, const SmaaFields& saved) {
    p.aa.antialias_type = saved.antialias_type, p.aa.enable = saved.enable, saved.config->filter_aa = saved.filter_aa;
}

// The FilterAA inits seen (their x0), and the post effects' decisions already logged. An init's x0 counts for the post
// effects that hold it: from the post effects' start to its FilterAA (offsetof(PostEffects, aa)), so that it matches
// whether the init is given the FilterAA (expected) or the post effects. Bounded: a full list takes no more, and says
// so once.
class SmaaScope {
public:
    static constexpr int kMax = 32;

    // Records an init; true once, for the first init that finds the list full (not recorded; the caller logs it).
    bool init_seen(uint64_t init_this) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (int i = 0; i < inits_; i++)
            if (init_[i] == init_this) return false;
        if (inits_ < kMax) {
            init_[inits_++] = init_this;
            return false;
        }
        if (inits_full_logged_) return false;
        inits_full_logged_ = true;
        return true;
    }

    bool initialized(uint64_t post_effects) const {
        std::lock_guard<std::mutex> lock(mutex_);
        for (int i = 0; i < inits_; i++)
            if (init_[i] >= post_effects && init_[i] - post_effects <= offsetof(agl::PostEffects, aa)) return true;
        return false;
    }

    // Whether this post effects' decision is logged now: true the first time the pair is seen, false after (and once
    // the list is full, except for the one call that reports it through full).
    bool first_seen(uint64_t post_effects, SmaaSkip decision, bool* full = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (full) *full = false;
        for (int i = 0; i < seens_; i++)
            if (seen_[i] == post_effects && seen_decision_[i] == decision) return false;
        if (seens_ < kMax) {
            seen_[seens_] = post_effects, seen_decision_[seens_++] = decision;
            return true;
        }
        if (!full_logged_ && full) full_logged_ = true, *full = true;
        return false;
    }

private:
    mutable std::mutex mutex_;
    uint64_t init_[kMax] = {}, seen_[kMax] = {};
    SmaaSkip seen_decision_[kMax] = {};
    int inits_ = 0, seens_ = 0;
    bool full_logged_ = false, inits_full_logged_ = false;
};

}  // namespace nx

#endif
