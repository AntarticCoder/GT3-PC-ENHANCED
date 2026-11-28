# GT3 PC on the PS Vita

A port of GT3 PC Enhanced to the PlayStation Vita, built with
[VitaSDK](https://vitasdk.org). The Windows build is unchanged: every Vita
change is either portable code that both builds share or code behind
`#ifdef _WIN32` / `__vita__`.

**Status: phase 1 of 4.** The game, the engine and the platform core
compile for the Vita. The executable doesn't link yet, so there's no
`.vpk`, because the display, input and audio back ends and the renderer's
GXM back end are still to come (see [Roadmap](#roadmap)).

## Why the Vita fits

- **32-bit.** The game's data files hold 32-bit pointers that the game
  relocates in place, so the port has to be 32-bit. The Vita's Cortex-A9 is
  32-bit ARM, little-endian like the PS2's EE and x86.
- **Memory.** The PS2 had 32 MB, and the game's heap holds about 29 MB in a
  race. A Vita application gets about 365 MB.
- **Graphics.** The game draws at the PS2's 640 x 448. The Vita's screen is
  960 x 544.

The CPU is the tight part. The PC build runs the cars' physics on several
threads and decodes the GS command stream on the CPU. On a 444 MHz Cortex-A9
the renderer's CPU side has to stay lean (see [Renderer](#renderer)).

## Building

Install [VitaSDK](https://vitasdk.org) and set `VITASDK`, then:

```bash
cmake -S . -B build-vita -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build-vita -j
```

This builds the libraries: `gt3_game`, `gt3_engine`, `gt3_platform`,
`gt3_sound_native`, `gt3_media` and `gt3_render`. Once the remaining modules
exist, `-DGT3PC_VITA_EBOOT=ON` links `eboot.bin` and `gt3pc.vpk`
(title ID `GT3PC_VITA_TITLE_ID`, `GTPC00003` by default).

### Compile check without VitaSDK

Any 32-bit ARM GCC can build the same libraries against the
[vita-headers](https://github.com/vitasdk/vita-headers). This is how the port
is checked where VitaSDK isn't installed (Ubuntu: `g++-arm-linux-gnueabihf`):

```bash
cmake -S . -B build-vita-check -DCMAKE_TOOLCHAIN_FILE=<a toolchain file naming arm-linux-gnueabihf-gcc/g++> -DGT3PC_TARGET_VITA=ON -DGT3PC_VITA_HEADERS=<vita-headers>/include
```

Set `GT3PC_VITA_SQLITE_DIR` to a folder holding `sqlite3.h` when the build
can't download SQLite.

## Installing (once a .vpk exists)

The Vita build doesn't install game files itself. The PC launcher's install
converts the disc's files: the databases to SQLite, the movies' preview
frames to PNG, the `.ads` songs to `.wav`. Use it:

1. Install the game with the GT3 launcher on a PC, as for the PC build.
2. Copy the PC game folder's `data_US` (or `data_EU`, `data_JP`) folder and
   `gt3pc.ini` to `ux0:data/gt3pc/` on the Vita.
3. Install `gt3pc.vpk` with VitaShell.

`ux0:data/gt3pc/` is the Vita's game folder (`paths::kVitaRoot`): the log
(`gt3pc.log`), the memory cards and the settings live there, as they do
beside `gt3pc.exe` on the PC.

## How the port is built

### The decompiled code (`src/game`, `src/engine`)

The decomp is GNU C++, so GCC reads it as written. All 607 files compile
for the Cortex-A9 (`-mcpu=cortex-a9 -mfpu=neon -mthumb -mfloat-abi=hard`).
What had to change, all portable:

| Where | What |
|---|---|
| `include/pc_prelude.h` | MSVC runtime names the port's code uses (`_stricmp`, `_byteswap_ulong`, `_alloca`, `intptr_t`), mapped to POSIX/GCC off Windows |
| `include/libc.h` | libstdc++'s `<cstdlib>`, `<cstdio>`, `<cmath>` `#undef` `malloc`, `free`, `printf`, `rand`, `qsort`, `sinf`... and the prelude maps those to the game's own heap, printf, RNG and fast math. On GCC those headers are now included before the mappings, so a later `#include <algorithm>` can't silently switch a game file to the C library's heap or `rand`. `std::rand` and the like name the mapped functions, as with MSVC |
| `pgl_font.cpp` `fmt_vprintf` | Took a `va_list` cast to a `char *` (MSVC x86's `va_list`). ARM EABI's `va_list` is a struct, so it now takes a `va_list` and copies it |
| `sound_seq.cpp` `snd_voice_alloc` | A `goto` jumped over an initialization (MSVC accepts it, C++ doesn't); the declaration now has its own block |
| `T414_race_random.cpp` | The COP0 Random register came from x86's `__rdtsc`, which ARM user mode can't read; it now uses the monotonic clock (`pc_clock_ns`) |
| `pc_physics_threads.cpp` | The x87/SSE control words passed to the physics workers are ARM's FPSCR on ARM; `_mm_pause` is `yield` |
| `system_drivers_internal.h` | `_gp` declared with C linkage, as everywhere else |

Build options match MSVC's: `-fpermissive` for `/permissive`, and
`-fno-threadsafe-statics` for `/Zc:threadSafeInit-`. That second one matters:
a static's guard lock would deadlock when the EE scheduler switches threads
inside its constructor.

### The FPU mode

Game threads run in the EE's FPU mode: round toward zero, denormals flushed.
That keeps the physics and replays closest to the PS2. On the PC that's the
x87/SSE control words; on the Vita it's VFP's FPSCR (RMode = 3, FZ = 1).
`platform/fpu.h` has both behind one interface. The compiler emits NEON,
which always rounds to nearest, for float arithmetic only under
`-ffast-math`, so the port must never use it.

### The platform layer (`src/platform`)

| Module | On the Vita |
|---|---|
| `scheduler.cpp` (the EE kernel's threads, semaphores, vblank interrupts, alarms) | POSIX threads (VitaSDK's pthreads). The timer thread waits on a condition variable and runs at the highest user priority. A terminated thread's stack is abandoned with `pthread_exit`, as the EE does. Verified on a Linux host: priority preemption, semaphore wake-ups, thread exit, `DelayThread` timing, 59.94 Hz vblanks |
| `paths.cpp` | The game folder is `ux0:data/gt3pc/` (`--root` names another) |
| `log.cpp` | `gt3pc.log` plus the kernel's debug output (`sceClibPrintf`) |
| `pc_time.cpp` | Calendar arithmetic replaces `SYSTEMTIME`. The Vita's RTC gives the time zone |
| `heap_arena.cpp` | The game heap comes from the C library's: 192, 128, 96 or 64 MB, whichever fits (`_newlib_heap_size_user`: 330 MB) |
| `settings.cpp`, `language.cpp`, `gcf_tables.cpp`, `sqlite_file.cpp` | Ported |
| `compat/ini.cpp` | `GetPrivateProfileStringA` and its siblings over a portable INI reader/writer, so `gt3pc.ini` from the PC reads the same. About 190 calls stay as they are |
| `compat/utf.cpp` | UTF-8 and wide strings: UTF-16 on Windows, UTF-32 on the Vita |
| `vita/path_wrap.cpp` | About 130 paths are built with Windows' `\`. The executable is linked with `--wrap` for the C library's path functions (`fopen`, `open`, `stat`, `mkdir`, `opendir`, `rename`...), which turn `\` into `/`. That covers SQLite's and libchdr's opens too |
| `vita/main.cpp` | The entry point: clocks at 444/222/222 MHz, then WinMain's startup order |

## Roadmap

### Phase 2: display and renderer

The renderer (`src/engine/pgl/native`, about 25,000 lines) is pgl's native
side on Direct3D 11. It's a PS2 Graphics Synthesizer emulator built around
one HLSL ubershader (`pgl_d3d.cpp`): texture formats and CLUTs read with
integer `Load`s, alpha test, destination alpha, fog, MSAA resolves, depth
written from pixel shaders, and a geometry shader. The hardware-independent
half already builds for the Vita: GS texture formats, layouts and decoding,
the VU1 model decoder, the GS state, and the math.

The Vita back end draws through GXM (or vitaGL over it), at 960 x 544:

- `platform/vita/display.cpp`: the GXM context and display buffers
  (`platform/vita/display.h`).
- The command list's executor, `pgl_exec.cpp`'s D3D calls, behind a back end
  interface with a D3D 11 and a GXM implementation.
- The shaders in Cg for the SGX543, which has no integer texel loads and no
  geometry shaders:
  - CLUT textures expanded to RGBA when they're uploaded, not looked up in
    the shader.
  - Sprites expanded to quads on the CPU.
  - Depth written from the shader replaced with depth-tested copies.
  - MSAA through GXM's own 4x.
- Render targets: the GS's frame buffers as GXM color surfaces; the
  framebuffer feedback effects (bloom, the road's reflection) as copies.
- The PC's quality options that don't fit the Vita are off: supersampling,
  AGSS, FXAA, high-resolution reflections.

### Phase 3: input, audio and the remaining platform modules

| Module | Vita back end |
|---|---|
| `window.cpp` | The process thread's loop: the system's events (suspend, resume, PS button), `request_close` |
| `gamepad.cpp`, `pad_pc.cpp`, `input_map.cpp` | `SceCtrl` (with the L2/R2/L3/R3 of a paired controller on a PS TV), the rear touch panel for the extra buttons; keyboard mappings dropped |
| `audio.cpp` | `SceAudioOut` at 48 kHz on the scheduler's clock (the native SPU2 already builds) |
| `host_file.cpp`, `disc.cpp`, `memcard.cpp`, `save_folders.cpp` | POSIX file I/O (wide paths through `compat/utf.h`) |
| `param_db.cpp` | EUC-JP conversion without Windows' code page 20932: a JIS X 0208 table generated at build time |
| `ui_text.cpp` | The interface's languages from `lang/*.po` files, not Windows resources |
| `png_image.cpp` | A PNG decoder over the launcher's inflate, not WIC |
| `overlay.cpp`, `settings_menu.cpp`, the OSDs | Drawn by the GXM back end, driven by the Vita's buttons |
| SQLite | Built with a VFS fit for the Vita's newlib |
| `crash.cpp`, `sample_prof.cpp`, `frame_monitor.cpp`, `memstat.cpp` | Minimal or off |

### Phase 4: movies, performance, packaging

- Movies: the PSS (MPEG-2) decoder already builds. Modded MP4 movies need
  `SceAvPlayer` in place of Media Foundation.
- Performance: the physics worker threads on the Vita's three user cores,
  NEON for the hot loops of texture decoding and the VU1 decoder, and the
  frame rate held at 30 or 60.
- The `.vpk`: LiveArea assets, the title ID, a release.

### Out of scope

- The launcher (Win32 GUI, disc image install, mod and texture managers)
  stays a PC program. The Vita reads what it installed.
- Texture dumping and replacement, the plugin system, multiple monitors,
  force feedback wheels, and kernel streaming audio.
