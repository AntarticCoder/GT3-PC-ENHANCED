/* pc_time.cpp - the clock as the game saw it on the PS2 (pc_time.h).
 *
 * PC (Vita, docs/vita.md): the dates are converted with the proleptic
 * Gregorian calendar's arithmetic (as SystemTimeToFileTime did); only the
 * time zone - UTC to the local time of the system's settings - asks the
 * system: Windows' zone rules, the Vita's RTC, else the C library's. */
#include "platform/pc_time.h"

#include <chrono>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__vita__)
#include <psp2/rtc.h>
#endif

/* The monotonic clock in nanoseconds (T414_race_random.cpp's COP0 Random
 * on targets without a readable cycle counter). */
extern "C" unsigned long long pc_clock_ns(void)
{
    return (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

namespace pctime {
namespace {

constexpr int64_t kJstOffset = 9 * 3600;
/* Days between 1970-01-01 and 2000-01-01. */
constexpr int64_t kDays1970To2000 = 10957;

int bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
uint8_t to_bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

/* Days since 1970-01-01 of a Gregorian date, and back (H. Hinnant's
 * days_from_civil / civil_from_days). */
int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

void civil_from_days(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

int64_t utc_now_seconds_since_2000()
{
    return (int64_t)time(nullptr) - kDays1970To2000 * 86400;
}

/* BCD clock <-> seconds since 2000 in the clock's own zone.  An invalid
 * date (month 0: an unset clock) reads as 2000-01-01, as before (Windows'
 * SystemTimeToFileTime failed: 0). */
int64_t bcd_to_seconds(const uint8_t *c)
{
    const int month = bcd(c[6]), day = bcd(c[5]);
    if (month < 1 || month > 12 || day < 1 || day > 31)
        return 0;
    const int64_t days = days_from_civil(2000 + bcd(c[7]), (unsigned)month, (unsigned)day) - kDays1970To2000;
    return days * 86400 + bcd(c[3]) * 3600 + bcd(c[2]) * 60 + bcd(c[1]);
}

void seconds_to_bcd(int64_t s, uint8_t *c)
{
    int64_t days = s / 86400, rem = s % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    int y, m, d;
    civil_from_days(days + kDays1970To2000, &y, &m, &d);
    c[1] = to_bcd((int)(rem % 60));
    c[2] = to_bcd((int)(rem / 60 % 60));
    c[3] = to_bcd((int)(rem / 3600));
    c[4] = 0;
    c[5] = to_bcd(d);
    c[6] = to_bcd(m);
    c[7] = to_bcd(((y % 100) + 100) % 100);
}

/* The local time zone's offset from UTC at the UTC time `utc' (seconds
 * since 2000), daylight saving included. */
int64_t local_offset(int64_t utc)
{
#if defined(_WIN32)
    const int64_t t = (utc + kDays1970To2000 * 86400 + 11644473600LL) * 10000000;
    FILETIME ft, lft;
    ft.dwLowDateTime = (DWORD)t;
    ft.dwHighDateTime = (DWORD)(t >> 32);
    SYSTEMTIME st, lst;
    FileTimeToSystemTime(&ft, &st);
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &st, &lst))
        return 0;
    SystemTimeToFileTime(&lst, &lft);
    const int64_t l = ((int64_t)lft.dwHighDateTime << 32) | lft.dwLowDateTime;
    return l / 10000000 - (t / 10000000);
#elif defined(__vita__)
    /* SceRtcTick: microseconds since 0001-01-01 */
    constexpr uint64_t kSeconds1To2000 = 63082281600ULL;
    SceRtcTick u, l;
    u.tick = (uint64_t)(utc + (int64_t)kSeconds1To2000) * 1000000ULL;
    if (sceRtcConvertUtcToLocalTime(&u, &l) < 0)
        return 0;
    return ((int64_t)l.tick - (int64_t)u.tick) / 1000000;
#else
    const time_t t = (time_t)(utc + kDays1970To2000 * 86400);
    struct tm lt;
    if (localtime_r(&t, &lt) == nullptr)
        return 0;
    const int64_t local = (days_from_civil(lt.tm_year + 1900, (unsigned)lt.tm_mon + 1, (unsigned)lt.tm_mday) -
                           kDays1970To2000) * 86400 + lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
    return local - utc;
#endif
}

} // namespace

uint32_t rtc_seconds_since_2000_jst()
{
    return (uint32_t)(utc_now_seconds_since_2000() + kJstOffset);
}

void bcd_jst_to_gmt(uint8_t *c)
{
    seconds_to_bcd(bcd_to_seconds(c) - kJstOffset, c);
}

void bcd_jst_to_local(uint8_t *c)
{
    const int64_t utc = bcd_to_seconds(c) - kJstOffset;
    seconds_to_bcd(utc + local_offset(utc), c);
}

} // namespace pctime
