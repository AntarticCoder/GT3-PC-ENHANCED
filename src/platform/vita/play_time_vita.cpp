/* play_time_vita.cpp - the time played on the PS Vita (play_time.h; as the
 * PC's play_time.cpp: gt3pc.ini [Stats] PlayTime, written every minute and at
 * the end, counted on the monotonic clock). */
#include "platform/play_time.h"

#include "platform/compat/ini.h"
#include "platform/log.h"
#include "platform/paths.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace play_time {
namespace {

constexpr const char *kSection = "Stats";
constexpr const char *kKey = "PlayTime";

uint64_t g_base;
std::chrono::steady_clock::time_point g_start;
std::thread g_thread;
std::mutex g_mutex;
std::condition_variable g_cv;
bool g_stop = false;

void write()
{
    const uint64_t secs = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now() - g_start)
                              .count();
    char v[32];
    snprintf(v, sizeof(v), "%llu", (unsigned long long)(g_base + secs));
    WritePrivateProfileStringA(kSection, kKey, v, paths::ini_path().c_str());
}

} // namespace

void start()
{
    char v[32] = "";
    GetPrivateProfileStringA(kSection, kKey, "0", v, sizeof(v), paths::ini_path().c_str());
    g_base = strtoull(v, nullptr, 10);
    g_start = std::chrono::steady_clock::now();
    g_stop = false;
    g_thread = std::thread([] {
        std::unique_lock<std::mutex> lock(g_mutex);
        while (!g_cv.wait_for(lock, std::chrono::minutes(1), [] { return g_stop; }))
            write();
    });
    pclog::write("time played: %.1f hours so far", (double)g_base / 3600.0);
}

void stop()
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_stop = true;
    }
    g_cv.notify_all();
    if (g_thread.joinable())
        g_thread.join();
    write();
}

} // namespace play_time
