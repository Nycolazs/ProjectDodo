# Porting Project Dodo to a new platform

Project Dodo runs on Windows, Linux, macOS and Android. This page is for whoever brings it to another system, a game
console included: what a platform has to provide, how the four that exist are wired into the build, how to add a CI
job for a new one, the rules every port follows, and what we already know goes wrong on a console.

The runtime is written so that almost all of it is shared. A platform is one or a few `platform_<name>.cpp` files
that implement `runtime/src/platform.h`, a memory guard, and a branch in `CMakeLists.txt`. Everything else (the
kernel, the system services, the NVN graphics layer, the file system, the menus) is the same code everywhere.

## The rules

These are not negotiable, for a console port as for any other.

- **No game data in the repository.** No keys, no NSP, XCI or NCA, no extracted files, no recompiled code, no
  shaders, no pictures of the game. `tools/check_no_game_data.sh` refuses them; install it as a pre-commit hook
  (`ln -s ../../tools/check_no_game_data.sh .git/hooks/pre-commit`), and the *No game data* workflow
  (`.github/workflows/game_data.yml`) runs it on every pull request.
- **The port never reads NSP, XCI, NCA or keys.** The player brings the ExeFS and RomFS they extracted from their
  own copy with an emulator; a computer (the launcher, or `acnh_prepare`) turns them into a *game folder* (the
  recompiled code as a library, `romfs.pak`, `spirv.pak`), and the player on the console reads that folder. Nothing
  in the port decrypts, unpacks or installs anything of the game.
- **Published builds hold no game code.** The player loads the game's code from the game folder at run time
  (`game_folder.cpp`, `game_abi.cpp`; on Android `lib<game>_game.so`). A build with the game's code linked into the
  player (`NX_GAME_FROM_FOLDER=OFF`, or Android's `NX_ANDROID_GAME_IN_APP`) is for your own tests only and is never
  published or shared.
- **Open toolchains only.** Build with toolchains anyone may download and use: for the PS4 the
  [OpenOrbis toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain), for the PS5 the
  [ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk). Never a leaked or otherwise unlicensed vendor SDK,
  its headers, its libraries or code copied from it. A merge request built on one is refused, however well it runs.
- **State the licence of everything linked.** List each library the port links or bundles (the toolchain's C and
  C++ libraries, any graphics, audio or input library) with its licence in the merge request, and add it to the
  README's *License* section. Packages carry each one's licence text: `tools/copy_notice.sh` copies it, as the Linux
  package script does for every library it bundles.
- **A new platform starts as experimental.** It is built in CI as an experimental job (below), it is not in the
  release workflow, and the README calls it experimental until the maintainers decide otherwise.

## What a platform provides

### The platform interface

`runtime/src/platform.h` declares everything the runtime asks of the host OS, in the `nx::plat` namespace. Each
platform defines those functions in its own files:

| Platform | Files |
|---|---|
| Linux | `platform_linux.cpp`, `memguard_linux.cpp` |
| macOS | `platform_mac.cpp`, `memguard_mac.cpp` |
| Windows | `platform_win.cpp` (the OS) and `platform_sdl.cpp` (window, input, audio, file pickers), `memguard_win.cpp` |
| Android | `platform_android.cpp`, `platform_android_input.cpp`, `platform_android_audio.cpp`, `platform_android_rumble.cpp`, `platform_android_second_screen.cpp`, `memguard_android.cpp` |

Some of what `platform.h` declares is already implemented in shared files that only do real work on some systems:
`perf_hint.cpp`, `thermal.cpp` (Android's performance hints and thermal governor; nothing elsewhere),
`frame_stats.cpp`, `write_watch.cpp`, `touch_layout.cpp`, `input_script.cpp`, `app_icon.cpp` and `display_pick.cpp`
(computers: the window's icon, and the display it opens on). Start a new platform from the closest existing file
(`platform_linux.cpp` is the shortest complete one) and let the linker tell you what is still missing. Functions
behind `#if defined(__ANDROID__)` or `#if defined(_WIN32)` in `platform.h` are only for those systems.

The file's header comment should say, as the existing ones do, what the platform uses for each part (memory,
threads, window, input, audio, crash handler), where its data lives and how its settings are read.

### Memory: reservation and guest memory

Guest pointers are host pointers: the recompiled code reads and writes guest addresses directly, with no
translation. So the guest's address space has to exist in the host process **at fixed addresses**.
`runtime/include/nx/runtime.h` lays it out (the modules at `NX_BASE`, from `nx/cpu.h`, then the heap, alias, stack,
kernel and thunk regions), and `memory.cpp` (`memory_init`) reserves each range at startup, ending the process with
"cannot reserve ... the range is in use" when one is taken.

The platform provides three functions:

- `reserve(addr, size)`: the range exactly at `addr`, no access, no memory behind it yet. Linux and Android use
  `mmap` with `MAP_FIXED_NOREPLACE | MAP_NORESERVE` and check the address they got (older kernels take the flag as
  a hint); Windows uses `VirtualAlloc(MEM_RESERVE)`.
- `commit(addr, size)`: make part of a reserved range readable and writable. The guest heap
  (`svcSetHeapSize`), mapped memory and the kernel's own allocations go through it.
- `decommit(addr, size)`: give the memory back, reading as zeros afterwards. Only whole host pages are released; the
  part of a page shared with live data is zeroed instead (see the comment in `platform_linux.cpp`).

The reserved ranges add up to tens of GiB of address space (`kAliasSize` alone is 64 GiB); only what is committed
uses memory. A host that cannot reserve that much address space, or that hands out real memory at reservation time,
needs its own answer here, and the layout constants may need a platform branch like the ones macOS (everything
moved up by `kGuestShift`) and Android (the alias region below the modules, away from the zygote) already have.
Anything the host maps on its own (the executable, its libraries, the C library's heap, thread stacks) must stay out
of these ranges.

### Threads and their stacks

`start_thread(fn, arg, stack_size)` starts a detached host thread with at least `stack_size` bytes of stack;
`exit_thread`, `exit_process`, `sleep_ns`, `yield`, `set_thread_name`, `current_thread_id`, `monotonic_ns` and
`thread_cpu_ns` go with it. When the host cannot make the thread, `start_thread` logs the error and the stack size
asked for and returns false (`threads: no host thread (...) with a <n> KiB stack`). For a guest thread the kernel
then logs which one will never run, and the game carries on: nn::os ends the process on any error from
`svcStartThread`, so there is no error the game could be given there. A thread that never starts looks like a hang
much later, in whatever guest thread waits for it; that log line is its reason.

Every guest thread runs on its own host thread, and the recompiled code nests calls as deeply as the game does, on
the **host** stack. Two sizes matter:

- **Guest threads** (`svcStartThread` in `kernel.cpp`) get `NX_DEFAULT_THREAD_STACK_KIB` from
  `runtime/src/thread_stack.h`: 64 MiB by default, which the four existing platforms only reserve and commit as it
  is touched. A platform with little memory sets a smaller default for its build
  (`target_compile_definitions(... NX_DEFAULT_THREAD_STACK_KIB=<KiB>)`), and the setting `thread_stack_kib`
  (`NX_THREAD_STACK_KIB=<KiB>` on computers, `config.txt` on Android) overrides it at run time for tests. The value is
  kept between 1 MiB and 1 GiB, and the log says what was used: `threads: host stack <n> KiB per guest thread`.
- **The game's main thread** is started by each platform's own entry point, not by the kernel: 64 MiB in
  `platform_linux.cpp`, `platform_mac.cpp` and `platform_win.cpp`, 256 MiB in `platform_android.cpp`. The guest's
  own main-thread stack (16 MiB, `create_main_thread` in `main.cpp`) is guest memory, separate from it.

Also needed: C++ `thread_local` (the current guest CPU and thread are kept in it), and C++ exceptions that unwind
through the recompiled code. A guest `longjmp` is a thrown `nx::LongJmp` (`game_abi.cpp`), caught by the matching
guest `setjmp` frame; without working exceptions the game stops the first time it uses one.

### Files and the data root

`data_root()` is the folder the player reads the game folder from and writes saves, logs and settings to:
`NX_DATA_ROOT` or the game's `pc_data_root` on computers (`private/<game>` in a source checkout), the folder chosen
in the app on Android. `setting(key)` reads a player setting: `NX_<KEY>` environment variables on computers,
`config.txt` in the data folder on Android. A console without environment variables does what Android does.

The file functions (`fopen_utf8`, `ftell64`, `fseek64`, `read_at`, `make_dirs`) are thin wrappers; `read_at` must be
a positional read that is safe while other threads read the same `FILE` (`pread` on POSIX).

The file system service (`hle_fs.cpp`) serves some files from memory (the online flows, mods' patches) through a
temporary file. It uses `tmpfile()`, and where that fails (Android, consoles) a file in `<data root>/tmp` that is
deleted as soon as it is open (`temp_file.h`), logged once:
`fs: no system temporary file ... served through temporary files in <data root>/tmp`. Nothing for a platform to do
beyond letting the data root be written.

### Graphics: Vulkan through the NVN layer

The game draws with NVN, the Switch's graphics API. `runtime/src/nvn/` implements NVN on Vulkan (`nvn_vk.cpp` and
the files around it), and `vk_bridge.cpp`, `vk_swapchain.cpp` and `vk_present.cpp` handle the game's own Vulkan calls
and the window's swapchain. The Maxwell shaders reach the GPU as SPIR-V, converted when the game folder is prepared
(`spirv.pak`).

A platform provides the window and the Vulkan loader:

- `create_window`, `release_window`, `window_size`, `window_minimized`, `window_generation` and the rest of the
  display section of `platform.h`.
- `vulkan_get_instance_proc_addr()`: the loader's `vkGetInstanceProcAddr`.
- `vulkan_surface_extension()` and `vulkan_create_surface(...)`: the surface extension and surface for the native
  window.

`nvn_caps.cpp` logs what the device offers when it is made. The renderer is Vulkan only. A host with no Vulkan driver
needs either a Vulkan implementation for it or a second backend behind the NVN layer, as
[NATIVE_METAL.md](NATIVE_METAL.md) plans for Metal on Apple. That is the largest single piece of a console port; say
in the merge request which way it goes.

### Audio

`audio_open(done, channels)`, `audio_submit`, `audio_queued` and `audio_pause`: interleaved signed 16-bit samples at
48 kHz, 2 or 6 channels (Android always opens stereo). `done` is called, on any thread, when a submitted buffer has
been played. Linux, macOS and Windows use an SDL3 audio stream; Android uses AAudio
(`platform_android_audio.cpp`).

### Input

`read_pad` fills a `PadState` for player 1 (NpadButton bits, the console's layout: A is the right face button, B the
bottom one; sticks from -0x7FFF to 0x7FFF). `read_player_pad` gives players 2 to 4 where the host has several
controllers, `rumble` drives vibration. The touch screen, keyboard and settings-screen functions can do nothing on a
console that has no such input. Computers read SDL3 gamepads and the keyboard on the main thread into a snapshot
that `read_pad` copies.

The in-game settings screen (`runtime/src/ui/`, Dear ImGui on the game's Vulkan device) is built only when ImGui is
present; without it `ui_stub.cpp` stands in.

### Crash handler

The crash handler logs where the host and the guest were, then lets the process die:

- Linux, macOS and Android: `sigaction` for `SIGSEGV`, `SIGBUS`, `SIGILL` and `SIGFPE` (Android also `SIGABRT`,
  and it keeps the previous handlers, the system's crash reporter), with `SA_SIGINFO | SA_ONSTACK`. Linux gives the
  main thread a 1 MiB `sigaltstack`, so that a stack overflow there still leaves the handler a stack to run on; an
  alternate stack is per thread, so a platform that wants the same for the game's threads sets one on each.
- Windows: `SetUnhandledExceptionFilter`.

It first gives a fault to `write_watch_fault` (POSIX: write watches use page protection, `write_watch.cpp`) and
returns if that handled it. Then it logs the host pc and the guest's registers, `nx::backtrace(current_cpu())`,
`nx::log_recent_files()`, flushes, and re-raises with the default action. Copy `crash_handler` in
`platform_linux.cpp`; only reading the host pc from the signal context differs between systems.

### Memory guard

`start_memory_guard()` (`memguard_<platform>.cpp`) watches the process's footprint and ends it past
`NX_MEM_LIMIT_GB`, so a leak never pushes the machine into swap. On a console, use it to log the footprint (and the
free memory of each pool the system has) every 30 seconds: that is the first thing to read when it runs out.

## How the four platforms are wired in CMake

`CMakeLists.txt` builds the player as `${NX_GAME}` from `NX_RUNTIME_SOURCES` (the shared runtime), the NVN and Vulkan
files, and one branch per platform:

```cmake
if(ANDROID)            # NativeActivity: a shared library lib<game>.so, platform_android*.cpp, memguard_android.cpp
elseif(APPLE)          # SDL3 + MoltenVK from Homebrew, platform_mac.cpp, memguard_mac.cpp
elseif(UNIX)           # SDL3 + the system Vulkan loader, platform_linux.cpp, memguard_linux.cpp
else()                 # Windows: SDL3, platform_win.cpp + platform_sdl.cpp, memguard_win.cpp
endif()
```

Each branch adds its platform files, include directories (`runtime/include`, `runtime/src`, the game's folder, the
Vulkan headers) and libraries, and, with `NX_GAME_FROM_FOLDER`, defines `NX_GAME_DYNAMIC` and `NX_GAME_ABI` so the
player loads the game's library (`lib<game>_game`) from the game folder. The game's generated code is built per module
as `game_<module>` in the loop above, with the platform's own compile flags.

A console is selected with `NX_PLATFORM`, which its toolchain file sets (the toolchain file is passed with
`-DCMAKE_TOOLCHAIN_FILE`, as Android's comes from the NDK; `-DNX_PLATFORM=<name>` works too). Empty, the default,
means one of the four above. Near the top of `CMakeLists.txt`, before anything reads them, an
`if(NX_PLATFORM STREQUAL "<name>")` block sets the platform's defaults (forced, as a `CACHE ... FORCE`): the x86-64
level, `NX_RUST`, and whatever else the platform cannot build. An `NX_PLATFORM` that no block knows stops the
configure. A console toolchain usually looks like UNIX to CMake, so each of the platform's branches further down goes
**before** `elseif(UNIX)`: the player's (where a comment marks the place), e.g.:

```cmake
elseif(NX_PLATFORM STREQUAL "ps4")   # set by the toolchain file
    add_executable(${NX_GAME} ${NX_RUNTIME_SOURCES} runtime/src/platform_ps4.cpp runtime/src/memguard_ps4.cpp)
    target_include_directories(${NX_GAME} PRIVATE runtime/include runtime/src "${NX_GAME_DIR}" ...)
    target_compile_definitions(${NX_GAME} PRIVATE NX_DEFAULT_THREAD_STACK_KIB=2048)
```

and, if the game's code needs other flags than Linux's, the one in the `game_<module>` loop (marked the same way).

The player also links mbedTLS (fetched by CMake), the Rust library when cargo is there (`rust/rust.cmake`; `NX_RUST=OFF`
builds without it), zlib when found, and libvpx and libvorbis for the movies when found (without libvpx the movies
play black). Each of those has to build with the new toolchain or be left out.

An x86-64 console is built at an x86-64 level its CPU has: `NX_X86_LEVEL=v2` (SSE4.2, no AVX2 or FMA) for the PS4's
Jaguar cores (its `NX_PLATFORM` block forces it), `v3` for the PS5's Zen 2. The game's code is built without FMA
contraction either way, so its float results round as they do on the Switch.

The unit tests (`NX_TESTS=ON`, `ctest`) build without the game. Run them on the build machine; any that test code you
changed for the platform should pass with its compiler too.

## Adding an experimental CI job

`.github/workflows/build.yml` builds the release packages, one job per system, run by hand from the Actions tab. A new
platform does not go there until it is no longer experimental. Add its own workflow instead,
`.github/workflows/experimental.yml`, that builds the player without the game (as anyone can) and never publishes
anything:

```yaml
# Experimental platforms: the player built without the game, to see that it still compiles. Not a release.
name: Experimental

on:
  workflow_dispatch:
  pull_request:
    paths: ["runtime/**", "CMakeLists.txt", ".github/workflows/experimental.yml"]

permissions:
  contents: read

jobs:
  ps4:
    name: PS4 (experimental)
    runs-on: ubuntu-24.04
    continue-on-error: true   # a failure here never blocks a merge
    timeout-minutes: 60
    steps:
      - uses: actions/checkout@v7
      - name: Toolchain
        run: |
          # The open toolchain, a pinned release, checked against its SHA-256 (as tools/fetch_zig.py does for zig).
      - name: Build
        run: |
          cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=<the toolchain's file> \
                -DNX_GAME=acnh -DNX_GAME_FROM_FOLDER=ON -DNX_GEN_DIR="$RUNNER_TEMP/no-gen" -DNX_RUST=OFF
          cmake --build build
```

- `NX_GAME_FROM_FOLDER=ON` with an empty `NX_GEN_DIR` builds the player alone, with no generated code: the same
  build the release jobs make. CI never has game files to build anything else from.
- Pin every download (a release tag or commit, and its checksum) and say where it comes from.
- Use `continue-on-error: true` and keep the job out of `build.yml` while the platform is experimental.
- Upload nothing as a release. An artifact for testers, if any, is the player alone, like the other packages.

## PS4 (experimental)

A community fork ports Project Dodo to the PS4. What is here is groundwork for it, **experimental**: off by default,
not in any release, and nothing here is promised to run. It needs a **jailbroken console** (homebrew only), and it is
built with the open toolchain only ([OpenOrbis](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain)), never with
Sony's SDK or anything taken from it (the rules above).

What is in the tree now, shared and platform-neutral, so that the port's own pull requests stay small:

- **`NX_PLATFORM=ps4`** (`CMakeLists.txt`, the block near the top): forces `NX_X86_LEVEL=v2` (AMD Jaguar has no AVX2
  or FMA) and `NX_RUST=OFF` (no Rust target for the toolchain), then stops the configure with *the PS4 platform files
  are not in this tree yet*. The port replaces that message with its branches (above).
- **zstd without its trace hooks** (`ZSTD_NO_TRACE=1` on `libzstd_static`): they are weak symbols left undefined,
  which the PS4's loader refuses. Nothing used them on any platform.
- **`acnh_prepare --gen-only` and `--keep-gen`** (`prepare/README.md`): the recompiled C++ in the game folder's
  `gen/` without building any library (no zig needed), or kept after the libraries are built. For a platform that
  compiles the game's code into its own build. Both are off by default; a normal preparation is unchanged.
- **`__ORBIS__` guards** (the PS4 build defines it) in two shared files: `loader.cpp` writes `nx.log` in
  the data root, as Android does (`data_root()` is the app's own folder there, with nothing above it), and
  `bug_report.cpp` does not use SDL3, which the PS4 build has not (the report goes next to the logs).
- **Three platform hooks** in `runtime/src/platform.h`, declared for `__ORBIS__` and empty inline functions on every
  other platform; their calls in the shared code are built only for `__ORBIS__` (`prefault`'s is an empty inline
  elsewhere), so nothing changes elsewhere. The design is cvspaep's PS4 port's:
  - `set_guest_core(host_tid, core)`: a guest thread's core, at its start and on `svcSetThreadCoreMask` (`kernel.cpp`),
    so the port can spread the guest's threads over the console's cores (`NX_PS4_CORES`);
  - `place_frame_thread(role)`: once per thread and role, on its first `frame_thread_tick` (`frame_stats.cpp`), so the
    thread that replays and presents can have a core of its own;
  - `prefault(addr, size)`: committed guest memory made present before a host system call writes it (the sockets'
    `recv`, `hle_hostnet.cpp`), since the port maps guest memory on first touch and the OS kernel's writes to a page
    not mapped yet fail. `read_at` is the port's own, so it does this itself.

  The fork's other additions to `platform.h` are not in the interface: `direct_memory_free()` (read by nothing in
  the shared code: it stays in `memguard_ps4.cpp`), `content_root()` (the same folder as `data_root()` for now; game
  content inside a package is for later), `take_diag_request()` (a PS4 debugging request with no consumer in this
  tree) and `live_fsr()` (the quick menu changes FSR as the settings screen does: `setenv("NX_FSR", ...)`
  (not `NX_FSR_SHARP`, which would override the setting for good), then `config_set` of `video.upscaler` and
  `video.fsr_sharpness_pct`, whose generation the present step reads again).

What the port's own pull requests would bring:

- the platform files: `runtime/src/platform_ps4.cpp`, `memguard_ps4.cpp` and `runtime/src/ps4/` (video output and
  the Vulkan surface, the boot screen, the quick menu), implementing `platform.h` as it is (the three hooks above
  included) and adding nothing to it;
- the toolchain file that sets `NX_PLATFORM=ps4`, the PS4 branches in `CMakeLists.txt`, and the scripts that build
  the sysroot and the package;
- the graphics driver (Mesa's RADV on the PS4's GPU) and any other library it links, each with its licence;
- the experimental CI job (above).

Until the game's code is loaded from the game folder (a module loaded at run time, as the computers load
`lib<game>_game`), a PS4 build has the game's code compiled in: such a package is for the player's own console only,
built from their own game folder (`--gen-only`), and is never published or shared (the rules above). What the port
must meet before it can be considered for merging is listed in [ps4-merge-checklist.md](ps4-merge-checklist.md).

### PS4 boot screen assets

The boot screen (`runtime/src/ps4/ps4_boot_draw.cpp`) and the L3 + R3 quick menu (`ps4_menu.cpp`) read three files
from `/app0/boot`; without them the system splash stays and there is no menu. They are not committed:
`tools/ps4/make_boot_assets.py` (Python 3 and Pillow) writes them from the emblem (`tools/make_emblem.py`'s dodo on
the brand green) and Nunito Bold (`assets/fonts/Nunito-700.ttf`, SIL OFL 1.1); the same Pillow and FreeType give the
same bytes. The packaging script must call it on its stage folder (the package's `/app0`) before it builds the package
(the fork's scripts don't yet):

```sh
python3 -I tools/ps4/make_boot_assets.py --out "$STAGE/boot"
```

- `background.rgba`: 1920x1080, R G B A bytes, rows from the top, no header. The band the code draws in
  (x 300..1620, y 600..830: the bar, the stage, the percentage, the credit) is left plain.
- `font.bin`, `menu_font.bin`: "SMWF", cell_w and cell_h (u16 little-endian), first and count (u8), `count` advances
  (u8), then `count` RGBA cells of cell_w x cell_h; characters 32..126, since the code walks its strings byte by
  byte. `font.bin` (the boot texts and the menu's title) is drawn as it is: white with a dark outline.
  `menu_font.bin` is plain white glyphs, coloured and shadowed by the menu; its 42 px cells fit the menu's rows.

`--check DIR` checks three files against the loaders' rules (sizes, magic, the cell arithmetic, the layout's heights)
and `--preview DIR` also writes `boot.png` and `fonts.png`, what the console would draw. `tests/ps4_boot_assets_test.py`
(`python3 -I`, in `ctest`) checks a fresh set and that two runs give the same bytes.
The glyphs are a rendering of Nunito, so the package must carry `assets/fonts/OFL-Nunito.txt` (SIL OFL 1.1), as the
Android build does.

## Known pitfalls on a console

What we learned from the logs of a PS4 build that boots and plays the opening, then freezes.

### Little memory for the host

The PS4 gives a process only about 140 MiB of *flexible* memory, which the C library's heap and thread stacks come
from. That build's host heap (dlmalloc on a 256 MiB pool) plus a 2 to 4 MiB host stack for every guest thread
exhausts it. When it does, every stall sits in `nn::os::detail::ThreadManager::CreateThread`: the game creates
threads while holding its thread manager's lock, the host thread for the new one cannot be made, and every other
thread that touches the thread list waits on that lock. It looks like a deadlock in the game; it is the host out of
memory.

What helps:

- Keep the guest's memory (heap, alias, stacks, `kernel_alloc`) out of the small pool: back the guest ranges with the
  memory the console gives games in bulk, and leave the small pool to the host.
- Size the guest thread stacks for the platform (`NX_DEFAULT_THREAD_STACK_KIB`, above), and test the smallest value
  that plays the whole opening and an island trip with `NX_THREAD_STACK_KIB`.
- Look for `threads: no host thread` in the log: each one is a guest thread the host could not make.
- Log the free memory of each pool with the memory guard, so the next freeze says how much was left.

### An overflow heap must free into the heap that owns the pointer

If the host heap gets a second pool (an overflow `mspace`) when the first one fills, `free` and `realloc` must find
the pool each pointer came from and return it there: memory from the first pool given to the second one's `free`
corrupts both, and the failure comes long after, somewhere else. Keep the ranges of every pool and look the pointer up,
or use one allocator that grows by itself.

### No writable /tmp

The console has no writable `/tmp`, so `tmpfile()` fails. The file system service then uses `<data root>/tmp`
(above); the data root has to be writable. Anything else the port adds must not assume `/tmp` either.

### Slow storage

Reads from the console's storage ran at about 19 MB/s. Every load reads the game's files from `romfs.pak` at that
speed, so loads take many times longer than on a computer and can look like a hang. Before calling one a freeze, check
with `NX_TRACE_FS=1` (the files the game opens are logged) whether reads are still going on, and keep the game folder
on the fastest storage the console has.

### Two game threads that are always busy

The game keeps two worker threads running constantly. In a stall report (`stall:` lines) or a thread dump they always
show as running, whether the game is frozen or not. They are not the hang. Look instead at the threads that wait: the
hang report (`hang:` lines, written after 5 seconds without a frame, or when a file named `dump_threads` appears in the
data folder) gives each thread's state, what it waits on and, for a mutex, the handle of the thread that holds it, with
a guest backtrace. Follow the owner handles to the thread that is actually stuck.
