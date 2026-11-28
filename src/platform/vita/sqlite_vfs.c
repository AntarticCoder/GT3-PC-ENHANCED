/* sqlite_vfs.c - SQLite's files on the PS Vita (docs/vita.md).
 *
 * SQLite is built with SQLITE_OS_OTHER there (cmake/sqlite.cmake): no Unix
 * layer, this one in its place - the database files through the C library's
 * stdio (VitaSDK's newlib over sceIo), no locks (one game thread runs at a
 * time, and no other program opens them).  What the game asks of SQLite:
 * open a database file and copy its pages into memory (platform/
 * sqlite_file.cpp, param_db.cpp, gcf_tables.cpp), and in-memory databases
 * (sqlite3_deserialize: SQLite's own memdb, registered by itself). */
#include <sqlite3.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <psp2/kernel/threadmgr.h>

typedef struct {
    sqlite3_file base;
    FILE *f;
    char *path;
    int deleteOnClose;
} VitaFile;

static int vf_close(sqlite3_file *p)
{
    VitaFile *v = (VitaFile *)p;
    if (v->f != NULL)
        fclose(v->f);
    if (v->deleteOnClose && v->path != NULL)
        remove(v->path);
    free(v->path);
    v->f = NULL;
    v->path = NULL;
    return SQLITE_OK;
}

static int vf_read(sqlite3_file *p, void *buf, int amt, sqlite3_int64 ofs)
{
    VitaFile *v = (VitaFile *)p;
    if (fseek(v->f, (long)ofs, SEEK_SET) != 0)
        return SQLITE_IOERR_READ;
    const size_t got = fread(buf, 1, (size_t)amt, v->f);
    if (got == (size_t)amt)
        return SQLITE_OK;
    if (ferror(v->f))
        return SQLITE_IOERR_READ;
    memset((char *)buf + got, 0, (size_t)amt - got);    /* (SQLite's contract for a short read) */
    return SQLITE_IOERR_SHORT_READ;
}

static int vf_write(sqlite3_file *p, const void *buf, int amt, sqlite3_int64 ofs)
{
    VitaFile *v = (VitaFile *)p;
    if (fseek(v->f, (long)ofs, SEEK_SET) != 0)
        return SQLITE_IOERR_WRITE;
    return fwrite(buf, 1, (size_t)amt, v->f) == (size_t)amt ? SQLITE_OK : SQLITE_IOERR_WRITE;
}

static int vf_truncate(sqlite3_file *p, sqlite3_int64 size)
{
    VitaFile *v = (VitaFile *)p;
    fflush(v->f);
    return ftruncate(fileno(v->f), (off_t)size) == 0 ? SQLITE_OK : SQLITE_IOERR_TRUNCATE;
}

static int vf_sync(sqlite3_file *p, int flags)
{
    (void)flags;
    VitaFile *v = (VitaFile *)p;
    return fflush(v->f) == 0 ? SQLITE_OK : SQLITE_IOERR_FSYNC;
}

static int vf_file_size(sqlite3_file *p, sqlite3_int64 *size)
{
    VitaFile *v = (VitaFile *)p;
    if (fseek(v->f, 0, SEEK_END) != 0)
        return SQLITE_IOERR_FSTAT;
    *size = (sqlite3_int64)ftell(v->f);
    return SQLITE_OK;
}

static int vf_lock(sqlite3_file *p, int level) { (void)p; (void)level; return SQLITE_OK; }
static int vf_unlock(sqlite3_file *p, int level) { (void)p; (void)level; return SQLITE_OK; }
static int vf_check_reserved(sqlite3_file *p, int *out) { (void)p; *out = 0; return SQLITE_OK; }
static int vf_file_control(sqlite3_file *p, int op, void *arg) { (void)p; (void)op; (void)arg; return SQLITE_NOTFOUND; }
static int vf_sector_size(sqlite3_file *p) { (void)p; return 512; }
static int vf_device_chars(sqlite3_file *p) { (void)p; return 0; }

static const sqlite3_io_methods kMethods = {
    1, vf_close, vf_read, vf_write, vf_truncate, vf_sync, vf_file_size, vf_lock, vf_unlock,
    vf_check_reserved, vf_file_control, vf_sector_size, vf_device_chars,
    NULL, NULL, NULL, NULL, NULL, NULL
};

static int vfs_open(sqlite3_vfs *vfs, const char *name, sqlite3_file *p, int flags, int *outFlags)
{
    (void)vfs;
    VitaFile *v = (VitaFile *)p;
    memset(v, 0, sizeof(*v));
    char tmp[64];
    if (name == NULL) {
        /* a temporary file of SQLite's own (temporary tables live in memory:
         * SQLITE_TEMP_STORE 3; a statement journal may still want one) */
        static unsigned n = 0;
        snprintf(tmp, sizeof(tmp), "ux0:data/gt3pc/sqlite_%u.tmp", ++n);
        name = tmp;
        flags |= SQLITE_OPEN_DELETEONCLOSE | SQLITE_OPEN_CREATE;
    }
    const int rw = (flags & SQLITE_OPEN_READWRITE) != 0;
    FILE *f = fopen(name, rw ? "r+b" : "rb");
    if (f == NULL && rw && (flags & SQLITE_OPEN_CREATE)) {
        f = fopen(name, "w+b");
    } else if (f == NULL && rw) {
        f = fopen(name, "rb");              /* (a read-only file opened read-write: SQLite takes it so) */
        flags = (flags & ~SQLITE_OPEN_READWRITE) | SQLITE_OPEN_READONLY;
    }
    if (f == NULL)
        return SQLITE_CANTOPEN;
    v->base.pMethods = &kMethods;
    v->f = f;
    v->deleteOnClose = (flags & SQLITE_OPEN_DELETEONCLOSE) != 0;
    v->path = strdup(name);
    if (outFlags != NULL)
        *outFlags = flags;
    return SQLITE_OK;
}

static int vfs_delete(sqlite3_vfs *vfs, const char *name, int sync)
{
    (void)vfs;
    (void)sync;
    return remove(name) == 0 ? SQLITE_OK : SQLITE_IOERR_DELETE_NOENT;
}

static int vfs_access(sqlite3_vfs *vfs, const char *name, int flags, int *out)
{
    (void)vfs;
    (void)flags;
    struct stat st;
    *out = stat(name, &st) == 0 && (flags != SQLITE_ACCESS_EXISTS || st.st_size > 0 || 1);
    return SQLITE_OK;
}

static int vfs_full_pathname(sqlite3_vfs *vfs, const char *name, int n, char *out)
{
    (void)vfs;
    snprintf(out, (size_t)n, "%s", name);   /* (the Vita's paths are whole: ux0:...) */
    return SQLITE_OK;
}

static int vfs_randomness(sqlite3_vfs *vfs, int n, char *out)
{
    (void)vfs;
    for (int i = 0; i < n; i++)
        out[i] = (char)rand();
    return n;
}

static int vfs_sleep(sqlite3_vfs *vfs, int us)
{
    (void)vfs;
    sceKernelDelayThread((SceUInt)us);
    return us;
}

static int vfs_current_time_int64(sqlite3_vfs *vfs, sqlite3_int64 *out)
{
    (void)vfs;
    /* milliseconds since the Julian day 0 */
    *out = (sqlite3_int64)time(NULL) * 1000 + (sqlite3_int64)210866760000000LL;
    return SQLITE_OK;
}

static int vfs_current_time(sqlite3_vfs *vfs, double *out)
{
    sqlite3_int64 ms;
    vfs_current_time_int64(vfs, &ms);
    *out = (double)ms / 86400000.0;
    return SQLITE_OK;
}

static int vfs_last_error(sqlite3_vfs *vfs, int n, char *out)
{
    (void)vfs;
    if (n > 0)
        out[0] = 0;
    return 0;
}

static sqlite3_vfs g_vfs = {
    2, sizeof(VitaFile), 512, NULL, "vita", NULL,
    vfs_open, vfs_delete, vfs_access, vfs_full_pathname,
    NULL, NULL, NULL, NULL,
    vfs_randomness, vfs_sleep, vfs_current_time, vfs_last_error, vfs_current_time_int64,
    NULL, NULL, NULL
};

int sqlite3_os_init(void)
{
    return sqlite3_vfs_register(&g_vfs, 1);
}

int sqlite3_os_end(void)
{
    return SQLITE_OK;
}
