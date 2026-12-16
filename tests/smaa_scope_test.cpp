// SMAA's scope (games/acnh/smaa_scope.h): which post effects it is forced on, and the fields put back after the draw.
// Standalone:
//   c++ -std=c++20 -Igames/acnh -Iruntime/include tests/smaa_scope_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>

#include "smaa_scope.h"

namespace {

int g_failed = 0;
void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

using nx::SmaaSkip;

void skip() {
    EXPECT(nx::smaa_skip(true, 1.0f, true) == SmaaSkip::none);
    EXPECT(nx::smaa_skip(true, 0.001f, true) == SmaaSkip::none);
    EXPECT(nx::smaa_skip(true, 0.0f, true) == SmaaSkip::param_988);
    EXPECT(nx::smaa_skip(true, -0.0f, true) == SmaaSkip::param_988);
    EXPECT(nx::smaa_skip(true, -1.0f, true) == SmaaSkip::param_988);
    EXPECT(nx::smaa_skip(true, std::nanf(""), true) == SmaaSkip::param_988);
    EXPECT(nx::smaa_skip(true, 1.0f, false) == SmaaSkip::no_init);
    EXPECT(nx::smaa_skip(true, 0.0f, false) == SmaaSkip::param_988);
    EXPECT(nx::smaa_skip(false, 1.0f, true) == SmaaSkip::no_config);
}

void force_restore() {
    auto p = std::make_unique<agl::PostEffects>();
    auto shared = std::make_unique<agl::PostEffectsConfig>();
    p->config = shared.get();
    p->aa.antialias_type = 0, p->aa.enable = false, shared->filter_aa = false;

    const nx::SmaaFields saved = nx::smaa_force(*p);
    EXPECT(p->aa.antialias_type == nx::kSmaaType && p->aa.enable && shared->filter_aa);
    EXPECT(saved.antialias_type == 0 && !saved.enable && !saved.filter_aa && saved.config == shared.get());
    nx::smaa_restore(*p, saved);
    EXPECT(p->aa.antialias_type == 0 && !p->aa.enable && !shared->filter_aa);

    // Values the game set are put back as they were, not cleared.
    p->aa.antialias_type = 1, p->aa.enable = true, shared->filter_aa = true;
    nx::smaa_restore(*p, nx::smaa_force(*p));
    EXPECT(p->aa.antialias_type == 1 && p->aa.enable && shared->filter_aa);

    // The config the fields came from is the one put back, even if the draw pointed elsewhere.
    auto other = std::make_unique<agl::PostEffectsConfig>();
    other->filter_aa = false, shared->filter_aa = false;
    const nx::SmaaFields s2 = nx::smaa_force(*p);
    p->config = other.get();
    nx::smaa_restore(*p, s2);
    EXPECT(!shared->filter_aa && !other->filter_aa);
}

void scope() {
    nx::SmaaScope s;
    const uint64_t field = 0x10000000, menu = 0x20000000;
    EXPECT(!s.initialized(field) && !s.initialized(menu));
    s.init_seen(field + offsetof(agl::PostEffects, aa));  // the init given the FilterAA
    EXPECT(s.initialized(field));
    EXPECT(!s.initialized(menu));
    nx::SmaaScope t;
    t.init_seen(menu);  // the init given the post effects
    EXPECT(t.initialized(menu) && !t.initialized(field));
    nx::SmaaScope u;
    u.init_seen(menu + offsetof(agl::PostEffects, aa) + 1);  // past the post effects' FilterAA start: not it
    EXPECT(!u.initialized(menu));
    u.init_seen(menu - 1);
    EXPECT(!u.initialized(menu));

    // Logged once per post effects and decision.
    EXPECT(s.first_seen(menu, SmaaSkip::no_init));
    EXPECT(!s.first_seen(menu, SmaaSkip::no_init));
    EXPECT(s.first_seen(menu, SmaaSkip::param_988));
    EXPECT(s.first_seen(field, SmaaSkip::none));
    EXPECT(!s.first_seen(field, SmaaSkip::none));

    // Bounded: past kMax pairs nothing more is logged, and the one call that finds it full is told.
    nx::SmaaScope b;
    for (int i = 0; i < nx::SmaaScope::kMax; i++) EXPECT(b.first_seen(0x1000 + i, SmaaSkip::none));
    bool full = false;
    EXPECT(!b.first_seen(0x9000, SmaaSkip::none, &full) && full);
    EXPECT(!b.first_seen(0x9001, SmaaSkip::none, &full) && !full);
    EXPECT(!b.first_seen(0x1000, SmaaSkip::none, &full) && !full);
    for (int i = 0; i < nx::SmaaScope::kMax; i++) EXPECT(!b.init_seen(0x100000 + i * 0x1000));
    EXPECT(!b.init_seen(0x100000));  // already kept
    EXPECT(b.init_seen(0x100000 + nx::SmaaScope::kMax * 0x1000));  // the first that does not fit: logged
    EXPECT(!b.init_seen(0x100000 + (nx::SmaaScope::kMax + 1) * 0x1000));  // once
    EXPECT(b.initialized(0x100000) && !b.initialized(0x100000 + (nx::SmaaScope::kMax + 1) * 0x1000));
}

}  // namespace

int main() {
    skip();
    force_restore();
    scope();
    if (g_failed) {
        std::printf("%d failed\n", g_failed);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
