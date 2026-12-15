// The host stack of each guest thread (kernel.cpp, svcStartThread). The recompiled code's calls nest as deeply as the
// game's, on the host stack, so it is big: 64 MiB, which Windows, Linux, macOS and Android only reserve and commit as
// it is touched. A platform that has little memory, or commits a thread's whole stack when it starts (a console), sets
// a smaller default for its build with -DNX_DEFAULT_THREAD_STACK_KIB=<KiB>. The setting thread_stack_kib
// (NX_THREAD_STACK_KIB on computers, config.txt on Android) overrides either, between kThreadStackMinKiB and
// kThreadStackMaxKiB. The game's main thread is not one of these: each platform's entry point starts it (docs/PORTING.md).
#pragma once

#include <cstddef>
#include <cstdlib>
#include <string>

#ifndef NX_DEFAULT_THREAD_STACK_KIB
#define NX_DEFAULT_THREAD_STACK_KIB (64 * 1024)
#endif

namespace nx {

inline constexpr size_t kThreadStackDefaultKiB = NX_DEFAULT_THREAD_STACK_KIB;
inline constexpr size_t kThreadStackMinKiB = 1024;  // below it the game's deeper calls overflow at once
inline constexpr size_t kThreadStackMaxKiB = 1024 * 1024;
static_assert(kThreadStackDefaultKiB >= kThreadStackMinKiB && kThreadStackDefaultKiB <= kThreadStackMaxKiB,
              "NX_DEFAULT_THREAD_STACK_KIB out of range");

// The stack in bytes for the setting's value: the build's default when it is empty or not a whole number of KiB, else
// the value kept in range.
inline size_t thread_stack_bytes(const std::string& setting) {
    size_t kib = kThreadStackDefaultKiB;
    if (!setting.empty()) {
        char* end = nullptr;
        const unsigned long long v = std::strtoull(setting.c_str(), &end, 10);
        if (setting[0] >= '0' && setting[0] <= '9' && *end == '\0') {  // strtoull would take " -4096" as huge
            kib = v < kThreadStackMinKiB ? kThreadStackMinKiB : v > kThreadStackMaxKiB ? kThreadStackMaxKiB : size_t(v);
        }
    }
    return kib << 10;
}

}  // namespace nx
