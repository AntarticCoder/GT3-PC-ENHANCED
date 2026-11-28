/* path_wrap.cpp - the C library's path functions with the port's paths
 * (PS Vita: docs/vita.md).
 *
 * The platform code builds its paths as Windows does, with '\' (about 130
 * places: game_dir() + "saves\\" ...; SQLite and libchdr receive them too).
 * The Vita's file system takes '/' only, so the executable is linked with
 * --wrap for each libc function that takes a path (cmake/vita.cmake): every
 * call, ours or a library's, comes here first, and goes on to the real one
 * (__real_<name>) with the '\' turned to '/'.  Drive names (ux0:) and the
 * case of names need nothing: the Vita's exFAT, as Windows' file systems,
 * ignores case. */
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

/* The path with '/' for '\', in `buf' (paths longer than it go through as
 * they are: no file name of the game is that long). */
const char *fix(const char *path, char *buf, size_t size)
{
    if (path == nullptr || strchr(path, '\\') == nullptr)
        return path;
    const size_t n = strlen(path);
    if (n + 1 > size)
        return path;
    for (size_t i = 0; i <= n; i++)
        buf[i] = path[i] == '\\' ? '/' : path[i];
    return buf;
}

constexpr size_t kMax = 1024;

} // namespace

extern "C" {

FILE *__real_fopen(const char *path, const char *mode);
FILE *__real_freopen(const char *path, const char *mode, FILE *f);
int __real_open(const char *path, int flags, ...);
int __real_stat(const char *path, struct stat *st);
int __real_lstat(const char *path, struct stat *st);
int __real_mkdir(const char *path, mode_t mode);
int __real_rmdir(const char *path);
DIR *__real_opendir(const char *path);
int __real_rename(const char *from, const char *to);
int __real_remove(const char *path);
int __real_unlink(const char *path);
int __real_access(const char *path, int mode);
int __real_truncate(const char *path, off_t length);

FILE *__wrap_fopen(const char *path, const char *mode)
{
    char b[kMax];
    return __real_fopen(fix(path, b, sizeof(b)), mode);
}

FILE *__wrap_freopen(const char *path, const char *mode, FILE *f)
{
    char b[kMax];
    return __real_freopen(fix(path, b, sizeof(b)), mode, f);
}

int __wrap_open(const char *path, int flags, ...)
{
    char b[kMax];
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    return __real_open(fix(path, b, sizeof(b)), flags, mode);
}

int __wrap_stat(const char *path, struct stat *st)
{
    char b[kMax];
    return __real_stat(fix(path, b, sizeof(b)), st);
}

int __wrap_lstat(const char *path, struct stat *st)
{
    char b[kMax];
    return __real_lstat(fix(path, b, sizeof(b)), st);
}

int __wrap_mkdir(const char *path, mode_t mode)
{
    char b[kMax];
    return __real_mkdir(fix(path, b, sizeof(b)), mode);
}

int __wrap_rmdir(const char *path)
{
    char b[kMax];
    return __real_rmdir(fix(path, b, sizeof(b)));
}

DIR *__wrap_opendir(const char *path)
{
    char b[kMax];
    return __real_opendir(fix(path, b, sizeof(b)));
}

int __wrap_rename(const char *from, const char *to)
{
    char a[kMax], b[kMax];
    return __real_rename(fix(from, a, sizeof(a)), fix(to, b, sizeof(b)));
}

int __wrap_remove(const char *path)
{
    char b[kMax];
    return __real_remove(fix(path, b, sizeof(b)));
}

int __wrap_unlink(const char *path)
{
    char b[kMax];
    return __real_unlink(fix(path, b, sizeof(b)));
}

int __wrap_access(const char *path, int mode)
{
    char b[kMax];
    return __real_access(fix(path, b, sizeof(b)), mode);
}

int __wrap_truncate(const char *path, off_t length)
{
    char b[kMax];
    return __real_truncate(fix(path, b, sizeof(b)), length);
}

} // extern "C"
