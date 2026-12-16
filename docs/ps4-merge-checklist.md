# PS4 port: merge checklist

The PS4 port (`docs/PORTING.md`, "PS4") comes from a community fork, as an experimental platform, off by default. Its
pull requests are only considered for merging once each of these holds (necessary, not sufficient; no merge is
promised). The rules in `PORTING.md` apply as well.

- [ ] **The workflows are restored.** `.github/workflows/build.yml` and `discord-guard.yml` are as they are on `next`;
      the port removes or changes none of the repository's workflows.
- [ ] **One experimental workflow, read-only.** The PS4 job is in `.github/workflows/experimental.yml`
      (`PORTING.md`, "Adding an experimental CI job") with `permissions: contents: read`,
      `continue-on-error: true`, and no step that pushes, tags, comments or publishes anything.
- [ ] **A reproducible sysroot.** The toolchain and its sysroot are built by a script from pinned sources (a release
      tag or commit and its SHA-256 for each download), not unpacked from a prebuilt tarball.
- [ ] **No Sony libraries in packages.** No `.prx` or `.sprx` from the console's firmware or from Sony's SDK is
      committed, downloaded by a script, or put in a package; the package links only to what the console provides.
- [ ] **Licences listed for adapted code.** Every file adapted from another project (the platform layer, the graphics
      driver, the allocator, anything under `third_party/`) says where it comes from and under which licence; the pull
      request and the README's *License* section list them, and packages carry their licence texts.
- [ ] **Rebased onto `next`'s platform interface.** `platform_ps4.cpp` implements `runtime/src/platform.h` as it is on
      `next`: `bool start_thread(...)`, `thread_cpu_ns()`, `key_pressed(...)`, `key_typed(...)`,
      `last_input_device()`, `set_mouse_touch(..., hovers)`, and the PS4's three hooks (`set_guest_core`,
      `place_frame_thread`, `prefault`), which the shared code already calls. The port's `platform.h` changes no
      line of it: `direct_memory_free()` and `take_diag_request()` are declared in the port's own headers,
      `content_root()` is dropped (`data_root()`), and the quick menu changes FSR through the settings
      (`PORTING.md`, "PS4") instead of `live_fsr()`.
- [ ] **The shared helpers are used.** Thread stacks are sized with `thread_stack.h` (`NX_DEFAULT_THREAD_STACK_KIB` for
      the platform's default) and temporary files go through `temp_file.h`, instead of code of the port's own.
- [ ] **No game code inside a shared package.** A package that is published or shared holds the player alone. The
      game's code comes later from the game folder, as a module (PRX) the player loads at run time; until then a
      package with the game's code compiled in is built by each player for their own console only.
- [ ] **Boot assets come from `tools/ps4/make_boot_assets.py`, not committed binaries.** The package's
      `/app0/boot` (`background.rgba`, `font.bin`, `menu_font.bin`) is written by that script while the package is
      made (`PORTING.md`, "PS4 boot screen assets"); no `.rgba` or `.bin` art, and no art from the game, is committed.
      The package carries `assets/fonts/OFL-Nunito.txt`, as the Android build does.
- [ ] **Split into pull requests** that can each be reviewed on their own, for example: the toolchain and sysroot
      scripts; the platform files and the PS4 branches in `CMakeLists.txt`; the graphics driver; the packaging; the
      experimental workflow. Shared groundwork already in the tree (`NX_PLATFORM=ps4`, `ZSTD_NO_TRACE`,
      `acnh_prepare --gen-only`/`--keep-gen`, the `__ORBIS__` guards, the three platform hooks and their calls) is
      not repeated.
