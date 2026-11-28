/* utf.cpp - UTF-8 and the platform's wide strings (utf.h). */
#include "platform/compat/utf.h"

#include <stdint.h>

namespace pcutf {
namespace {

void put_utf8(std::string &out, uint32_t c)
{
    if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
        c = 0xFFFD;
    if (c < 0x80) {
        out += (char)c;
    } else if (c < 0x800) {
        out += (char)(0xC0 | (c >> 6));
        out += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += (char)(0xE0 | (c >> 12));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    } else {
        out += (char)(0xF0 | (c >> 18));
        out += (char)(0x80 | ((c >> 12) & 0x3F));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    }
}

void put_wide(std::wstring &out, uint32_t c)
{
    if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
        c = 0xFFFD;
    if (sizeof(wchar_t) == 2 && c >= 0x10000) {
        c -= 0x10000;
        out += (wchar_t)(0xD800 + (c >> 10));
        out += (wchar_t)(0xDC00 + (c & 0x3FF));
    } else {
        out += (wchar_t)c;
    }
}

} // namespace

std::string to_utf8(const wchar_t *w)
{
    std::string out;
    if (w == nullptr)
        return out;
    for (; *w; w++) {
        uint32_t c = (uint32_t)*w;
        if (sizeof(wchar_t) == 2) {
            c &= 0xFFFF;
            if (c >= 0xD800 && c <= 0xDBFF && (uint32_t)(w[1] & 0xFFFF) >= 0xDC00 &&
                (uint32_t)(w[1] & 0xFFFF) <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + ((uint32_t)(w[1] & 0xFFFF) - 0xDC00);
                w++;
            }
        }
        put_utf8(out, c);
    }
    return out;
}

std::string to_utf8(const std::wstring &w)
{
    return to_utf8(w.c_str());
}

std::wstring from_utf8(const char *s)
{
    std::wstring out;
    if (s == nullptr)
        return out;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p;
        int extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (extra < 0) {
            put_wide(out, 0xFFFD);
            p++;
            continue;
        }
        c &= extra == 0 ? 0x7F : extra == 1 ? 0x1F : extra == 2 ? 0x0F : 0x07;
        int i = 1;
        for (; i <= extra; i++) {
            if ((p[i] & 0xC0) != 0x80)
                break;
            c = (c << 6) | (p[i] & 0x3F);
        }
        if (i <= extra) {                   /* (cut short) */
            put_wide(out, 0xFFFD);
            p += i;
            continue;
        }
        /* overlong forms are invalid */
        if ((extra == 1 && c < 0x80) || (extra == 2 && c < 0x800) || (extra == 3 && c < 0x10000))
            c = 0xFFFD;
        put_wide(out, c);
        p += extra + 1;
    }
    return out;
}

std::wstring from_utf8(const std::string &s)
{
    return from_utf8(s.c_str());
}

} // namespace pcutf
