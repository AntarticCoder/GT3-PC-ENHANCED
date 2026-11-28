/* win32_fs.cpp - the Win32 file, folder, code-page and time calls over
 * POSIX (win32_fs.h).  Not built for Windows. */
#ifndef _WIN32

#include "platform/compat/win32_fs.h"
#include "platform/compat/ini.h"
#include "platform/compat/utf.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>
#ifdef __vita__
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#endif

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

namespace {

thread_local DWORD t_lastError = 0;

DWORD error_of(int e)
{
    switch (e) {
    case 0: return ERROR_SUCCESS;
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case ENOSPC: return ERROR_DISK_FULL;
    case ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case EBUSY: return ERROR_SHARING_VIOLATION;
    default: return 0x1F;                   /* ERROR_GEN_FAILURE */
    }
}

void fail() { t_lastError = error_of(errno); }

/* A HANDLE: a file, or a folder listing (FindFirstFileEx). */
struct Obj {
    bool dir = false;
    int fd = -1;
    DIR *d = nullptr;
    std::string folder;             /* (a listing) the folder, with its separator */
    std::string pattern;            /* (a listing) the names' pattern */
};

/* A Windows path with '/' (the Vita's C library is wrapped to do the same,
 * vita/path_wrap.cpp; a development host's is not). */
std::string fix(const char *p)
{
    std::string s = p != nullptr ? p : "";
    for (char &c : s)
        if (c == '\\')
            c = '/';
    return s;
}

std::string utf8(LPCWSTR w) { return fix(pcutf::to_utf8(w).c_str()); }

/* FILETIME <-> seconds since 1970 (UTC) */
constexpr int64_t kEpochDiff = 11644473600LL;

FILETIME filetime_of(int64_t unixSeconds, int64_t hundredNs = 0)
{
    const uint64_t t = (uint64_t)((unixSeconds + kEpochDiff) * 10000000LL + hundredNs);
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)t;
    ft.dwHighDateTime = (DWORD)(t >> 32);
    return ft;
}

/* (Gregorian date <-> days since 1970: H. Hinnant's) */
int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

void civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

/* A name against a Win32 pattern ('*', '?'), case ignored. */
bool match(const char *p, const char *s)
{
    if (*p == 0)
        return *s == 0;
    if (*p == '*') {
        for (const char *q = s;; q++) {
            if (match(p + 1, q))
                return true;
            if (*q == 0)
                return false;
        }
    }
    if (*s == 0)
        return false;
    if (*p == '?' || towlower((unsigned char)*p) == towlower((unsigned char)*s))
        return match(p + 1, s + 1);
    return false;
}

void split_pattern(const std::string &full, std::string *folder, std::string *pattern)
{
    const size_t sep = full.find_last_of("\\/");
    if (sep == std::string::npos) {
        *folder = "./";
        *pattern = full;
    } else {
        *folder = full.substr(0, sep + 1);
        *pattern = full.substr(sep + 1);
    }
    if (pattern->empty())
        *pattern = "*";
}

DWORD attributes_of(const std::string &name, const struct stat &st)
{
    DWORD a = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    if (!name.empty() && name[0] == '.' && name != "." && name != "..")
        a |= FILE_ATTRIBUTE_HIDDEN;
    return a;
}

/* The listing's next match into a (fills it), false at its end. */
bool next_entry(Obj *o, WIN32_FIND_DATAA *a)
{
    while (struct dirent *e = readdir(o->d)) {
        if (!match(o->pattern.c_str(), e->d_name))
            continue;
        memset(a, 0, sizeof(*a));
        struct stat st;
        const std::string path = o->folder + e->d_name;
        if (stat(path.c_str(), &st) != 0)
            memset(&st, 0, sizeof(st));
        a->dwFileAttributes = attributes_of(e->d_name, st);
        const uint64_t size = (uint64_t)st.st_size;
        a->nFileSizeHigh = (DWORD)(size >> 32);
        a->nFileSizeLow = (DWORD)size;
        a->ftLastWriteTime = a->ftCreationTime = a->ftLastAccessTime = filetime_of((int64_t)st.st_mtime);
        strncpy(a->cFileName, e->d_name, MAX_PATH - 1);
        return true;
    }
    return false;
}

void to_wide(const WIN32_FIND_DATAA &a, WIN32_FIND_DATAW *w)
{
    memset(w, 0, sizeof(*w));
    w->dwFileAttributes = a.dwFileAttributes;
    w->ftCreationTime = a.ftCreationTime;
    w->ftLastAccessTime = a.ftLastAccessTime;
    w->ftLastWriteTime = a.ftLastWriteTime;
    w->nFileSizeHigh = a.nFileSizeHigh;
    w->nFileSizeLow = a.nFileSizeLow;
    const std::wstring n = pcutf::from_utf8(a.cFileName);
    wcsncpy(w->cFileName, n.c_str(), MAX_PATH - 1);
}

HANDLE find_first(const std::string &pattern, WIN32_FIND_DATAA *data)
{
    Obj *o = new Obj;
    o->dir = true;
    split_pattern(fix(pattern.c_str()), &o->folder, &o->pattern);
    o->d = opendir(o->folder.c_str());
    if (o->d == nullptr) {
        fail();
        delete o;
        return INVALID_HANDLE_VALUE;
    }
    if (!next_entry(o, data)) {
        closedir(o->d);
        delete o;
        t_lastError = ERROR_FILE_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    return o;
}

Obj *file_of(HANDLE h)
{
    if (h == INVALID_HANDLE_VALUE || h == nullptr)
        return nullptr;
    Obj *o = static_cast<Obj *>(h);
    return o->dir ? nullptr : o;
}

/* ---- EUC-JP (code page 20932) ------------------------------------------------ */

#include "platform/compat/eucjp_table.inc"

/* EUC-JP bytes -> UTF-32: ASCII, half-width katakana (0x8E xx), JIS X 0208
 * (two bytes 0xA1..0xFE).  JIS X 0212 (0x8F xx xx) is not in the games'
 * text.  strict: false on a byte sequence that is none of these (else
 * U+FFFD for it). */
bool euc_decode(const std::string &b, std::wstring *w, bool strict)
{
    w->clear();
    for (size_t i = 0; i < b.size();) {
        const unsigned c = (unsigned char)b[i];
        if (c < 0x80) {
            w->push_back((wchar_t)c);
            i++;
            continue;
        }
        if (c == 0x8E && i + 1 < b.size()) {
            const unsigned k = (unsigned char)b[i + 1];
            if (k >= 0xA1 && k <= 0xDF) {
                w->push_back((wchar_t)(0xFF61 + (k - 0xA1)));
                i += 2;
                continue;
            }
        }
        if (c >= 0xA1 && c <= 0xFE && i + 1 < b.size()) {
            const unsigned k = (unsigned char)b[i + 1];
            if (k >= 0xA1 && k <= 0xFE) {
                const uint16_t u = kJis0208ToUnicode[(c - 0xA1) * 94 + (k - 0xA1)];
                if (u != 0) {
                    w->push_back((wchar_t)u);
                    i += 2;
                    continue;
                }
            }
        }
        if (strict)
            return false;
        w->push_back((wchar_t)0xFFFD);
        i++;
    }
    return true;
}

/* UTF-32 -> EUC-JP; lossy: a character it lacks ('?' then). */
std::string euc_encode(const std::wstring &w, bool *lossy)
{
    static std::vector<uint16_t> back;      /* Unicode (BMP) -> EUC code, 0 none */
    if (back.empty()) {
        back.assign(0x10000, 0);
        for (int i = 94 * 94 - 1; i >= 0; i--)          /* (the first code of a character kept) */
            if (kJis0208ToUnicode[i] != 0)
                back[kJis0208ToUnicode[i]] = (uint16_t)(((0xA1 + i / 94) << 8) | (0xA1 + i % 94));
        for (const auto &a : kJis0208Alternates)
            if (back[a[1]] == 0)
                back[a[1]] = a[0];
    }
    *lossy = false;
    std::string s;
    for (wchar_t wc : w) {
        const uint32_t c = (uint32_t)wc;
        if (c < 0x80) {
            s.push_back((char)c);
        } else if (c >= 0xFF61 && c <= 0xFF9F) {
            s.push_back((char)0x8E);
            s.push_back((char)(0xA1 + (c - 0xFF61)));
        } else if (c < 0x10000 && back[c] != 0) {
            s.push_back((char)(back[c] >> 8));
            s.push_back((char)(back[c] & 0xFF));
        } else {
            s.push_back('?');
            *lossy = true;
        }
    }
    return s;
}

} // namespace

extern "C" {

DWORD GetLastError(void) { return t_lastError; }
void SetLastError(DWORD e) { t_lastError = e; }

HANDLE CreateFileA(LPCSTR path, DWORD access, DWORD, void *, DWORD disposition, DWORD, HANDLE)
{
    int flags = 0;
    if ((access & GENERIC_READ) && (access & GENERIC_WRITE))
        flags = O_RDWR;
    else if (access & GENERIC_WRITE)
        flags = O_WRONLY;
    else
        flags = O_RDONLY;
    switch (disposition) {
    case CREATE_NEW: flags |= O_CREAT | O_EXCL; break;
    case CREATE_ALWAYS: flags |= O_CREAT | O_TRUNC; break;
    case OPEN_ALWAYS: flags |= O_CREAT; break;
    case TRUNCATE_EXISTING: flags |= O_TRUNC; break;
    default: break;
    }
    const int fd = open(fix(path).c_str(), flags, 0666);
    if (fd < 0) {
        fail();
        return INVALID_HANDLE_VALUE;
    }
    Obj *o = new Obj;
    o->fd = fd;
    /* (CREATE_ALWAYS / OPEN_ALWAYS over an existing file: ERROR_ALREADY_EXISTS, as Windows sets it) */
    t_lastError = 0;
    return o;
}

HANDLE CreateFileW(LPCWSTR path, DWORD access, DWORD share, void *sec, DWORD disposition, DWORD flags, HANDLE t)
{
    return CreateFileA(utf8(path).c_str(), access, share, sec, disposition, flags, t);
}

BOOL ReadFile(HANDLE h, void *buf, DWORD bytes, DWORD *got, OVERLAPPED *ov)
{
    Obj *o = file_of(h);
    if (got)
        *got = 0;
    if (o == nullptr) {
        t_lastError = ERROR_ACCESS_DENIED;
        return FALSE;
    }
    ssize_t n;
    if (ov != nullptr) {
        const off_t at = (off_t)(((uint64_t)ov->OffsetHigh << 32) | ov->Offset);
        n = pread(o->fd, buf, bytes, at);
        if (n == 0 && bytes > 0) {
            t_lastError = ERROR_HANDLE_EOF;
            return FALSE;
        }
    } else {
        n = read(o->fd, buf, bytes);
    }
    if (n < 0) {
        fail();
        return FALSE;
    }
    if (got)
        *got = (DWORD)n;
    return TRUE;
}

BOOL WriteFile(HANDLE h, const void *buf, DWORD bytes, DWORD *put, OVERLAPPED *ov)
{
    Obj *o = file_of(h);
    if (put)
        *put = 0;
    if (o == nullptr) {
        t_lastError = ERROR_ACCESS_DENIED;
        return FALSE;
    }
    ssize_t n;
    if (ov != nullptr)
        n = pwrite(o->fd, buf, bytes, (off_t)(((uint64_t)ov->OffsetHigh << 32) | ov->Offset));
    else
        n = write(o->fd, buf, bytes);
    if (n < 0) {
        fail();
        return FALSE;
    }
    if (put)
        *put = (DWORD)n;
    return TRUE;
}

BOOL CloseHandle(HANDLE h)
{
    if (h == INVALID_HANDLE_VALUE || h == nullptr)
        return FALSE;
    Obj *o = static_cast<Obj *>(h);
    if (o->dir) {
        if (o->d)
            closedir(o->d);
    } else if (o->fd >= 0) {
        close(o->fd);
    }
    delete o;
    return TRUE;
}

BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER *size)
{
    Obj *o = file_of(h);
    struct stat st;
    if (o == nullptr || fstat(o->fd, &st) != 0) {
        fail();
        return FALSE;
    }
    size->QuadPart = (LONGLONG)st.st_size;
    return TRUE;
}

DWORD GetFileSize(HANDLE h, DWORD *high)
{
    LARGE_INTEGER s;
    if (!GetFileSizeEx(h, &s))
        return INVALID_FILE_SIZE;
    if (high)
        *high = (DWORD)((uint64_t)s.QuadPart >> 32);
    return (DWORD)s.QuadPart;
}

DWORD SetFilePointer(HANDLE h, LONG distance, LONG *high, DWORD method)
{
    Obj *o = file_of(h);
    if (o == nullptr)
        return INVALID_SET_FILE_POINTER;
    int64_t d = distance;
    if (high != nullptr)
        d = (int64_t)(((uint64_t)(uint32_t)*high << 32) | (uint32_t)distance);
    const int whence = method == FILE_BEGIN ? SEEK_SET : method == FILE_CURRENT ? SEEK_CUR : SEEK_END;
    const off_t r = lseek(o->fd, (off_t)d, whence);
    if (r < 0) {
        fail();
        return INVALID_SET_FILE_POINTER;
    }
    if (high != nullptr)
        *high = (LONG)((uint64_t)r >> 32);
    return (DWORD)r;
}

BOOL SetEndOfFile(HANDLE h)
{
    Obj *o = file_of(h);
    if (o == nullptr)
        return FALSE;
    const off_t at = lseek(o->fd, 0, SEEK_CUR);
    return ftruncate(o->fd, at) == 0 ? TRUE : (fail(), FALSE);
}

BOOL FlushFileBuffers(HANDLE h)
{
    return file_of(h) != nullptr ? TRUE : FALSE;
}

BOOL SetFileTime(HANDLE h, const FILETIME *, const FILETIME *, const FILETIME *)
{
    /* (the cards' file times: kept by the file system as written) */
    return file_of(h) != nullptr ? TRUE : FALSE;
}

HANDLE FindFirstFileExA(LPCSTR pattern, FINDEX_INFO_LEVELS, void *data, FINDEX_SEARCH_OPS, void *, DWORD)
{
    return find_first(pattern, static_cast<WIN32_FIND_DATAA *>(data));
}

HANDLE FindFirstFileExW(LPCWSTR pattern, FINDEX_INFO_LEVELS, void *data, FINDEX_SEARCH_OPS, void *, DWORD)
{
    WIN32_FIND_DATAA a;
    HANDLE h = find_first(utf8(pattern), &a);
    if (h != INVALID_HANDLE_VALUE)
        to_wide(a, static_cast<WIN32_FIND_DATAW *>(data));
    return h;
}

HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *data) { return find_first(pattern, data); }

HANDLE FindFirstFileW(LPCWSTR pattern, WIN32_FIND_DATAW *data)
{
    return FindFirstFileExW(pattern, FindExInfoStandard, data, FindExSearchNameMatch, nullptr, 0);
}

BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *data)
{
    if (h == INVALID_HANDLE_VALUE || h == nullptr || !static_cast<Obj *>(h)->dir)
        return FALSE;
    if (!next_entry(static_cast<Obj *>(h), data)) {
        t_lastError = 18;                   /* ERROR_NO_MORE_FILES */
        return FALSE;
    }
    return TRUE;
}

BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW *data)
{
    WIN32_FIND_DATAA a;
    if (!FindNextFileA(h, &a))
        return FALSE;
    to_wide(a, data);
    return TRUE;
}

BOOL FindClose(HANDLE h) { return CloseHandle(h); }

DWORD GetFileAttributesA(LPCSTR path)
{
    struct stat st;
    if (stat(fix(path).c_str(), &st) != 0) {
        fail();
        return INVALID_FILE_ATTRIBUTES;
    }
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    const char *name = slash > bslash ? slash + 1 : bslash != nullptr ? bslash + 1 : path;
    return attributes_of(name, st);
}

DWORD GetFileAttributesW(LPCWSTR path) { return GetFileAttributesA(utf8(path).c_str()); }

BOOL GetFileAttributesExA(LPCSTR path, GET_FILEEX_INFO_LEVELS, void *info)
{
    struct stat st;
    const std::string p = fix(path);
    if (stat(p.c_str(), &st) != 0) {
        fail();
        return FALSE;
    }
    WIN32_FILE_ATTRIBUTE_DATA *a = static_cast<WIN32_FILE_ATTRIBUTE_DATA *>(info);
    const size_t sep = p.find_last_of('/');
    a->dwFileAttributes = attributes_of(sep == std::string::npos ? p : p.substr(sep + 1), st);
    a->ftCreationTime = a->ftLastAccessTime = a->ftLastWriteTime = filetime_of((int64_t)st.st_mtime);
    a->nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32);
    a->nFileSizeLow = (DWORD)st.st_size;
    return TRUE;
}

BOOL CreateDirectoryA(LPCSTR path, void *)
{
    if (mkdir(fix(path).c_str(), 0777) == 0)
        return TRUE;
    fail();
    return FALSE;
}

BOOL CreateDirectoryW(LPCWSTR path, void *s) { return CreateDirectoryA(utf8(path).c_str(), s); }
BOOL RemoveDirectoryA(LPCSTR path) { return rmdir(fix(path).c_str()) == 0 ? TRUE : (fail(), FALSE); }
BOOL RemoveDirectoryW(LPCWSTR path) { return RemoveDirectoryA(utf8(path).c_str()); }
BOOL DeleteFileA(LPCSTR path) { return unlink(fix(path).c_str()) == 0 ? TRUE : (fail(), FALSE); }
BOOL DeleteFileW(LPCWSTR path) { return DeleteFileA(utf8(path).c_str()); }

BOOL MoveFileA(LPCSTR from, LPCSTR to)
{
    struct stat st;
    const std::string f = fix(from), t = fix(to);
    if (stat(t.c_str(), &st) == 0) {        /* (Windows' MoveFile does not replace) */
        t_lastError = ERROR_ALREADY_EXISTS;
        return FALSE;
    }
    return rename(f.c_str(), t.c_str()) == 0 ? TRUE : (fail(), FALSE);
}

BOOL MoveFileW(LPCWSTR from, LPCWSTR to) { return MoveFileA(utf8(from).c_str(), utf8(to).c_str()); }

/* ---- Code pages: UTF-8 ("ANSI" and CP_UTF8), Latin-1, EUC-JP ---------------- */

int MultiByteToWideChar(UINT cp, DWORD flags, const char *src, int srcLen, wchar_t *dst, int dstLen)
{
    const std::string s = srcLen < 0 ? std::string(src) : std::string(src, (size_t)srcLen);
    std::wstring w;
    if (cp == CP_LATIN1) {
        for (unsigned char c : s)
            w.push_back((wchar_t)c);
    } else if (cp == CP_EUCJP) {
        if (!euc_decode(s, &w, (flags & MB_ERR_INVALID_CHARS) != 0)) {
            t_lastError = 1113;             /* ERROR_NO_UNICODE_TRANSLATION */
            return 0;
        }
    } else {
        w = pcutf::from_utf8(s);
    }
    const int need = (int)w.size() + (srcLen < 0 ? 1 : 0);  /* (-1: the terminator counted) */
    if (dstLen == 0)
        return need;
    if (need > dstLen) {
        t_lastError = 122;                  /* ERROR_INSUFFICIENT_BUFFER */
        return 0;
    }
    memcpy(dst, w.c_str(), (size_t)need * sizeof(wchar_t));
    return need;
}

int WideCharToMultiByte(UINT cp, DWORD, const wchar_t *src, int srcLen, char *dst, int dstLen, const char *,
                        BOOL *usedDefault)
{
    const std::wstring w = srcLen < 0 ? std::wstring(src) : std::wstring(src, (size_t)srcLen);
    std::string s;
    bool lossy = false;
    if (cp == CP_LATIN1) {
        for (wchar_t c : w) {
            if ((uint32_t)c <= 0xFF) {
                s.push_back((char)c);
            } else {
                s.push_back('?');
                lossy = true;
            }
        }
    } else if (cp == CP_EUCJP) {
        s = euc_encode(w, &lossy);
    } else {
        s = pcutf::to_utf8(w);              /* (UTF-8 spells every name) */
    }
    if (usedDefault)
        *usedDefault = lossy ? TRUE : FALSE;
    const int need = (int)s.size() + (srcLen < 0 ? 1 : 0);
    if (dstLen == 0)
        return need;
    if (need > dstLen) {
        t_lastError = 122;
        return 0;
    }
    memcpy(dst, s.c_str(), (size_t)need);
    return need;
}

/* ---- Time ----------------------------------------------------------------- */

ULONGLONG GetTickCount64(void)
{
    return (ULONGLONG)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

DWORD GetTickCount(void) { return (DWORD)GetTickCount64(); }

void GetSystemTimeAsFileTime(FILETIME *ft)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *ft = filetime_of((int64_t)ts.tv_sec, (int64_t)ts.tv_nsec / 100);
}

BOOL FileTimeToSystemTime(const FILETIME *ft, SYSTEMTIME *st)
{
    const uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    const int64_t secs = (int64_t)(t / 10000000ULL) - kEpochDiff;
    int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    int y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    st->wYear = (WORD)y;
    st->wMonth = (WORD)m;
    st->wDay = (WORD)d;
    st->wDayOfWeek = (WORD)(((days % 7) + 11) % 7);   /* 1970-01-01: Thursday */
    st->wHour = (WORD)(rem / 3600);
    st->wMinute = (WORD)(rem / 60 % 60);
    st->wSecond = (WORD)(rem % 60);
    st->wMilliseconds = (WORD)((t / 10000ULL) % 1000);
    return TRUE;
}

BOOL SystemTimeToFileTime(const SYSTEMTIME *st, FILETIME *ft)
{
    if (st->wMonth < 1 || st->wMonth > 12 || st->wDay < 1 || st->wDay > 31 || st->wHour > 23 || st->wMinute > 59 ||
        st->wSecond > 59) {
        t_lastError = 87;                   /* ERROR_INVALID_PARAMETER */
        return FALSE;
    }
    const int64_t secs = days_from_civil(st->wYear, st->wMonth, st->wDay) * 86400 + st->wHour * 3600 +
                         st->wMinute * 60 + st->wSecond;
    *ft = filetime_of(secs, (int64_t)st->wMilliseconds * 10000);
    return TRUE;
}

void GetSystemTime(SYSTEMTIME *st)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    FileTimeToSystemTime(&ft, st);
}

void GetLocalTime(SYSTEMTIME *st)
{
    const time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    st->wYear = (WORD)(lt.tm_year + 1900);
    st->wMonth = (WORD)(lt.tm_mon + 1);
    st->wDay = (WORD)lt.tm_mday;
    st->wDayOfWeek = (WORD)lt.tm_wday;
    st->wHour = (WORD)lt.tm_hour;
    st->wMinute = (WORD)lt.tm_min;
    st->wSecond = (WORD)lt.tm_sec;
    st->wMilliseconds = 0;
}

/* ---- The wide profile functions ------------------------------------------- */

DWORD GetPrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR def, wchar_t *out, DWORD size, LPCWSTR file)
{
    std::vector<char> buf((size_t)size * 4 + 8);
    const std::string s = utf8(section), k = utf8(key), d = utf8(def), f = utf8(file);
    const DWORD n = GetPrivateProfileStringA(section ? s.c_str() : nullptr, key ? k.c_str() : nullptr,
                                             def ? d.c_str() : "", buf.data(), (DWORD)buf.size(), f.c_str());
    const std::wstring w = pcutf::from_utf8(std::string(buf.data(), n));
    if (size == 0)
        return 0;
    const size_t m = w.size() < size - 1 ? w.size() : size - 1;
    memcpy(out, w.c_str(), m * sizeof(wchar_t));
    out[m] = 0;
    return (DWORD)m;
}

UINT GetPrivateProfileIntW(LPCWSTR section, LPCWSTR key, int def, LPCWSTR file)
{
    return GetPrivateProfileIntA(utf8(section).c_str(), utf8(key).c_str(), def, utf8(file).c_str());
}

BOOL WritePrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR value, LPCWSTR file)
{
    const std::string s = utf8(section), k = utf8(key), v = utf8(value), f = utf8(file);
    return WritePrivateProfileStringA(section ? s.c_str() : nullptr, key ? k.c_str() : nullptr,
                                      value ? v.c_str() : nullptr, f.c_str());
}

DWORD GetEnvironmentVariableA(LPCSTR name, char *out, DWORD size)
{
    const char *v = getenv(name);
    if (v == nullptr) {
        t_lastError = 203;                  /* ERROR_ENVVAR_NOT_FOUND */
        return 0;
    }
    const DWORD n = (DWORD)strlen(v);
    if (n + 1 > size)
        return n + 1;
    memcpy(out, v, n + 1);
    return n;
}

WORD GetUserDefaultUILanguage(void)
{
#ifdef __vita__
    int lang = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) < 0)
        return LANG_ENGLISH;
    switch (lang) {
    case SCE_SYSTEM_PARAM_LANG_JAPANESE: return LANG_JAPANESE;
    case SCE_SYSTEM_PARAM_LANG_FRENCH: return LANG_FRENCH;
    case SCE_SYSTEM_PARAM_LANG_SPANISH: return LANG_SPANISH;
    case SCE_SYSTEM_PARAM_LANG_GERMAN: return LANG_GERMAN;
    case SCE_SYSTEM_PARAM_LANG_ITALIAN: return LANG_ITALIAN;
    case SCE_SYSTEM_PARAM_LANG_PORTUGUESE_PT:
    case SCE_SYSTEM_PARAM_LANG_PORTUGUESE_BR: return LANG_PORTUGUESE;
    case SCE_SYSTEM_PARAM_LANG_RUSSIAN: return LANG_RUSSIAN;
    case SCE_SYSTEM_PARAM_LANG_POLISH: return LANG_POLISH;
    default: return LANG_ENGLISH;
    }
#else
    /* (a development host: LANG=fr_FR.UTF-8 ...) */
    const char *l = getenv("LANG");
    if (l == nullptr)
        return LANG_ENGLISH;
    if (!strncmp(l, "fr", 2)) return LANG_FRENCH;
    if (!strncmp(l, "de", 2)) return LANG_GERMAN;
    if (!strncmp(l, "it", 2)) return LANG_ITALIAN;
    if (!strncmp(l, "es", 2)) return LANG_SPANISH;
    if (!strncmp(l, "ja", 2)) return LANG_JAPANESE;
    if (!strncmp(l, "ru", 2)) return LANG_RUSSIAN;
    if (!strncmp(l, "pt", 2)) return LANG_PORTUGUESE;
    if (!strncmp(l, "pl", 2)) return LANG_POLISH;
    return LANG_ENGLISH;
#endif
}

int _vscprintf(const char *fmt, va_list ap)
{
    va_list c;
    va_copy(c, ap);
    const int n = vsnprintf(nullptr, 0, fmt, c);
    va_end(c);
    return n;
}

int _vscwprintf(const wchar_t *fmt, va_list ap)
{
    /* (vswprintf has no counting form: a buffer grown until it fits) */
    for (size_t cap = 256; cap <= (1u << 20); cap *= 4) {
        std::vector<wchar_t> buf(cap);
        va_list c;
        va_copy(c, ap);
        const int n = vswprintf(buf.data(), cap, fmt, c);
        va_end(c);
        if (n >= 0)
            return n;
    }
    return -1;
}

int _wcsicmp(const wchar_t *a, const wchar_t *b)
{
    for (;; a++, b++) {
        const wint_t x = towlower((wint_t)*a), y = towlower((wint_t)*b);
        if (x != y || x == 0)
            return (int)x - (int)y;
    }
}

int _wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++, a++, b++) {
        const wint_t x = towlower((wint_t)*a), y = towlower((wint_t)*b);
        if (x != y || x == 0)
            return (int)x - (int)y;
    }
    return 0;
}

} // extern "C"

#endif /* !_WIN32 */
