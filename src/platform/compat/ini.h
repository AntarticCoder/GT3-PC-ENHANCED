/* ini.h - the Win32 profile (INI file) functions the platform code calls,
 * for the targets without Win32 (PS Vita: docs/vita.md).
 *
 * The settings (settings.cpp, input_map.cpp, paths.cpp...) read and write
 * gt3pc.ini and gt3pc_engine.ini through GetPrivateProfileStringA and its
 * siblings, about 190 calls.  On Windows they are the system's; elsewhere
 * this header declares the same functions, with the same results, over a
 * portable reader / writer (ini.cpp), so that a gt3pc.ini written by the
 * PC launcher reads the same on the Vita.  What is kept of Windows':
 * section and key names compare without case; a value is trimmed of
 * blanks and of one pair of enclosing quotes; a missing file reads as
 * empty; WritePrivateProfileString with a null value deletes the key, with
 * a null key the section, and creates the file and the section as needed;
 * the lines keep the file's own ends (CR LF for a file the PC wrote). */
#pragma once

#ifndef _WIN32

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* key null: the section's keys, each ending with a 0, a second 0 last;
 * section null: the sections' names, so. */
uint32_t GetPrivateProfileStringA(const char *section, const char *key, const char *def,
                                  char *out, uint32_t size, const char *file);
uint32_t GetPrivateProfileIntA(const char *section, const char *key, int def, const char *file);
/* "key=value" lines of the section, each ending with a 0, a second 0 last. */
uint32_t GetPrivateProfileSectionA(const char *section, char *out, uint32_t size, const char *file);
int      WritePrivateProfileStringA(const char *section, const char *key, const char *value, const char *file);

/* The ini files read since: dropped, read again at their next use (a file
 * another program wrote meanwhile; the cache otherwise follows the file's
 * modification time). */
void     pc_ini_flush_cache(void);

#ifdef __cplusplus
}
#endif

#endif /* !_WIN32 */
