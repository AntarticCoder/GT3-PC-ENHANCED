/* win32_fs.h - the Win32 file, folder, code-page and time calls of the
 * platform code, for the targets without Win32 (PS Vita: docs/vita.md).
 *
 * The game's file layer (host_file.cpp: positional reads from any thread,
 * the mod folders, the disc image), the memory cards (memcard.cpp,
 * save_folders.cpp) and the disc reader (disc.cpp, disc_image.cpp) are
 * written against a small part of Win32: CreateFile / ReadFile / WriteFile,
 * FindFirstFileEx, the attributes, MultiByteToWideChar, FILETIME.  Rather
 * than a second copy of their logic, the Vita build gives them that part
 * over POSIX, with Win32's results:
 *   - a HANDLE is a file descriptor (a positional ReadFile - OVERLAPPED - is
 *     pread: thread-safe, as Windows' is) or a folder listing;
 *   - FindFirstFileEx lists a folder, its pattern's '*' and '?' matched
 *     without case (the Vita's exFAT, as Windows' file systems, ignores
 *     case); names starting with '.' are FILE_ATTRIBUTE_HIDDEN;
 *   - the "ANSI" code page and CP_UTF8 are both UTF-8 (wchar_t: UTF-32);
 *     28591 is Latin-1 and 20932 EUC-JP (JIS X 0208 as Windows maps it:
 *     eucjp_table.inc), the two encodings of the parameter databases' text;
 *   - GetLastError maps errno to the Win32 codes the callers test;
 *   - FILETIME: 100 ns since 1601 (UTC), as Windows'.
 * Only what those files use; '\' in paths is turned to '/' by the C
 * library's wrapped path functions (vita/path_wrap.cpp).  Not on Windows. */
#pragma once

#ifndef _WIN32

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef void *HANDLE;
typedef uint32_t DWORD;
typedef int BOOL;
typedef unsigned int UINT;
typedef uint16_t WORD;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef const char *LPCSTR;
typedef const wchar_t *LPCWSTR;

#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef MAX_PATH
#define MAX_PATH 260
#endif

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define INVALID_FILE_SIZE ((DWORD)0xFFFFFFFF)
#define INVALID_SET_FILE_POINTER ((DWORD)-1)

/* access, share, disposition, attributes, flags */
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_WRITE_ATTRIBUTES 0x0100u
#define FILE_SHARE_READ 1u
#define FILE_SHARE_WRITE 2u
#define FILE_SHARE_DELETE 4u
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define OPEN_ALWAYS 4
#define TRUNCATE_EXISTING 5
#define FILE_ATTRIBUTE_READONLY 0x01u
#define FILE_ATTRIBUTE_HIDDEN 0x02u
#define FILE_ATTRIBUTE_SYSTEM 0x04u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define FILE_FLAG_RANDOM_ACCESS 0x10000000u
#define FILE_FLAG_SEQUENTIAL_SCAN 0x08000000u
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000u
#define FILE_BEGIN 0
#define FILE_CURRENT 1
#define FILE_END 2

/* errors */
#define ERROR_SUCCESS 0
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_SHARING_VIOLATION 32
#define ERROR_LOCK_VIOLATION 33
#define ERROR_HANDLE_EOF 38
#define ERROR_FILE_EXISTS 80
#define ERROR_DISK_FULL 112
#define ERROR_ALREADY_EXISTS 183

/* code pages */
#define CP_ACP 0
#define CP_UTF8 65001
/* (two more the parameter databases' text takes: param_db.cpp) */
#define CP_LATIN1 28591
#define CP_EUCJP 20932
#define IS_HIGH_SURROGATE(c) ((c) >= 0xD800 && (c) <= 0xDBFF)

/* the primary language identifiers (ui_text.cpp's languages) */
#define LANG_ENGLISH 0x09
#define LANG_FRENCH 0x0C
#define LANG_GERMAN 0x07
#define LANG_ITALIAN 0x10
#define LANG_SPANISH 0x0A
#define LANG_JAPANESE 0x11
#define LANG_RUSSIAN 0x19
#define LANG_PORTUGUESE 0x16
#define LANG_POLISH 0x15
#define PRIMARYLANGID(l) ((WORD)(l) & 0x3FF)
#define MB_ERR_INVALID_CHARS 0x08
#define WC_NO_BEST_FIT_CHARS 0x400

/* (the halves reachable directly, as Windows' anonymous struct has them) */
typedef union _LARGE_INTEGER {
    struct { DWORD LowPart; LONG HighPart; };
    struct { DWORD LowPart; LONG HighPart; } u;
    LONGLONG QuadPart;
} LARGE_INTEGER;
typedef union _ULARGE_INTEGER {
    struct { DWORD LowPart; DWORD HighPart; };
    struct { DWORD LowPart; DWORD HighPart; } u;
    ULONGLONG QuadPart;
} ULARGE_INTEGER;

typedef struct _FILETIME {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} FILETIME;

typedef struct _SYSTEMTIME {
    WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
} SYSTEMTIME;

typedef struct _OVERLAPPED {
    uintptr_t Internal, InternalHigh;
    DWORD Offset, OffsetHigh;
    HANDLE hEvent;
} OVERLAPPED;

typedef struct _WIN32_FIND_DATAA {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow;
    DWORD dwReserved0, dwReserved1;
    char cFileName[MAX_PATH];
    char cAlternateFileName[14];
} WIN32_FIND_DATAA;
typedef struct _WIN32_FIND_DATAW {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow;
    DWORD dwReserved0, dwReserved1;
    wchar_t cFileName[MAX_PATH];
    wchar_t cAlternateFileName[14];
} WIN32_FIND_DATAW;

typedef struct _WIN32_FILE_ATTRIBUTE_DATA {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA;
typedef enum { GetFileExInfoStandard } GET_FILEEX_INFO_LEVELS;

typedef enum { FindExInfoStandard, FindExInfoBasic } FINDEX_INFO_LEVELS;
typedef enum { FindExSearchNameMatch, FindExSearchLimitToDirectories } FINDEX_SEARCH_OPS;
#define FIND_FIRST_EX_LARGE_FETCH 2

#ifdef __cplusplus
extern "C" {
#endif

DWORD  GetLastError(void);
void   SetLastError(DWORD e);

HANDLE CreateFileA(LPCSTR path, DWORD access, DWORD share, void *security, DWORD disposition, DWORD flags,
                   HANDLE templ);
HANDLE CreateFileW(LPCWSTR path, DWORD access, DWORD share, void *security, DWORD disposition, DWORD flags,
                   HANDLE templ);
BOOL   ReadFile(HANDLE h, void *buf, DWORD bytes, DWORD *got, OVERLAPPED *ov);
BOOL   WriteFile(HANDLE h, const void *buf, DWORD bytes, DWORD *put, OVERLAPPED *ov);
BOOL   CloseHandle(HANDLE h);
BOOL   GetFileSizeEx(HANDLE h, LARGE_INTEGER *size);
DWORD  GetFileSize(HANDLE h, DWORD *high);
DWORD  SetFilePointer(HANDLE h, LONG distance, LONG *high, DWORD method);
BOOL   SetEndOfFile(HANDLE h);
BOOL   FlushFileBuffers(HANDLE h);
BOOL   SetFileTime(HANDLE h, const FILETIME *creation, const FILETIME *access, const FILETIME *write);

HANDLE FindFirstFileExA(LPCSTR pattern, FINDEX_INFO_LEVELS level, void *data, FINDEX_SEARCH_OPS op, void *filter,
                        DWORD flags);
HANDLE FindFirstFileExW(LPCWSTR pattern, FINDEX_INFO_LEVELS level, void *data, FINDEX_SEARCH_OPS op, void *filter,
                        DWORD flags);
HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *data);
HANDLE FindFirstFileW(LPCWSTR pattern, WIN32_FIND_DATAW *data);
BOOL   FindNextFileA(HANDLE h, WIN32_FIND_DATAA *data);
BOOL   FindNextFileW(HANDLE h, WIN32_FIND_DATAW *data);
BOOL   FindClose(HANDLE h);

DWORD  GetFileAttributesA(LPCSTR path);
DWORD  GetFileAttributesW(LPCWSTR path);
BOOL   GetFileAttributesExA(LPCSTR path, GET_FILEEX_INFO_LEVELS level, void *info);
BOOL   CreateDirectoryA(LPCSTR path, void *security);
BOOL   CreateDirectoryW(LPCWSTR path, void *security);
BOOL   RemoveDirectoryA(LPCSTR path);
BOOL   RemoveDirectoryW(LPCWSTR path);
BOOL   DeleteFileA(LPCSTR path);
BOOL   DeleteFileW(LPCWSTR path);
BOOL   MoveFileA(LPCSTR from, LPCSTR to);
BOOL   MoveFileW(LPCWSTR from, LPCWSTR to);

int    MultiByteToWideChar(UINT cp, DWORD flags, const char *src, int srcLen, wchar_t *dst, int dstLen);
int    WideCharToMultiByte(UINT cp, DWORD flags, const wchar_t *src, int srcLen, char *dst, int dstLen,
                           const char *defChar, BOOL *usedDefault);

ULONGLONG GetTickCount64(void);
DWORD  GetTickCount(void);
void   GetSystemTimeAsFileTime(FILETIME *ft);
void   GetLocalTime(SYSTEMTIME *st);
void   GetSystemTime(SYSTEMTIME *st);
BOOL   FileTimeToSystemTime(const FILETIME *ft, SYSTEMTIME *st);
BOOL   SystemTimeToFileTime(const SYSTEMTIME *st, FILETIME *ft);

/* The wide profile functions (over ini.h's, in UTF-8). */
DWORD  GetPrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR def, wchar_t *out, DWORD size, LPCWSTR file);
UINT   GetPrivateProfileIntW(LPCWSTR section, LPCWSTR key, int def, LPCWSTR file);
BOOL   WritePrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR value, LPCWSTR file);

/* The environment; the user's interface language (the Vita's system
 * setting, sceAppUtil: main.cpp starts it), as a Windows LANGID. */
DWORD  GetEnvironmentVariableA(LPCSTR name, char *out, DWORD size);
WORD   GetUserDefaultUILanguage(void);
int    _vscprintf(const char *fmt, va_list ap);
int    _vscwprintf(const wchar_t *fmt, va_list ap);

int    _wcsicmp(const wchar_t *a, const wchar_t *b);
int    _wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* !_WIN32 */
