/* pc_only_vita.cpp - the PC's on-screen tools, absent on the PS Vita.
 *
 * The PC draws its own interface over the game with Direct3D: the settings
 * menu (F2 / Guide), the Esc menu, the cockpit and custom camera editors,
 * the song changer, the frame monitor, the missing-files alert; and it
 * reports crashes with Windows' debugger help.  The Vita's build has none of
 * them yet (docs/vita.md "Roadmap"): each is here as "not shown" - the game
 * runs as it does with them closed. */
#include "platform/cockpit_osd.h"
#include "platform/crash.h"
#include "platform/file_alert.h"
#include "platform/frame_monitor.h"
#include "platform/log.h"
#include "platform/overlay.h"
#include "platform/settings_menu.h"
#include "platform/song_osd.h"
#include "platform/system_menu.h"

#include <cstdio>

namespace overlay {
bool begin() { return false; }
bool begin_sized(int, int) { return false; }
void size(int *w, int *h) { *w = 960; *h = 544; }
void rect(float, float, float, float, uint32_t) {}
float text_width(const char *, int) { return 0.0f; }
int text_cells(const char *) { return 0; }
float text(float x, float, int, const char *, uint32_t) { return x; }
void end(ID3D11RenderTargetView *) {}
} // namespace overlay

namespace cockpit_osd {
bool toggle() { return false; }
bool toggle_custom(int) { return false; }
void request(int) {}
int mode() { return kModeCockpit; }
int take_request() { return kRequestNone; }
void stop() {}
bool active() { return false; }
int axis() { return kAxisSide; }
void axis_key(int) {}
void adjust_key(int) {}
void save_key() {}
void cancel_key() {}
void reset_key() {}
bool pad_state(int, int, unsigned) { return false; }
int player() { return 0; }
void player_seen(int) {}
int take_steps() { return 0; }
int race_frame(const char *, const char *, const Row *, int) { return kNone; }
void present(ID3D11RenderTargetView *) {}
} // namespace cockpit_osd

namespace song_osd {
void toggle() {}
void step(int) {}
int race_frame() { return 0; }
void race_end() {}
void set_song(const char *title, const char *artist, int number, int count)
{
    pclog::write("song: %d / %d: %s - %s", number, count, title != nullptr ? title : "", artist != nullptr ? artist : "");
}
void present(ID3D11RenderTargetView *) {}
} // namespace song_osd

namespace settings_menu {
void toggle() {}
void hide() {}
bool shown() { return false; }
void key(int, bool) {}
void present(ID3D11RenderTargetView *) {}
void notice(const char *text, double) { pclog::write("notice: %s", text != nullptr ? text : ""); }
} // namespace settings_menu

namespace system_menu {
namespace {
bool g_newGameRun = false;
}
void toggle() {}
void hide() {}
bool shown() { return false; }
void key(int, bool) {}
void present(ID3D11RenderTargetView *) {}
bool restart_requested() { return false; }
bool restart_as_new_game() { return false; }
void set_new_game_run() { g_newGameRun = true; }
bool new_game_run() { return g_newGameRun; }
} // namespace system_menu

namespace file_alert {
void show(const std::vector<std::string> &files)
{
    for (const std::string &f : files)
        pclog::write("file alert: %s is missing", f.c_str());
}
void leave_fullscreen() {}
} // namespace file_alert

namespace frame_monitor {
void add(Part, double) {}
uint32_t frame_seq() { return 0; }
void gpu_time(uint32_t, double) {}
void output_begin() {}
void present_begin() {}
void gpu_section_names(const char *const *, int) {}
void gpu_sections(uint32_t, const float *, int) {}
void exec_profile_names(const char *const *, int, const char *const *, int) {}
void exec_profile(const float *, int, const uint32_t *, int) {}
void exec_d3d_thread(float, float) {}
void exec_submit_thread(float, float) {}
void exec_thread(float) {}
void toggle() {}
Mode mode() { return MODE_OFF; }
void set_mode(Mode) {}
bool shown() { return false; }
void note_frame(int, int) {}
void present(ID3D11RenderTargetView *) {}
void presented() {}
} // namespace frame_monitor

namespace crash {
void install()
{
    /* (the Vita's own crash dumps instead: the psp2dmp files in ux0:data, read with vita-parse-core) */
}
void log_stack(void *, const char *) {}
void describe_address(const void *addr, char *out, unsigned outSize)
{
    snprintf(out, outSize, "%p", addr);
}
} // namespace crash
