/*
 * KERNEL32: files, directories, file mappings, the console, profile strings.
 * Paths go through files.c (C:\WA = the game folder, writes to the overlay).
 */
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "w32.h"
#include "files.h"
#include "settings.h"

#define INVALID_HANDLE 0xFFFFFFFFu
#define GENERIC_READ   0x80000000u
#define GENERIC_WRITE  0x40000000u
#define CREATE_NEW        1u
#define CREATE_ALWAYS     2u
#define OPEN_EXISTING     3u
#define OPEN_ALWAYS       4u
#define TRUNCATE_EXISTING 5u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_ARCHIVE   0x20u
#define FT_EPOCH_DIFF 116444736000000000ull

typedef struct {
    SDL_IOStream *io;
    char host[GPATH_MAX * 2];
    int writable;
    int console;        /* 0, or 1/2/3 for stdin/stdout/stderr */
} FileObj;

typedef struct {
    PathEntry *e;
    int n, i;
} FindObj;

typedef struct {
    uint32_t file;      /* file handle or INVALID_HANDLE (anonymous) */
    uint32_t protect;
    uint64_t size;
} MapObj;

#define VIEW_MAX 64
static struct { uint32_t va, size; FileObj *f; uint64_t off; int write_back; } g_views[VIEW_MAX];
static uint32_t g_std[3];

static uint64_t sdl_to_ft(int64_t t) { return (uint64_t)(t / 100) + FT_EPOCH_DIFF; }
static void put_ft(uint32_t va, uint64_t ft)
{
    if (!va) return;
    MEM32(va) = (uint32_t)ft;
    MEM32(va + 4) = (uint32_t)(ft >> 32);
}

/* Guest path argument -> absolute guest path; sets the last error if unusable. */
static int guest_path(uint32_t va, char *gabs)
{
    if (!va || !path_guest_abs(GSTR(va), gabs, GPATH_MAX)) {
        set_last_error(ERROR_PATH_NOT_FOUND);
        return 0;
    }
    return 1;
}

/* ---- opening files ---- */

static uint32_t open_file(const char *gabs, uint32_t access, uint32_t disp)
{
    char host[GPATH_MAX * 2], over[GPATH_MAX * 2];
    int t = path_lookup(gabs, host, sizeof(host));
    int want_write = (access & (GENERIC_WRITE | 0x2u | 0x10000000u)) != 0;  /* + FILE_WRITE_DATA, GENERIC_ALL */
    int existed = t == PATH_FILE;
    const char *mode;
    FileObj *f;

    if (t == PATH_DIR) { set_last_error(ERROR_ACCESS_DENIED); return INVALID_HANDLE; }
    switch (disp) {
    case CREATE_NEW:
        if (existed) { set_last_error(ERROR_FILE_EXISTS); return INVALID_HANDLE; }
        break;
    case OPEN_EXISTING:
    case TRUNCATE_EXISTING:
        if (!existed) {
            set_last_error(path_parent_exists(gabs) ? ERROR_FILE_NOT_FOUND : ERROR_PATH_NOT_FOUND);
            return INVALID_HANDLE;
        }
        break;
    case CREATE_ALWAYS:
    case OPEN_ALWAYS:
        break;
    default:
        set_last_error(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE;
    }
    if (!existed && !path_parent_exists(gabs)) { set_last_error(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE; }

    if (disp == CREATE_ALWAYS || disp == TRUNCATE_EXISTING || !existed) {
        /* A new or truncated file: always in the overlay. */
        path_make_overlay_parent(gabs);
        path_overlay(gabs, over, sizeof(over));
        snprintf(host, sizeof(host), "%s", over);
        mode = "w+b";
        want_write = 1;
    } else if (want_write) {
        path_overlay(gabs, over, sizeof(over));
        if (strcmp(over, host)) {
            /* Copy-on-write from the game folder. */
            path_make_overlay_parent(gabs);
            if (!SDL_CopyFile(host, over)) {
                port_log("[FILE] cannot copy %s to the overlay: %s\n", gabs, SDL_GetError());
                set_last_error(ERROR_ACCESS_DENIED);
                return INVALID_HANDLE;
            }
            snprintf(host, sizeof(host), "%s", over);
        }
        mode = "r+b";
    } else {
        mode = "rb";
    }
    f = (FileObj *)SDL_calloc(1, sizeof(*f));
    f->io = SDL_IOFromFile(host, mode);
    if (!f->io) {
        port_log("[FILE] open %s (%s) failed: %s\n", host, mode, SDL_GetError());
        SDL_free(f);
        set_last_error(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE;
    }
    snprintf(f->host, sizeof(f->host), "%s", host);
    f->writable = mode[0] != 'r' || mode[1] == '+';
    set_last_error(existed && (disp == CREATE_ALWAYS || disp == OPEN_ALWAYS) ? ERROR_ALREADY_EXISTS : 0);
    if (w32_trace) port_log("[FILE] open %s -> %s (%s)\n", gabs, host, mode);
    return handle_new(H_FILE, f);
}

W32(CreateFileA)
{
    char gabs[GPATH_MAX];
    if (!guest_path(ARG(0), gabs)) RET(7, INVALID_HANDLE);
    RET(7, open_file(gabs, ARG(1), ARG(4)));
}

W32(CreateFileW)
{
    char name[GPATH_MAX], gabs[GPATH_MAX];
    if (!ARG(0)) { set_last_error(ERROR_PATH_NOT_FOUND); RET(7, INVALID_HANDLE); }
    w32_w2a(ARG(0), name, sizeof(name));
    if (!path_guest_abs(name, gabs, sizeof(gabs))) { set_last_error(ERROR_PATH_NOT_FOUND); RET(7, INVALID_HANDLE); }
    RET(7, open_file(gabs, ARG(1), ARG(4)));
}

/* OFSTRUCT: cBytes, fFixedDisk, nErrCode (2), reserved (4), szPathName[128]. */
W32(OpenFile)
{
    char gabs[GPATH_MAX], host[GPATH_MAX * 2];
    uint32_t of = ARG(1), style = ARG(2), h;
    if (!guest_path(ARG(0), gabs)) RET(3, INVALID_HANDLE);
    if (of) {
        MEM8(of) = 136;
        MEM8(of + 1) = 1;
        snprintf((char *)G2H(of + 8), 128, "%s", gabs);
    }
    if (style & 0x0100u) RET(3, 0);                                   /* OF_PARSE */
    if (style & 0x0200u) {                                             /* OF_DELETE */
        path_overlay(gabs, host, sizeof(host));
        RET(3, SDL_RemovePath(host) ? 1u : INVALID_HANDLE);
    }
    if (style & 0x4000u) {                                             /* OF_EXIST */
        if (path_lookup(gabs, host, sizeof(host)) == PATH_FILE) RET(3, 1);
        if (of) MEM16(of + 2) = ERROR_FILE_NOT_FOUND;
        RET(3, INVALID_HANDLE);
    }
    h = open_file(gabs, (style & 3) ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ,
                  (style & 0x1000u) ? CREATE_ALWAYS : OPEN_EXISTING);
    if (h == INVALID_HANDLE && of) MEM16(of + 2) = (uint16_t)MEM32(g_fs_base + TIB_LAST_ERROR);
    RET(3, h);
}

/* ---- the console ---- */

static FileObj *std_file(int which)
{
    FileObj *f = (FileObj *)SDL_calloc(1, sizeof(*f));
    f->console = which + 1;
    f->writable = which != 0;
    return f;
}

W32(GetStdHandle)
{
    uint32_t n = ARG(0);
    int which = n == 0xFFFFFFF6u ? 0 : n == 0xFFFFFFF5u ? 1 : n == 0xFFFFFFF4u ? 2 : -1;
    if (which < 0) { set_last_error(ERROR_INVALID_HANDLE); RET(1, INVALID_HANDLE); }
    if (!g_std[which]) g_std[which] = handle_new(H_FILE, std_file(which));
    RET(1, g_std[which]);
}

W32(SetStdHandle) { RET(2, 1); }
W32(GetConsoleMode) { set_last_error(ERROR_INVALID_HANDLE); RET(2, 0); }
W32(GetConsoleCP) { RET(0, 850); }
W32(GetConsoleOutputCP) { RET(0, 850); }
W32(SetConsoleCP) { RET(1, 1); }
W32(SetConsoleOutputCP) { RET(1, 1); }
W32(AllocConsole) { RET(0, 1); }
W32(FreeConsole) { RET(0, 1); }
W32(SetHandleCount) { RET(1, ARG(0)); }

static void console_write(const char *s, uint32_t n)
{
    char buf[1024];
    while (n) {
        uint32_t k = n < sizeof(buf) - 1 ? n : (uint32_t)sizeof(buf) - 1;
        memcpy(buf, s, k);
        buf[k] = 0;
        port_log("%s", buf);
        s += k;
        n -= k;
    }
}

W32(WriteConsoleA)
{
    console_write((const char *)ARGP(1), ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = ARG(2);
    RET(5, 1);
}

W32(WriteConsoleW)
{
    char buf[1024];
    uint32_t i, n = ARG(2);
    for (i = 0; i < n && i < sizeof(buf) - 1; i++) {
        uint16_t c = MEM16(ARG(1) + 2 * i);
        buf[i] = c < 256 ? (char)c : '?';
    }
    console_write(buf, i);
    if (ARG(3)) MEM32(ARG(3)) = n;
    RET(5, 1);
}

/* ---- reading and writing ---- */

static FileObj *file_arg(uint32_t h)
{
    FileObj *f = (FileObj *)handle_get(h, H_FILE);
    if (!f) set_last_error(ERROR_INVALID_HANDLE);
    return f;
}

W32(ReadFile)
{
    FileObj *f = file_arg(ARG(0));
    size_t got = 0;
    if (ARG(3)) MEM32(ARG(3)) = 0;
    if (!f) RET(5, 0);
    if (ARG(4)) port_log("[FILE] overlapped ReadFile is not supported\n");
    if (f->io && ARG(2)) got = SDL_ReadIO(f->io, ARGP(1), ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = (uint32_t)got;
    RET(5, 1);
}

W32(WriteFile)
{
    FileObj *f = file_arg(ARG(0));
    size_t put = 0;
    if (ARG(3)) MEM32(ARG(3)) = 0;
    if (!f) RET(5, 0);
    if (!f->writable) { set_last_error(ERROR_ACCESS_DENIED); RET(5, 0); }
    if (f->console) { console_write((const char *)ARGP(1), ARG(2)); put = ARG(2); }
    else if (ARG(2)) put = SDL_WriteIO(f->io, ARGP(1), ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = (uint32_t)put;
    if (put != ARG(2)) { set_last_error(ERROR_ACCESS_DENIED); RET(5, 0); }
    RET(5, 1);
}

W32(SetFilePointer)
{
    FileObj *f = file_arg(ARG(0));
    int64_t off = (int32_t)ARG(1), pos;
    if (!f || !f->io) RET(4, 0xFFFFFFFFu);
    if (ARG(2)) off = (int64_t)(((uint64_t)MEM32(ARG(2)) << 32) | ARG(1));
    pos = SDL_SeekIO(f->io, off, ARG(3) == 0 ? SDL_IO_SEEK_SET : ARG(3) == 1 ? SDL_IO_SEEK_CUR : SDL_IO_SEEK_END);
    if (pos < 0) { set_last_error(ERROR_INVALID_PARAMETER); RET(4, 0xFFFFFFFFu); }
    if (ARG(2)) MEM32(ARG(2)) = (uint32_t)((uint64_t)pos >> 32);
    set_last_error(0);
    RET(4, (uint32_t)pos);
}

W32(GetFileSize)
{
    FileObj *f = file_arg(ARG(0));
    int64_t n;
    if (!f) RET(2, 0xFFFFFFFFu);
    n = f->io ? SDL_GetIOSize(f->io) : 0;
    if (n < 0) n = 0;
    if (ARG(1)) MEM32(ARG(1)) = (uint32_t)((uint64_t)n >> 32);
    set_last_error(0);
    RET(2, (uint32_t)n);
}

W32(GetFileType)
{
    int t = handle_type(ARG(0));
    FileObj *f = (FileObj *)handle_get(ARG(0), H_FILE);
    if (t != H_FILE) { set_last_error(ERROR_INVALID_HANDLE); RET(1, 0); }
    RET(1, f->console ? 2u : 1u);                    /* FILE_TYPE_CHAR / DISK */
}

W32(FlushFileBuffers)
{
    FileObj *f = file_arg(ARG(0));
    if (f && f->io) SDL_FlushIO(f->io);
    RET(1, f != NULL);
}

/* SDL streams cannot truncate: shrink by rewriting the kept part. */
W32(SetEndOfFile)
{
    FileObj *f = file_arg(ARG(0));
    int64_t pos, size;
    void *keep;
    if (!f || !f->io || !f->writable) RET(1, 0);
    pos = SDL_TellIO(f->io);
    size = SDL_GetIOSize(f->io);
    if (pos >= size) {
        if (pos > size) { SDL_SeekIO(f->io, pos - 1, SDL_IO_SEEK_SET); SDL_WriteIO(f->io, "", 1); }
        RET(1, 1);
    }
    keep = SDL_malloc((size_t)pos + 1);
    SDL_SeekIO(f->io, 0, SDL_IO_SEEK_SET);
    SDL_ReadIO(f->io, keep, (size_t)pos);
    SDL_CloseIO(f->io);
    f->io = SDL_IOFromFile(f->host, "w+b");
    if (f->io) {
        SDL_WriteIO(f->io, keep, (size_t)pos);
        SDL_CloseIO(f->io);
        f->io = SDL_IOFromFile(f->host, "r+b");
    }
    SDL_free(keep);
    if (!f->io) port_fatal("[FILE] lost %s while truncating it\n", f->host);
    SDL_SeekIO(f->io, pos, SDL_IO_SEEK_SET);
    RET(1, 1);
}

W32(GetFileTime)
{
    FileObj *f = file_arg(ARG(0));
    SDL_PathInfo info;
    if (!f || f->console || !SDL_GetPathInfo(f->host, &info)) RET(4, 0);
    put_ft(ARG(1), sdl_to_ft(info.create_time));
    put_ft(ARG(2), sdl_to_ft(info.access_time));
    put_ft(ARG(3), sdl_to_ft(info.modify_time));
    RET(4, 1);
}

W32(SetFileTime) { RET(4, 1); }
W32(LockFile) { RET(5, 1); }
W32(UnlockFile) { RET(5, 1); }

/* ---- closing ---- */

W32(CloseHandle)
{
    uint32_t h = ARG(0);
    void *obj;
    if (h == 0xFFFFFFFFu || h == 0xFFFFFFFEu) RET(1, 1);
    switch (handle_type(h)) {
    case H_FILE: {
        FileObj *f = (FileObj *)handle_get(h, H_FILE);
        int i;
        for (i = 0; i < 3; i++) if (g_std[i] == h) RET(1, 1);
        if (f->io) SDL_CloseIO(f->io);
        SDL_free(f);
        break;
    }
    case H_FIND: {
        FindObj *fo = (FindObj *)handle_get(h, H_FIND);
        SDL_free(fo->e);
        SDL_free(fo);
        break;
    }
    case H_MAPPING:
        SDL_free(handle_get(h, H_MAPPING));
        break;
    case H_FREE:
        set_last_error(ERROR_INVALID_HANDLE);
        RET(1, 0);
    default:
        obj = NULL;
        if (!handle_close_other(h)) {
            port_log("[W32] CloseHandle of a handle type %d we cannot close\n", handle_type(h));
            (void)obj;
        }
        RET(1, 1);
    }
    handle_free(h);
    RET(1, 1);
}

/* ---- directories and names ---- */

static void fill_find_data(uint32_t va, const PathEntry *e)
{
    memset(G2H(va), 0, 320);
    MEM32(va) = e->is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    if (e->ctime) put_ft(va + 4, sdl_to_ft(e->ctime));
    if (e->mtime) { put_ft(va + 0x0C, sdl_to_ft(e->mtime)); put_ft(va + 0x14, sdl_to_ft(e->mtime)); }
    MEM32(va + 0x1C) = (uint32_t)(e->size >> 32);
    MEM32(va + 0x20) = (uint32_t)e->size;
    snprintf((char *)G2H(va + 0x2C), 260, "%s", e->name);
}

W32(FindFirstFileA)
{
    char gabs[GPATH_MAX], dir[GPATH_MAX], host[GPATH_MAX * 2], *slash;
    const char *pattern;
    FindObj *fo;
    if (!guest_path(ARG(0), gabs)) RET(2, INVALID_HANDLE);
    snprintf(dir, sizeof(dir), "%s", gabs);
    slash = strrchr(dir, '\\');
    if (!slash || !slash[1]) { set_last_error(ERROR_FILE_NOT_FOUND); RET(2, INVALID_HANDLE); }
    pattern = gabs + (slash - dir) + 1;
    if (slash == dir + 2) slash[1] = 0; else *slash = 0;
    if (path_lookup(dir, host, sizeof(host)) != PATH_DIR) {
        set_last_error(ERROR_PATH_NOT_FOUND);
        RET(2, INVALID_HANDLE);
    }
    fo = (FindObj *)SDL_calloc(1, sizeof(*fo));
    fo->n = path_list(dir, pattern, &fo->e);
    if (w32_trace) port_log("[FILE] find %s: %d entries\n", gabs, fo->n);
    if (!fo->n) {
        SDL_free(fo->e);
        SDL_free(fo);
        set_last_error(ERROR_FILE_NOT_FOUND);
        RET(2, INVALID_HANDLE);
    }
    fill_find_data(ARG(1), &fo->e[0]);
    fo->i = 1;
    RET(2, handle_new(H_FIND, fo));
}

W32(FindNextFileA)
{
    FindObj *fo = (FindObj *)handle_get(ARG(0), H_FIND);
    if (!fo) { set_last_error(ERROR_INVALID_HANDLE); RET(2, 0); }
    if (fo->i >= fo->n) { set_last_error(ERROR_NO_MORE_FILES); RET(2, 0); }
    fill_find_data(ARG(1), &fo->e[fo->i++]);
    RET(2, 1);
}

W32(FindClose)
{
    FindObj *fo = (FindObj *)handle_get(ARG(0), H_FIND);
    if (!fo) { set_last_error(ERROR_INVALID_HANDLE); RET(1, 0); }
    SDL_free(fo->e);
    SDL_free(fo);
    handle_free(ARG(0));
    RET(1, 1);
}

W32(GetFileAttributesA)
{
    char gabs[GPATH_MAX], host[GPATH_MAX * 2];
    int t;
    if (!guest_path(ARG(0), gabs)) RET(1, 0xFFFFFFFFu);
    t = path_lookup(gabs, host, sizeof(host));
    if (!t) {
        set_last_error(path_parent_exists(gabs) ? ERROR_FILE_NOT_FOUND : ERROR_PATH_NOT_FOUND);
        RET(1, 0xFFFFFFFFu);
    }
    RET(1, t == PATH_DIR ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE);
}

W32(SetFileAttributesA)
{
    char gabs[GPATH_MAX], host[GPATH_MAX * 2];
    if (!guest_path(ARG(0), gabs)) RET(2, 0);
    if (!path_lookup(gabs, host, sizeof(host))) { set_last_error(ERROR_FILE_NOT_FOUND); RET(2, 0); }
    RET(2, 1);
}

W32(DeleteFileA)
{
    char gabs[GPATH_MAX];
    int r;
    if (!guest_path(ARG(0), gabs)) RET(1, 0);
    r = path_remove(gabs);
    if (r > 0) RET(1, 1);
    set_last_error(r < 0 ? ERROR_ACCESS_DENIED : path_parent_exists(gabs) ? ERROR_FILE_NOT_FOUND
                                                                          : ERROR_PATH_NOT_FOUND);
    RET(1, 0);
}

static int move_or_copy(uint32_t src_va, uint32_t dst_va, int replace, int copy)
{
    char gsrc[GPATH_MAX], gdst[GPATH_MAX], hsrc[GPATH_MAX * 2], hdst[GPATH_MAX * 2], hover[GPATH_MAX * 2];
    if (!guest_path(src_va, gsrc) || !guest_path(dst_va, gdst)) return 0;
    if (path_lookup(gsrc, hsrc, sizeof(hsrc)) != PATH_FILE) { set_last_error(ERROR_FILE_NOT_FOUND); return 0; }
    if (path_lookup(gdst, hdst, sizeof(hdst)) != PATH_NONE && !replace) {
        set_last_error(copy ? ERROR_FILE_EXISTS : ERROR_ALREADY_EXISTS);
        return 0;
    }
    if (!path_parent_exists(gdst)) { set_last_error(ERROR_PATH_NOT_FOUND); return 0; }
    path_make_overlay_parent(gdst);
    path_overlay(gdst, hdst, sizeof(hdst));
    path_overlay(gsrc, hover, sizeof(hover));
    if (!copy && !strcmp(hsrc, hover)) {
        SDL_RemovePath(hdst);
        if (SDL_RenamePath(hsrc, hdst)) {
            /* A game file of the same name must not show through. */
            if (path_in_game(gsrc, hsrc, sizeof(hsrc)) == PATH_FILE) path_whiteout(gsrc);
            return 1;
        }
    } else {
        if (SDL_CopyFile(hsrc, hdst)) {
            if (!copy) path_whiteout(gsrc);     /* moved out of the game folder */
            return 1;
        }
    }
    port_log("[FILE] %s %s -> %s failed: %s\n", copy ? "copy" : "move", gsrc, gdst, SDL_GetError());
    set_last_error(ERROR_ACCESS_DENIED);
    return 0;
}

W32(MoveFileA) { RET(2, move_or_copy(ARG(0), ARG(1), 0, 0)); }
W32(MoveFileExA) { RET(3, move_or_copy(ARG(0), ARG(1), (ARG(2) & 1) != 0, 0)); }
W32(CopyFileA) { RET(3, move_or_copy(ARG(0), ARG(1), !ARG(2), 1)); }

W32(CreateDirectoryA)
{
    char gabs[GPATH_MAX], host[GPATH_MAX * 2];
    if (!guest_path(ARG(0), gabs)) RET(2, 0);
    if (path_lookup(gabs, host, sizeof(host))) { set_last_error(ERROR_ALREADY_EXISTS); RET(2, 0); }
    if (!path_parent_exists(gabs)) { set_last_error(ERROR_PATH_NOT_FOUND); RET(2, 0); }
    path_overlay(gabs, host, sizeof(host));
    if (!SDL_CreateDirectory(host)) { set_last_error(ERROR_ACCESS_DENIED); RET(2, 0); }
    RET(2, 1);
}

static uint32_t put_string(const char *s, uint32_t buf, uint32_t n)
{
    uint32_t len = (uint32_t)strlen(s);
    if (!buf || n <= len) return len + 1;
    memcpy(G2H(buf), s, len + 1);
    return len;
}

W32(GetCurrentDirectoryA) { RET(2, put_string(g_cur_dir, ARG(1), ARG(0))); }

W32(SetCurrentDirectoryA)
{
    char gabs[GPATH_MAX], host[GPATH_MAX * 2];
    if (!guest_path(ARG(0), gabs)) RET(1, 0);
    if (path_lookup(gabs, host, sizeof(host)) != PATH_DIR) { set_last_error(ERROR_PATH_NOT_FOUND); RET(1, 0); }
    snprintf(g_cur_dir, sizeof(g_cur_dir), "%s", gabs);
    RET(1, 1);
}

W32(GetFullPathNameA)
{
    char gabs[GPATH_MAX];
    uint32_t r;
    if (!guest_path(ARG(0), gabs)) RET(4, 0);
    r = put_string(gabs, ARG(2), ARG(1));
    if (ARG(3) && r <= ARG(1)) {
        char *slash = strrchr(gabs, '\\');
        MEM32(ARG(3)) = slash && slash[1] ? ARG(2) + (uint32_t)(slash + 1 - gabs) : 0;
    }
    RET(4, r);
}

W32(GetWindowsDirectoryA) { RET(2, put_string("C:\\Windows", ARG(0), ARG(1))); }

static int is_drive_c(uint32_t root)
{
    return !root || (GSTR(root)[0] | 32) == 'c';
}

W32(GetDriveTypeA) { RET(1, is_drive_c(ARG(0)) ? 3u : 1u); }      /* FIXED / NO_ROOT_DIR */
W32(GetLogicalDrives) { RET(0, 1u << 2); }

W32(GetDiskFreeSpaceA)
{
    if (!is_drive_c(ARG(0))) { set_last_error(ERROR_PATH_NOT_FOUND); RET(5, 0); }
    if (ARG(1)) MEM32(ARG(1)) = 8;
    if (ARG(2)) MEM32(ARG(2)) = 512;
    if (ARG(3)) MEM32(ARG(3)) = 4000000;        /* about 16 GB free */
    if (ARG(4)) MEM32(ARG(4)) = 16000000;
    RET(5, 1);
}

W32(GetVolumeInformationA)
{
    if (!is_drive_c(ARG(0))) { set_last_error(ERROR_PATH_NOT_FOUND); RET(8, 0); }
    if (ARG(1) && ARG(2)) put_string("", ARG(1), ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = 0x57410001u;
    if (ARG(4)) MEM32(ARG(4)) = 255;
    if (ARG(5)) MEM32(ARG(5)) = 0x00000006u;    /* case preserved + unicode names */
    if (ARG(6) && ARG(7)) put_string("NTFS", ARG(6), ARG(7));
    RET(8, 1);
}

/* ---- file mappings: a view is a copy of the file in guest memory ---- */

W32(CreateFileMappingA)
{
    MapObj *m = (MapObj *)SDL_calloc(1, sizeof(*m));
    FileObj *f = (FileObj *)handle_get(ARG(0), H_FILE);
    m->file = ARG(0);
    m->protect = ARG(2);
    m->size = ((uint64_t)ARG(3) << 32) | ARG(4);
    if (ARG(0) != INVALID_HANDLE) {
        if (!f || !f->io) { SDL_free(m); set_last_error(ERROR_INVALID_HANDLE); RET(6, 0); }
        if (!m->size) m->size = (uint64_t)SDL_GetIOSize(f->io);
    }
    if (ARG(5)) port_log("[FILE] named mapping %s is private here\n", ARGS(5));
    set_last_error(0);
    RET(6, handle_new(H_MAPPING, m));
}

W32(MapViewOfFile)
{
    MapObj *m = (MapObj *)handle_get(ARG(0), H_MAPPING);
    uint64_t off = ((uint64_t)ARG(2) << 32) | ARG(3);
    uint32_t size = ARG(4), va;
    FileObj *f;
    int i;
    if (!m) { set_last_error(ERROR_INVALID_HANDLE); RET(5, 0); }
    if (!size) size = (uint32_t)(m->size - off);
    va = guest_vm_alloc(0, size ? size : 1, GMEM_RESERVE | GMEM_COMMIT);
    if (!va) { set_last_error(ERROR_NOT_ENOUGH_MEMORY); RET(5, 0); }
    f = m->file != INVALID_HANDLE ? (FileObj *)handle_get(m->file, H_FILE) : NULL;
    if (f && f->io) {
        int64_t keep = SDL_TellIO(f->io);
        SDL_SeekIO(f->io, (int64_t)off, SDL_IO_SEEK_SET);
        SDL_ReadIO(f->io, G2H(va), size);
        SDL_SeekIO(f->io, keep, SDL_IO_SEEK_SET);
    }
    for (i = 0; i < VIEW_MAX; i++)
        if (!g_views[i].va) {
            g_views[i].va = va;
            g_views[i].size = size;
            g_views[i].f = f;
            g_views[i].off = off;
            g_views[i].write_back = f && (ARG(1) & 2u) && f->writable;   /* FILE_MAP_WRITE */
            break;
        }
    RET(5, va);
}

W32(UnmapViewOfFile)
{
    int i;
    for (i = 0; i < VIEW_MAX; i++)
        if (g_views[i].va == ARG(0)) {
            if (g_views[i].write_back && g_views[i].f->io) {
                int64_t keep = SDL_TellIO(g_views[i].f->io);
                SDL_SeekIO(g_views[i].f->io, (int64_t)g_views[i].off, SDL_IO_SEEK_SET);
                SDL_WriteIO(g_views[i].f->io, G2H(g_views[i].va), g_views[i].size);
                SDL_SeekIO(g_views[i].f->io, keep, SDL_IO_SEEK_SET);
            }
            guest_vm_free(g_views[i].va);
            g_views[i].va = 0;
            RET(1, 1);
        }
    set_last_error(ERROR_INVALID_PARAMETER);
    RET(1, 0);
}

/* ---- profiles ---- */

/* Copies value (or the default) into the guest buffer as GetProfileString does. */
static uint32_t profile_out(const char *value, uint32_t buf, uint32_t size)
{
    uint32_t len = (uint32_t)strlen(value);
    if (!buf || !size) return 0;
    if (len >= size) len = size - 1;
    memcpy(G2H(buf), value, len);
    MEM8(buf + len) = 0;
    return len;
}

static void default_trimmed(uint32_t va, char *out, size_t n)
{
    size_t L;
    snprintf(out, n, "%s", va ? GSTR(va) : "");
    L = strlen(out);
    while (L && out[L - 1] == ' ') out[--L] = 0;
}

W32(GetProfileStringA)
{
    char value[4096];
    if (!ARG(0) || !ARG(1)) {
        port_log("[INI] win.ini enumeration (%s) is not supported yet\n", ARG(0) ? ARGS(0) : "sections");
        if (ARG(3) && ARG(4) >= 2) { MEM8(ARG(3)) = 0; MEM8(ARG(3) + 1) = 0; }
        RET(5, 0);
    }
    if (!ini_get(ARGS(0), ARGS(1), value, sizeof(value))) default_trimmed(ARG(2), value, sizeof(value));
    RET(5, profile_out(value, ARG(3), ARG(4)));
}

W32(GetProfileIntA)
{
    char value[256];
    if (!ini_get(ARGS(0), ARGS(1), value, sizeof(value))) RET(3, ARG(2));
    RET(3, (uint32_t)strtol(value, NULL, 10));
}

W32(WriteProfileStringA)
{
    if (!ARG(0)) RET(3, 1);
    if (!ARG(1)) { ini_delete_section(ARGS(0)); RET(3, 1); }
    ini_set(ARGS(0), ARGS(1), ARG(2) ? ARGS(2) : NULL);
    RET(3, 1);
}

/* lpString: "key=value\0key=value\0\0" replaces the section. */
W32(WriteProfileSectionA)
{
    uint32_t p = ARG(1);
    ini_delete_section(ARGS(0));
    while (p && MEM8(p)) {
        char line[1024], *eq;
        snprintf(line, sizeof(line), "%s", GSTR(p));
        p += (uint32_t)strlen(GSTR(p)) + 1;
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        ini_set(ARGS(0), line, eq + 1);
    }
    RET(2, 1);
}

/* Private .ini files: read whole on every call (rare), written to the overlay. */
static int private_ini_path(uint32_t file_va, char *gabs)
{
    char name[GPATH_MAX];
    const char *f = file_va ? GSTR(file_va) : "win.ini";
    if (!strchr(f, '\\') && !strchr(f, '/')) snprintf(name, sizeof(name), "C:\\Windows\\%s", f);
    else snprintf(name, sizeof(name), "%s", f);
    return path_guest_abs(name, gabs, GPATH_MAX);
}

static char *read_host_text(const char *gabs)
{
    char host[GPATH_MAX * 2];
    size_t n;
    if (path_lookup(gabs, host, sizeof(host)) != PATH_FILE) return NULL;
    return (char *)SDL_LoadFile(host, &n);
}

static int private_get(const char *text, const char *sec, const char *key, char *out, size_t n)
{
    const char *p = text;
    int in = 0;
    size_t sl = strlen(sec), kl = strlen(key);
    while (p && *p) {
        const char *e = strpbrk(p, "\r\n"), *t = p;
        size_t L = e ? (size_t)(e - p) : strlen(p);
        while ((*t == ' ' || *t == '\t') && t < p + L) t++;
        if (*t == '[') in = !SDL_strncasecmp(t + 1, sec, sl) && t[1 + sl] == ']';
        else if (in && (size_t)(t - p) + kl <= L && !SDL_strncasecmp(t, key, kl)) {
            /* Like Windows: blanks around the key and the value are trimmed
             * (WA's mission .wam files indent keys with tabs). */
            const char *v = t + kl;
            size_t vl;
            while (v < p + L && (*v == ' ' || *v == '\t')) v++;
            if (v < p + L && *v == '=') {
                v++;
                while (v < p + L && (*v == ' ' || *v == '\t')) v++;
                vl = L - (size_t)(v - p);
                while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
                if (vl >= n) vl = n - 1;
                memcpy(out, v, vl);
                out[vl] = 0;
                return 1;
            }
        }
        if (!e) break;
        p = e + 1;
        if (*e == '\r' && *p == '\n') p++;
    }
    return 0;
}

W32(GetPrivateProfileStringA)
{
    char gabs[GPATH_MAX], value[4096], *text;
    int found = 0;
    if (!ARG(0) || !ARG(1)) {
        port_log("[INI] private profile enumeration is not supported yet\n");
        if (ARG(3) && ARG(4) >= 2) { MEM8(ARG(3)) = 0; MEM8(ARG(3) + 1) = 0; }
        RET(6, 0);
    }
    if (private_ini_path(ARG(5), gabs) && (text = read_host_text(gabs))) {
        found = private_get(text, ARGS(0), ARGS(1), value, sizeof(value));
        SDL_free(text);
    }
    if (!found) default_trimmed(ARG(2), value, sizeof(value));
    RET(6, profile_out(value, ARG(3), ARG(4)));
}

W32(GetPrivateProfileIntA)
{
    char gabs[GPATH_MAX], value[256], *text;
    int found = 0;
    if (private_ini_path(ARG(3), gabs) && (text = read_host_text(gabs))) {
        found = private_get(text, ARGS(0), ARGS(1), value, sizeof(value));
        SDL_free(text);
    }
    RET(4, found ? (uint32_t)strtol(value, NULL, 10) : ARG(2));
}

W32(WritePrivateProfileStringA)
{
    char gabs[GPATH_MAX];
    if (!private_ini_path(ARG(3), gabs)) RET(4, 0);
    port_log("[INI] WritePrivateProfileString [%s] %s in %s ignored for now\n",
             ARG(0) ? ARGS(0) : "-", ARG(1) ? ARGS(1) : "-", gabs);
    RET(4, 1);
}

const W32Export w32_kernel32_exports_file[] = {
    X(CreateFileA, 7), X(CreateFileW, 7), X(OpenFile, 3),
    X(GetStdHandle, 1), X(SetStdHandle, 2), X(GetConsoleMode, 2), X(GetConsoleCP, 0),
    X(GetConsoleOutputCP, 0), X(SetConsoleCP, 1), X(SetConsoleOutputCP, 1), X(AllocConsole, 0),
    X(FreeConsole, 0), X(SetHandleCount, 1), X(WriteConsoleA, 5), X(WriteConsoleW, 5),
    X(ReadFile, 5), X(WriteFile, 5), X(SetFilePointer, 4), X(GetFileSize, 2), X(GetFileType, 1),
    X(FlushFileBuffers, 1), X(SetEndOfFile, 1), X(GetFileTime, 4), X(SetFileTime, 4),
    X(LockFile, 5), X(UnlockFile, 5), X(CloseHandle, 1),
    X(FindFirstFileA, 2), X(FindNextFileA, 2), X(FindClose, 1),
    X(GetFileAttributesA, 1), X(SetFileAttributesA, 2), X(DeleteFileA, 1),
    X(MoveFileA, 2), X(MoveFileExA, 3), X(CopyFileA, 3), X(CreateDirectoryA, 2),
    X(GetCurrentDirectoryA, 2), X(SetCurrentDirectoryA, 1), X(GetFullPathNameA, 4),
    X(GetWindowsDirectoryA, 2), X(GetDriveTypeA, 1), X(GetLogicalDrives, 0),
    X(GetDiskFreeSpaceA, 5), X(GetVolumeInformationA, 8),
    X(CreateFileMappingA, 6), X(MapViewOfFile, 5), X(UnmapViewOfFile, 1),
    X(GetProfileStringA, 5), X(GetProfileIntA, 3), X(WriteProfileStringA, 3),
    X(WriteProfileSectionA, 2), X(GetPrivateProfileStringA, 6), X(GetPrivateProfileIntA, 4),
    X(WritePrivateProfileStringA, 4),
    XEND
};

/* For other modules (LEADTOOLS) that take a file handle the game opened. */
SDL_IOStream *w32_file_io(uint32_t h, const char **host)
{
    FileObj *f = (FileObj *)handle_get(h, H_FILE);
    if (host) *host = f ? f->host : NULL;
    return f ? f->io : NULL;
}
