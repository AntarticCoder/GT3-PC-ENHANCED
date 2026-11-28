/* pacing_vita.cpp - the display's pace on the PS Vita (frame_pacing.h; the
 * PC's follows its monitors and swap chain, gpu.cpp).
 *
 * One screen of 960 x 544 at 59.94 Hz (the Vita's LCD / OLED, and a PS TV's
 * output); the presentation waits for the vblank (vitaGL's swap), so the
 * game's frame pacing is the PS2's own: its vblank interrupts (scheduler.cpp)
 * at 60000 / 1001 Hz. */
#include "platform/frame_pacing.h"

#include "platform/vita/display.h"

namespace pacing {

bool high_refresh() { return false; }
double refresh_hz() { return 60000.0 / 1001.0; }
void set_vsync(bool) {}
double last_present_time() { return 0.0; }
double present_wait_total() { return 0.0; }

void output_size(int *w, int *h)
{
    *w = vita_display::kWidth;
    *h = vita_display::kHeight;
}

int screen_count() { return 1; }

void canvas_size(int *w, int *h)
{
    *w = vita_display::kWidth;
    *h = vita_display::kHeight;
}

void canvas_rect(int, int *x, int *w)
{
    *x = 0;
    *w = vita_display::kWidth;
}

bool span_active() { return false; }
void want_split_screen() {}

} // namespace pacing
