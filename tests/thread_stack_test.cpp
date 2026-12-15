// thread_stack.h: a guest thread's host stack, the build's default or the setting thread_stack_kib kept in range.
#include "thread_stack.h"

#include <cstdio>

#ifndef EXPECT_DEFAULT_KIB
#define EXPECT_DEFAULT_KIB (64 * 1024)  // the computers' and Android's: unchanged unless a build sets another
#endif

static int g_failed = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), g_failed++)))

int main() {
    using nx::thread_stack_bytes;
    const size_t def = nx::kThreadStackDefaultKiB << 10;
    CHECK(nx::kThreadStackDefaultKiB == EXPECT_DEFAULT_KIB);
    CHECK(thread_stack_bytes("") == def);
    for (const char* bad : {"abc", "2048k", "12 MiB", "-4096", " -4096", " 2048", "+2048", "", " "}) CHECK(thread_stack_bytes(bad) == def);
    CHECK(thread_stack_bytes("2048") == 2048u << 10);
    CHECK(thread_stack_bytes("4096") == 4096u << 10);
    CHECK(thread_stack_bytes("1") == nx::kThreadStackMinKiB << 10);
    CHECK(thread_stack_bytes("0") == nx::kThreadStackMinKiB << 10);
    CHECK(thread_stack_bytes("99999999999") == nx::kThreadStackMaxKiB << 10);
    if (g_failed) return 1;
    std::printf("thread_stack: ok\n");
    return 0;
}
