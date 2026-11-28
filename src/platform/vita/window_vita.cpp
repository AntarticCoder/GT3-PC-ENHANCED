/* window_vita.cpp - the system's side on the PS Vita (window.h; the PC's is a
 * Win32 window and its message loop, window.cpp).
 *
 * No window: the screen is vitaGL's (display.cpp).  The process's own thread
 * runs the loop the PC's message loop is - here the controllers' polling
 * (gamepad_vita.cpp, the PC's SDL thread), the power tick that keeps the
 * Vita from dimming or sleeping while the game runs - until the game ends
 * (request_close: its main returned).  No keyboard, no mouse: their reads
 * are none; the hotkeys the controllers press go through press_hotkey /
 * take_hotkey as on the PC. */
#include "platform/window.h"

#include "platform/log.h"
#include "platform/vita/display.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdint>

namespace gamepad {
void vita_poll();
}

namespace window {
namespace {

std::atomic<bool> g_closing{false};
std::atomic<uint32_t> g_hotkeys{0};         /* hotkeys pressed, not taken (bit h) */
settings::DisplayMode g_mode = settings::DisplayMode::fullscreen;

} // namespace

bool create(const char *title)
{
    pclog::write("window: %s (the PS Vita's screen, %d x %d)", title, vita_display::kWidth, vita_display::kHeight);
    return true;
}

HWND handle() { return nullptr; }

int run_message_loop()
{
    uint32_t ticks = 0;
    while (!g_closing.load()) {
        gamepad::vita_poll();
        /* every second: no dimming, no sleep while the game runs */
        if (++ticks % 250 == 0)
            sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
        sceKernelDelayThread(4000);
    }
    return 0;
}

void client_size(int *w, int *h)
{
    *w = vita_display::kWidth;
    *h = vita_display::kHeight;
}

bool closing() { return g_closing.load(); }
void request_close() { g_closing = true; }

bool key_down(int) { return false; }
bool take_key_press(int) { return false; }

bool take_hotkey(int h)
{
    if (h < 0 || h >= 32)
        return false;
    const uint32_t bit = 1u << h;
    return (g_hotkeys.fetch_and(~bit) & bit) != 0;
}

void press_hotkey(int h)
{
    if (h >= 0 && h < 32)
        g_hotkeys.fetch_or(1u << h);
}

void mouse_wheel(uint32_t *up, uint32_t *down)
{
    *up = 0;
    *down = 0;
}

void mouse_motion(uint32_t *x, uint32_t *y)
{
    *x = 0;
    *y = 0;
}

settings::DisplayMode mode() { return g_mode; }
bool take_mode_request(settings::DisplayMode *) { return false; }
void request_mode(settings::DisplayMode) {}
void apply_mode(settings::DisplayMode) {}
bool active() { return true; }
HWND create_screen(int, int, int, int) { return nullptr; }
void destroy_screen(HWND) {}
void set_full_monitor(void *) {}
void activate() {}

} // namespace window
