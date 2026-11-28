/* main.cpp - the entry point of GT3 PC on the PS Vita (docs/vita.md).
 *
 * As src/main/main.cpp's WinMain: the log, the game files, the platform
 * services, then the game's main (gt3_main, src/game/app/T000_main.cpp) on
 * the first game thread, while the process's own thread runs the
 * system's side - the input, the power and suspend events - until the game
 * ends (window::run_message_loop, the Vita's platform/vita/window.cpp).
 * The game files and gt3pc.ini are the PC's, copied into ux0:data/gt3pc
 * (paths.h kVitaRoot): the PC launcher installs and converts them. */
#include "pc_static_init.h"
#include "platform/audio.h"
#include "platform/crash.h"
#include "platform/gamepad.h"
#include "platform/heap_arena.h"
#include "platform/log.h"
#include "platform/paths.h"
#include "platform/play_time.h"
#include "platform/scheduler.h"
#include "platform/settings.h"
#include "platform/vita/display.h"
#include "platform/window.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

#include <stdio.h>
#include <string>

/* The C library's heap: the program's memory but for the code, the stacks
 * and the GPU's (the game's heap arena of heap_arena.cpp is taken from it,
 * the renderer's decoded memory, the sound and the movies too).  About 365
 * MB are the application's in the Vita's default memory layout; vitaGL's
 * pools take what this leaves (display.cpp: the render targets and the
 * textures). */
extern "C" {
int _newlib_heap_size_user = 256 * 1024 * 1024;
/* the process's own thread: the system's side only (the game threads have
 * their stacks of their own: scheduler.cpp) */
unsigned int sceUserMainThreadStackSize = 1 * 1024 * 1024;
}

int gt3_main(int argc, char **argv);

namespace {

/* As WinMain's (src/main/main.cpp): the main thread's priority before the
 * game lowers it, and its stack - the PS2's 1 MB, with room for GCC's
 * frames. */
constexpr int kMainThreadPriority = 1;
constexpr int kMainThreadStack = 4 * 1024 * 1024;

char kArg0[] = "cdrom0:\\CORE.GT3;1";
char *g_gameArgv[] = {kArg0, nullptr};

void game_main_thread(void *)
{
    pc_run_static_inits();
    int r = gt3_main(1, g_gameArgv);
    pclog::write("game: main returned %d", r);
    window::request_close();
}

/* The fastest clocks a homebrew application may set: the CPU 444 MHz (the
 * game's physics and the renderer's command decoding), the bus and the GPU
 * 222 MHz. */
void set_clocks()
{
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
}

} // namespace

int main(int argc, char **argv)
{
    set_clocks();

    /* the last run's log kept, as on the PC */
    const std::string log = std::string(paths::kVitaRoot) + "gt3pc.log";
    const std::string prev = std::string(paths::kVitaRoot) + "gt3pc.prev.log";
    remove(prev.c_str());
    rename(log.c_str(), prev.c_str());
    pclog::open(log.c_str());
    pclog::write("Gran Turismo 3 A-Spec (PS Vita)");
    crash::install();
    {
        uint32_t heapSize;
        heap_arena(&heapSize);
    }

    if (!paths::init(argc, argv)) {
        pclog::fatal("%s", !paths::init_error().empty()
                               ? paths::init_error().c_str()
                               : "The game files were not found in ux0:data/gt3pc.  Install them with the GT3 "
                                 "launcher on a PC, then copy its data_US (or data_EU, data_JP) folder and gt3pc.ini "
                                 "into ux0:data/gt3pc (docs/vita.md).");
    }

    settings::load();
    play_time::start();
    if (!window::create("Gran Turismo 3 A-Spec"))
        pclog::fatal("could not start the system's side (input, power events)");
    if (!vita_display::init())
        pclog::fatal("the GPU could not be set up");

    gamepad::init();    /* the Vita's buttons and sticks (SceCtrl), and paired controllers */
    sched::init();
    audio::init();      /* the native SPU2 and the Vita's audio output (on sched's clock) */
    sched::start_main_thread(game_main_thread, nullptr, kMainThreadPriority, kMainThreadStack);

    const int code = window::run_message_loop();
    pclog::write("the game ended");
    sched::log_threads("the game ended");
    gamepad::shutdown();
    audio::shutdown();
    play_time::stop();
    vita_display::shutdown();
    pclog::close();
    sceKernelExitProcess(code);
    return code;
}
