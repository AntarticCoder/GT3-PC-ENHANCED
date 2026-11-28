/* audio_vita.cpp - the sound output on the PS Vita (audio.h; the PC's is
 * kernel streaming / WASAPI, audio.cpp).
 *
 * The native SPU2 (engine/sound/native: the game's voices, reverb, the BGM
 * streams) rendered at its 48 kHz on the scheduler's clock, through the PC's
 * output stage (audio.cpp Stage: the master gain, a DC blocker, a limiter),
 * into a SceAudioOut port of 16-bit stereo, by a thread of its own. */
#include "platform/audio.h"

#include "engine/sound/native/sound_native.h"
#include "platform/log.h"
#include "platform/scheduler.h"

#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace audio {
namespace {

constexpr int kRate = 48000;
constexpr int kGrain = 512;                 /* frames a block: 10.7 ms */
constexpr float kMasterGain = 0.63f;        /* (audio.cpp) */
constexpr float kDcPole = 0.9995f;
constexpr float kLimit = 1.0f;
constexpr float kLimitRelease = 2.08e-4f;

std::thread g_thread;
std::atomic<bool> g_quit{false};
int g_port = -1;

double engine_clock() { return sched::now_seconds(); }

void thread_main()
{
    std::vector<float> f(2 * kGrain);
    std::vector<int16_t> s(2 * kGrain);
    float x1[2] = {0, 0}, y1[2] = {0, 0}, gain = 1.0f;
    /* the block being rendered plays after the one queued: its time */
    const double ahead = 2.0 * kGrain / kRate;
    while (!g_quit.load()) {
        snd_native_render(f.data(), kGrain, sched::now_seconds() + ahead);
        for (int i = 0; i < 2 * kGrain; i++)
            f[i] *= kMasterGain;
        snd_native_render_music(f.data(), kGrain);
        for (int i = 0; i < kGrain; i++) {
            float lr[2];
            for (int c = 0; c < 2; c++) {
                const float x = f[2 * i + c];
                const float y = x - x1[c] + kDcPole * y1[c];
                x1[c] = x;
                y1[c] = y;
                lr[c] = y;
            }
            const float peak = std::fabs(lr[0]) > std::fabs(lr[1]) ? std::fabs(lr[0]) : std::fabs(lr[1]);
            const float want = peak > kLimit ? kLimit / peak : 1.0f;
            if (want < gain)
                gain = want;
            else
                gain += (want - gain) * kLimitRelease;
            for (int c = 0; c < 2; c++) {
                const float v = lr[c] * gain * 32767.0f;
                s[2 * i + c] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : std::lrintf(v));
            }
        }
        /* (blocks until the port takes it: the pace of the output) */
        sceAudioOutOutput(g_port, s.data());
    }
}

} // namespace

void init()
{
    snd_native_init();
    snd_native_set_scheduled(1, engine_clock);
    snd_native_set_output_latency(2 * kGrain);
    g_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, kGrain, kRate, SCE_AUDIO_OUT_MODE_STEREO);
    if (g_port < 0) {
        pclog::write("audio: the output port could not be opened (0x%08X): no sound", (unsigned)g_port);
        return;
    }
    int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB};
    sceAudioOutSetVolume(g_port, (SceAudioOutChannelFlag)(SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH), vol);
    g_quit = false;
    g_thread = std::thread(thread_main);
    pclog::write("audio: SceAudioOut, %d Hz stereo, %d-frame blocks", kRate, kGrain);
}

void shutdown()
{
    g_quit = true;
    if (g_thread.joinable())
        g_thread.join();
    if (g_port >= 0) {
        sceAudioOutReleasePort(g_port);
        g_port = -1;
    }
}

void describe(char *out, size_t n)
{
    snprintf(out, n, "%s", g_port >= 0 ? "SCEAUDIOOUT 48 KHZ" : "NONE");
}

} // namespace audio
