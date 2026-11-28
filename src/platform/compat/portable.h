/* portable.h - the Win32 the platform code uses, for the targets without
 * it (PS Vita: docs/vita.md).  On Windows it is <windows.h>.  Elsewhere:
 * ini.h (the profile functions), win32_fs.h (files, folders, code pages,
 * times) and the MSVC runtime's names. */
#pragma once

#ifdef _WIN32
#include <windows.h>
#else
#include "platform/compat/ini.h"
#include "platform/compat/win32_fs.h"       /* the files, folders, code pages, times */
#include "platform/compat/win32_keys.h"     /* the virtual-key codes */
#include <string.h>                         /* (as <windows.h> brings it) */
#include <stdlib.h>
#include <stdint.h>
#include <strings.h>

#define _stricmp  strcasecmp
#define _strnicmp strncasecmp
#endif
