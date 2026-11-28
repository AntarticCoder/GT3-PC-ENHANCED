/* utf.h - UTF-8 and the platform's wide strings (GT3 PC).
 *
 * The platform code keeps Windows' wide (wchar_t) paths and names; on
 * Windows a wchar_t string is UTF-16, on the PS Vita (and other GCC
 * targets) UTF-32.  These convert either to UTF-8 and back without the
 * Win32 code-page functions; invalid input becomes U+FFFD. */
#pragma once

#include <string>

namespace pcutf {

std::string  to_utf8(const wchar_t *w);
std::string  to_utf8(const std::wstring &w);
std::wstring from_utf8(const char *s);
std::wstring from_utf8(const std::string &s);

} // namespace pcutf
