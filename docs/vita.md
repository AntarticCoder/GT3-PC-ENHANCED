# GT3 PC on the PS Vita

A port of GT3 PC Enhanced to the PlayStation Vita, built with
[VitaSDK](https://vitasdk.org). The Windows build is unchanged: every Vita
change is either portable code that both builds share or code behind
`#ifdef _WIN32` / `__vita__`.

**Status: phase 3 of 4.** `gt3pc.vpk` builds with VitaSDK: `eboot.bin`
links with every import resolved, and the package holds the LiveArea and
the interface's languages. The input, audio, file and system back ends are
in place. **Nothing has run on Vita hardware yet**, so expect the first
boot to need fixes. The PC's on-screen menus, MP4 movies and disc images
aren't on the Vita (see [What phase 3 leaves out](#what-phase-3-leaves-out)).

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
`gt3_sound_native`, `gt3_media` and `gt3_render`. Add
`-DGT3PC_VITA_EBOOT=ON` to link `eboot.bin` and package
`build-vita/src/gt3pc.vpk` (title ID `GT3PC_VITA_TITLE_ID`, `GTPC00003` by
default).

VitaSDK needs these packages (`vdpm` installs them):

- vitaGL and what it needs: vitaShaRK, SceShaccCgExt, math-neon and the
  taiHEN stubs.

The package holds:

- `eboot.bin`, about 3.4 MB.
- `sce_sys/param.sfo`.
- The LiveArea from `src/platform/vita/sce_sys`: `icon0.png`, and `bg.png`,
  `startup.png` and `template.xml` under `livearea/contents`. They're 8-bit
  palette PNGs, as the LiveArea requires.
- `lang/*.po`, the interface's languages.

The port has been built with a VitaSDK compiled from source: GCC 15.2,
binutils 2.46, and VitaSDK's newlib, pthread-embedded, vita-toolchain and
vita-headers.

### Compile check without VitaSDK

Any 32-bit ARM GCC can build the same libraries against the
[vita-headers](https://github.com/vitasdk/vita-headers). This is how the port
is checked where VitaSDK isn't installed (Ubuntu: `g++-arm-linux-gnueabihf`):

```bash
cmake -S . -B build-vita-check -DCMAKE_TOOLCHAIN_FILE=<a toolchain file naming arm-linux-gnueabihf-gcc/g++> -DGT3PC_TARGET_VITA=ON -DGT3PC_VITA_HEADERS=<vita-headers>/include
```

Set `GT3PC_VITA_SQLITE_DIR` to a folder holding `sqlite3.h` when the build
can't download SQLite, and `GT3PC_VITA_GL_INCLUDE` to the folders holding
`vitaGL.h` and `vitashark.h` (the `source` folders of
[vitaGL](https://github.com/Rinnegatamante/vitaGL) and
[vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK)).

### The renderer's tests (Linux host)

`tools/vita_render_test` runs the Vita renderer on the host's GPU (Mesa's
OpenGL ES 2 through EGL, no window) and checks its pictures against the GS's
own arithmetic:

```bash
cmake -S tools/vita_render_test -B build-rtest
```

```bash
cmake --build build-rtest && EGL_PLATFORM=surfaceless build-rtest/vita_render_test
```

Ubuntu needs `libegl-dev libgles-dev libegl-mesa0`. `-v` prints every
check; `--png <folder>` writes each case's picture.

## Installing

The Vita build doesn't install game files itself. The PC launcher's install
converts the disc's files: the databases to SQLite, the movies' preview
frames to PNG, the `.ads` songs to `.wav`. Use it:

1. Install the game with the GT3 launcher on a PC, as for the PC build.
2. Copy the PC game folder's `data_US` (or `data_EU`, `data_JP`) folder and
   `gt3pc.ini` to `ux0:data/gt3pc/` on the Vita.
3. Install `gt3pc.vpk` with VitaShell.
4. The renderer's shaders are compiled on the console by the system's
   shader compiler: `libshacccg.suprx` must be extracted to
   `ur0:data/external/` once, as for every vitaGL program
   ([how](https://samilops2.gitbook.io/vita-troubleshooting-guide/shader-compiler/extract-libshacccg.suprx)).
   The compiled shaders are cached in `ux0:data/gt3pc/shader_cache/`.

`ux0:data/gt3pc/` is the Vita's game folder (`paths::kVitaRoot`): the log
(`gt3pc.log`), the memory cards and the settings live there, as they do
beside `gt3pc.exe` on the PC.

### Controls

The Vita reads as a gamepad, and `gt3pc.ini`'s gamepad bindings apply to
it. The default mapping is the DualShock 2's:

| DualShock 2 | Vita | PS TV |
|---|---|---|
| L1 / R1 | L / R | L1 / R1 |
| L2 / R2 | rear touch, upper left / upper right | L2 / R2 |
| L3 / R3 | rear touch, lower left / lower right | L3 / R3 |
| everything else | the button of the same name | the same |

On a PS TV, the first two paired controllers are the game's two pads, and
their motors rumble.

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
| `heap_arena.cpp` | The game heap comes from the C library's: 128, 96 or 64 MB, whichever fits (`_newlib_heap_size_user`: 256 MB, leaving the rest to vitaGL) |
| `settings.cpp`, `language.cpp`, `gcf_tables.cpp`, `sqlite_file.cpp` | Ported |
| `compat/ini.cpp` | `GetPrivateProfileStringA` and its siblings over a portable INI reader/writer, so `gt3pc.ini` from the PC reads the same. About 190 calls stay as they are |
| `compat/utf.cpp` | UTF-8 and wide strings: UTF-16 on Windows, UTF-32 on the Vita |
| `vita/path_wrap.cpp` | About 130 paths are built with Windows' `\`. The executable is linked with `--wrap` for the C library's path functions (`fopen`, `open`, `stat`, `mkdir`, `opendir`, `rename`...), which turn `\` into `/`. That covers SQLite's and libchdr's opens too |
| `vita/main.cpp` | The entry point: clocks at 444/222/222 MHz, then WinMain's startup order |
| `compat/win32_fs.cpp` | The Win32 file and text functions the PC's modules call, so `host_file`, `disc`, `memcard`, `save_folders`, `param_db`, `ui_text` and `input_map` build unchanged. `CreateFile`/`ReadFile` use file descriptors and `pread`. `FindFirstFile` uses `opendir` with case-insensitive wildcards. The code pages are UTF-8, Latin-1 and EUC-JP (20932). Errors come from `errno` |
| `compat/eucjp_table.inc` | JIS X 0208 for EUC-JP, generated with Windows' mappings (`tools/gen_eucjp`) |
| `ui_text.cpp` | The interface's languages come from `app0:lang/<code>.po`, not Windows resources |
| `vita/window_vita.cpp` | No window. The process thread runs the loop: it polls the controllers and keeps the screen from dimming, until the game ends |
| `vita/gamepad_vita.cpp` | `SceCtrl` and `SceTouch` (the rear panel) feed the PC's gamepad tables, so bindings and pressures work as on the PC ([Controls](#controls)) |
| `vita/audio_vita.cpp` | The native SPU2 at 48 kHz, through the PC's output stage (gain, DC blocker, limiter), into a `SceAudioOut` port by its own thread |
| `vita/pacing_vita.cpp`, `vita/play_time_vita.cpp` | 59.94 Hz on a 960 x 544 screen; the play time clock |
| `vita/png_image_vita.cpp` | PNG decoding (every colour type, Adam7) over the launcher's inflate, in place of WIC; saving uses stored deflate |
| `vita/sqlite_vfs.c` | SQLite is built with `SQLITE_OS_OTHER`: newlib has no Unix layer for it. The database files are opened through stdio, without locks |
| `vita/disc_image_none.cpp`, `vita/pc_only_vita.cpp`, `media/native/mp4_none.cpp` | What phase 3 leaves out, as "absent" |

### The renderer (`src/engine/pgl/vita`)

The PC renderer (`src/engine/pgl/native`) runs pgl's recorded commands on
Direct3D 11. Its PS2 Graphics Synthesizer emulation lives in an HLSL
ubershader that relies on dual-source blending, integer texel loads and a
geometry shader. The Vita's GPU has none of those, so the Vita gets its own
renderer behind the same bridge (`pgl_bridge.h`). It emulates the GS the
way a PS2 emulator's hardware renderer does, and reuses the PC renderer's
hardware-independent modules: the GS state translator (`pgl_state_gs`),
the GS memory layout and texture decoders (`gs_tex_*`) and the VU1 mesh
decoder (`vif_model`). The PC renderer is unchanged.

| File | Role |
|---|---|
| `gsr_record.cpp` | The bridge: the frame's command list, sub-lists, frames, presentation. Execution is synchronous at the kick |
| `gsr_exec.cpp` | The GS at register level: register writes, the GIF decoder (PACKED, REGLIST, IMAGE), the vertex queue and primitive assembly, the draw state from `pgl::gs::translate`, batching, the effect recipes |
| `gsr_vu1.cpp` | The VU1 in software: the transform, the lighting programs (DIFFUSE, SPEC2, SPEC4, LOCAL, ENVMTX, ENVMAP, CONST, the flare), morphing, the microcode's clipper, the projection, depth from `w` and culling. It's a port of the PC's `vs_vu1` / `gs_vu1` shaders |
| `gsr_vram.cpp` | The GS's 4 MB local memory on the CPU, uploads, Tex1 sets, VRAM-less texture sources, the CLUT, the texture cache (invalidated by per-page write serials), render targets by base block, readbacks |
| `gsr_gl.cpp` | The GPU: OpenGL ES 2 through vitaGL on the Vita, Mesa on a host. The GS pixel pipeline is one GLSL ES 1.00 program compiled in variants |
| `platform/vita/display.cpp` | vitaGL start-up, the swap, the shader cache |

Every primitive becomes GS window vertices drawn with `w = 1`, and the
texture coordinate is divided by Q per pixel. That makes texturing
perspective-correct and colours screen-linear, as on the GS. Render targets
are kept at the GS's own resolution (640 x 448 for a frame) and scaled to
the 960 x 544 screen when presented. Race views with their own aspect fill
the screen; 4:3 pictures get bars.

What the GPU lacks is done differently:

- **No dual-source blending.** A blend that uses the GS's C (`As / 128`,
  `FIX / 128`) gets C in the alpha output and writes colour only. A second
  pass then writes the frame's alpha (`As`, which the GS never blends), with
  the depth test `EQUAL` where the first pass wrote depth.
- **No flat varyings.** A flat primitive's vertices carry the kicking
  vertex's colour.
- **No destination reads.** DATE and the shader form of `C = Ad` read a
  copy of the target.
- **No geometry shader.** The VU1's clipper runs on the CPU.

#### Tested

`tools/vita_render_test` (260 checks) passes on Mesa's llvmpipe:

- the GS's pixel-centre rule
- Gouraud and flat shading
- every texture function
- STQ perspective
- the swizzled CSM1 CLUT
- every blend selector combination against `gsBlendChannel`
- alpha test with every AFAIL mode
- Z24 depth
- fog
- FBMSK and FBA
- DATE
- render-to-texture
- GIF PACKED and A+D
- VU1 projection, culling and clipping
- presentation

The renderer also compiles for the Cortex-A9 against the real vitaGL and
GXM headers.

#### Known differences from the PC renderer

- **Lens flare occlusion isn't tested.** OpenGL ES 2 can't read a depth
  buffer back, so the flare is always treated as visible, even when
  something covers the sun.
- **Blend weights above 1.0 saturate.** `C = As` above 0x80 in a blend form
  saturates at 1.0, exactly as in the PC renderer.
- **Some target formats are approximated.** A target sampled as an indexed
  texture is read from memory, which can be stale; the plane split is the
  one case done properly. 16-bit frame buffers are drawn in RGBA8.
- **Some rare GS operations are skipped**, each logged once: drawing into
  the frame's own Z buffer, and local→host / local→local transfers inside
  GIF blocks.
- **PC-only features are absent:** upscaling, MSAA, AGSS, FXAA, texture
  replacement, vector fonts, MP4 movies on the GPU, and the PC's
  performance machinery.

#### Not yet known: speed

The software VU1 transforms and lights every model vertex on one 444 MHz
core. That is the PS2's own division of the work, but it's the biggest
performance risk of the port. The planned remedies are in phase 4.

## Roadmap

### What phase 3 leaves out

- **The PC's on-screen tools:** the settings menu, the Esc menu, the
  cockpit and camera editors, the song changer, the frame monitor and the
  missing-files alert. The game runs as it does on the PC with them closed;
  settings come from `gt3pc.ini`.
- **Modded MP4 movies.** The game's own PSS movies are unaffected.
- **Playing from a disc image.** Install with the PC launcher.
- **Crash reports:** a crash is in the log only.
- **Lens flare occlusion** ([Known differences](#known-differences-from-the-pc-renderer)).

### Phase 4: hardware, movies, performance

- Renderer speed: move the batches that need no clipping into a vertex
  shader (the PC's `vs_vu1_direct`), spread the VU1 work over the Vita's
  three user cores, and use NEON for texture decoding.
- Renderer fidelity: lens flare occlusion, and 16-bit frame buffers.

- First boot on hardware, and the fixes it needs.
- Movies: modded MP4 movies need `SceAvPlayer` in place of Media
  Foundation.
- The settings menu and the Esc menu drawn by the Vita renderer.
- Performance: the physics worker threads on the Vita's three user cores,
  NEON for the hot loops of texture decoding and the VU1 decoder, and the
  frame rate held at 30 or 60.
- A release.

### Licences

vitaGL and vitaShaRK are LGPL-3.0. A `.vpk` that links them statically has
to let its users relink it against modified versions of them, for example
by shipping the program's object files.

### Out of scope

- The launcher (Win32 GUI, disc image install, mod and texture managers)
  stays a PC program. The Vita reads what it installed.
- Texture dumping and replacement, the plugin system, multiple monitors,
  force feedback wheels, and kernel streaming audio.
