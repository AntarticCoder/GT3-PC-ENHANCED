/* portable.h - the few Windows spellings the platform code uses as plain C,
 * for the targets without Win32 (PS Vita: docs/vita.md).  On Windows it is
 * <windows.h>.  Everything with a behaviour of its own has a port of its own
 * (ini.h: the profile functions; utf.h: the wide strings); what is here is
 * names only. */
#pragma once

#ifdef _WIN32
#include <windows.h>
#else
#include "platform/compat/ini.h"
#include <stdint.h>
#include <strings.h>

#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#define _stricmp  strcasecmp
#define _strnicmp strncasecmp
typedef uint32_t DWORD;
#endif
