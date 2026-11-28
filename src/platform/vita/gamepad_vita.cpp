/* gamepad_vita.cpp - the controllers on the PS Vita (gamepad.h; the PC's are
 * SDL3's, gamepad.cpp).
 *
 * The Vita's own buttons and sticks (SceCtrl), and on a PS TV its paired
 * controllers, read by the process's thread (window_vita.cpp's loop, the PC's
 * SDL thread's role) into the same two forms the PC's gives:
 *   - input_map::PadSource: SDL's gamepad buttons and axes (SDL_GamepadButton
 *     bit numbers, sticks -32768..32767, triggers 0..32767) - the bindings of
 *     gt3pc.ini read the Vita as an SDL gamepad;
 *   - State: the DualShock 2's buttons, sticks and pressures, through the
 *     PC's own tables (gamepad.cpp kButtons, kTriggers, kSticks).
 * The handheld has no L2 / R2 / L3 / R3: its rear touch panel's quarters
 * stand for them (upper left L2, upper right R2, lower left L3, lower right
 * R3).  A PS TV's DualShock has them, and its motors. */
#include "platform/gamepad.h"

#include "platform/log.h"

#include <psp2/ctrl.h>
#include <psp2/touch.h>

#include <mutex>
#include <string.h>

namespace gamepad {
namespace {

/* SDL_GamepadButton / SDL_GamepadAxis numbers (SDL3's SDL_gamepad.h) */
enum : int {
    B_SOUTH = 0, B_EAST = 1, B_WEST = 2, B_NORTH = 3, B_BACK = 4, B_GUIDE = 5, B_START = 6,
    B_LEFT_STICK = 7, B_RIGHT_STICK = 8, B_LEFT_SHOULDER = 9, B_RIGHT_SHOULDER = 10,
    B_DPAD_UP = 11, B_DPAD_DOWN = 12, B_DPAD_LEFT = 13, B_DPAD_RIGHT = 14
};
enum : int { A_LEFTX = 0, A_LEFTY = 1, A_RIGHTX = 2, A_RIGHTY = 3, A_LEFT_TRIGGER = 4, A_RIGHT_TRIGGER = 5 };

constexpr int kPorts = 2;
constexpr int kTriggerPress = 0x10;         /* (gamepad.cpp) */

/* gamepad.cpp kButtons: SDL's buttons on the DualShock 2's - the State bit
 * and the pressure index (-1 none) */
struct ButtonMap {
    int button, bit, pressure;
};
const ButtonMap kButtons[] = {
    {B_BACK, 0, -1}, {B_LEFT_STICK, 1, -1}, {B_RIGHT_STICK, 2, -1}, {B_START, 3, -1},
    {B_DPAD_UP, 4, 2}, {B_DPAD_RIGHT, 5, 0}, {B_DPAD_DOWN, 6, 3}, {B_DPAD_LEFT, 7, 1},
    {B_LEFT_SHOULDER, 10, 8}, {B_RIGHT_SHOULDER, 11, 9},
    {B_NORTH, 12, 4}, {B_EAST, 13, 5}, {B_SOUTH, 14, 6}, {B_WEST, 15, 7},
};
struct TriggerMap {
    int axis, bit, pressure;
};
const TriggerMap kTriggers[] = {{A_LEFT_TRIGGER, 8, 10}, {A_RIGHT_TRIGGER, 9, 11}};
const int kSticks[4] = {A_RIGHTX, A_RIGHTY, A_LEFTX, A_LEFTY};

const ButtonNames kNames = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "PS"};

std::mutex g_mutex;
bool g_inited = false;
bool g_tv = false;                          /* a PS TV: paired controllers on ports 1.. */
bool g_present[kPorts];
State g_state[kPorts];
input_map::PadSource g_raw[kPorts];
uint32_t g_pressed[kPorts];
int g_small[kPorts], g_large[kPorts];
int g_sentSmall[kPorts] = {-1, -1}, g_sentLarge[kPorts] = {-1, -1};

int16_t stick(uint8_t v)
{
    int s = ((int)v - 128) * 256;
    return (int16_t)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
}

/* The rear panel's quarters touched now (bits 0 L2, 1 R2, 2 L3, 3 R3). */
unsigned rear_quarters()
{
    SceTouchData t;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &t, 1) < 0)
        return 0;
    unsigned q = 0;
    for (unsigned i = 0; i < t.reportNum && i < 6; i++) {
        const bool right = t.report[i].x >= 960;
        const bool lower = t.report[i].y >= 500;
        q |= 1u << ((lower ? 2 : 0) + (right ? 1 : 0));
    }
    return q;
}

/* One controller read into its two forms; false when none is there. */
bool sample(int port, State *st, input_map::PadSource *raw)
{
    SceCtrlData d;
    memset(&d, 0, sizeof(d));
    /* the handheld: port 0; a PS TV: its paired controllers from port 1 */
    const int ctrlPort = g_tv ? port + 1 : port;
    if (!g_tv && port != 0)
        return false;
    if (sceCtrlPeekBufferPositiveExt2(ctrlPort, &d, 1) < 0)
        return false;
    const uint32_t b = d.buttons;
    raw->buttons = 0;
    auto set = [&](bool on, int bit) {
        if (on)
            raw->buttons |= 1u << bit;
    };
    set(b & SCE_CTRL_CROSS, B_SOUTH);
    set(b & SCE_CTRL_CIRCLE, B_EAST);
    set(b & SCE_CTRL_SQUARE, B_WEST);
    set(b & SCE_CTRL_TRIANGLE, B_NORTH);
    set(b & SCE_CTRL_SELECT, B_BACK);
    set(b & SCE_CTRL_START, B_START);
    set(b & SCE_CTRL_UP, B_DPAD_UP);
    set(b & SCE_CTRL_DOWN, B_DPAD_DOWN);
    set(b & SCE_CTRL_LEFT, B_DPAD_LEFT);
    set(b & SCE_CTRL_RIGHT, B_DPAD_RIGHT);
    int lt = 0, rt = 0;
    if (g_tv) {
        /* a DualShock: L1 / R1, L2 / R2 (the triggers), L3 / R3 */
        set(b & SCE_CTRL_L1, B_LEFT_SHOULDER);
        set(b & SCE_CTRL_R1, B_RIGHT_SHOULDER);
        set(b & SCE_CTRL_L3, B_LEFT_STICK);
        set(b & SCE_CTRL_R3, B_RIGHT_STICK);
        lt = (b & SCE_CTRL_LTRIGGER) ? 32767 : 0;
        rt = (b & SCE_CTRL_RTRIGGER) ? 32767 : 0;
    } else {
        /* the handheld: its shoulders are L1 / R1; the rear panel the rest */
        set(b & SCE_CTRL_LTRIGGER, B_LEFT_SHOULDER);
        set(b & SCE_CTRL_RTRIGGER, B_RIGHT_SHOULDER);
        const unsigned q = rear_quarters();
        lt = (q & 1) ? 32767 : 0;
        rt = (q & 2) ? 32767 : 0;
        set(q & 4, B_LEFT_STICK);
        set(q & 8, B_RIGHT_STICK);
    }
    raw->axes[A_LEFTX] = stick(d.lx);
    raw->axes[A_LEFTY] = stick(d.ly);
    raw->axes[A_RIGHTX] = stick(d.rx);
    raw->axes[A_RIGHTY] = stick(d.ry);
    raw->axes[A_LEFT_TRIGGER] = (int16_t)lt;
    raw->axes[A_RIGHT_TRIGGER] = (int16_t)rt;
    /* the DualShock 2's form (gamepad.cpp poll) */
    memset(st, 0, sizeof(*st));
    for (const ButtonMap &m : kButtons)
        if (raw->buttons & (1u << m.button)) {
            st->buttons |= (uint16_t)(1u << m.bit);
            if (m.pressure >= 0)
                st->pressure[m.pressure] = 0xFF;
        }
    for (const TriggerMap &t : kTriggers) {
        const int v = raw->axes[t.axis];
        const int p = v <= 0 ? 0 : (v * 255 + 16383) / 32767;
        st->pressure[t.pressure] = (uint8_t)p;
        if (p >= kTriggerPress)
            st->buttons |= (uint16_t)(1u << t.bit);
    }
    for (int i = 0; i < 4; i++)
        st->sticks[i] = (uint8_t)((raw->axes[kSticks[i]] + 32768) >> 8);
    return true;
}

} // namespace

/* The process thread's look at the controllers (window_vita.cpp's loop). */
void vita_poll()
{
    if (!g_inited)
        return;
    for (int p = 0; p < kPorts; p++) {
        State st;
        input_map::PadSource raw;
        memset(&raw, 0, sizeof(raw));
        const bool there = sample(p, &st, &raw);
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_present[p] = there;
            if (there) {
                g_state[p] = st;
                g_raw[p] = raw;
                g_pressed[p] |= raw.buttons;
            }
        }
        /* a PS TV controller's motors */
        if (g_tv && there && (g_small[p] != g_sentSmall[p] || g_large[p] != g_sentLarge[p])) {
            SceCtrlActuator a;
            memset(&a, 0, sizeof(a));
            a.small = (unsigned char)(g_small[p] ? 255 : 0);
            a.large = (unsigned char)g_large[p];
            sceCtrlSetActuator(p + 1, &a);
            g_sentSmall[p] = g_small[p];
            g_sentLarge[p] = g_large[p];
        }
    }
}

bool init()
{
    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    g_tv = sceCtrlIsMultiControllerSupported() > 0;
    g_inited = true;
    pclog::write("gamepad: %s", g_tv ? "PS TV (paired controllers)" : "PS Vita (the rear panel: L2 R2 L3 R3)");
    vita_poll();
    return true;
}

void shutdown()
{
    for (int p = 0; p < kPorts; p++)
        set_motors(p, 0, 0);
    vita_poll();
    g_inited = false;
}

bool read(int port, State *out)
{
    if (port < 0 || port >= kPorts)
        return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_present[port])
        return false;
    *out = g_state[port];
    return true;
}

bool read_raw(int port, input_map::PadSource *out)
{
    if (port < 0 || port >= kPorts)
        return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_present[port])
        return false;
    *out = g_raw[port];
    return true;
}

uint32_t take_pressed_raw(int port)
{
    if (port < 0 || port >= kPorts)
        return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint32_t b = g_present[port] ? g_pressed[port] : 0;
    g_pressed[port] = 0;
    return b;
}

void set_motors(int port, int small, int large)
{
    if (port < 0 || port >= kPorts)
        return;
    g_small[port] = small != 0 ? 1 : 0;
    g_large[port] = large < 0 ? 0 : large > 255 ? 255 : large;
}

ButtonNames button_names() { return kNames; }

/* (no wheels on the Vita) */
bool read_wheel(int, Joystick *) { return false; }
void set_wheel_force(int, float) {}
void set_wheel_spring(int, bool, float, float) {}

void read_devices(Devices *out)
{
    memset(out, 0, sizeof(*out));
    std::lock_guard<std::mutex> lock(g_mutex);
    for (int p = 0; p < kPorts && p < input_map::kMaxDevices; p++) {
        if (!g_present[p])
            continue;
        out->count = p + 1;
        out->present[p] = true;
        out->gamepad[p] = true;
        out->pad[p] = g_raw[p];
        out->src[p].pad = &out->pad[p];
        out->src[p].joy = nullptr;
    }
}

bool device_present(int id)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return id >= 1 && id <= kPorts && g_present[id - 1];
}

void take_pressed_devices(DevicePresses *out)
{
    memset(out, 0, sizeof(*out));
    std::lock_guard<std::mutex> lock(g_mutex);
    for (int p = 0; p < kPorts && p < input_map::kMaxDevices; p++)
        out->pad[p] = g_present[p] ? g_pressed[p] : 0;
}

} // namespace gamepad
