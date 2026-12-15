#include "platform/file.h"

#include "core/array.h"
#include "core/str.h"
#include "platform/win32_internal.h"

Status win32_wide_path(Arena *a, Str path, wchar_t **out) {
    wchar_t *wide;
    int n;
    *out = NULL;
    // 32767 is the longest path the API accepts in any form.
    if (path.len <= 0 || path.len >= 32768) return CX_ERR_INVALID_ARG;
    wide = ARENA_ARRAY(a, wchar_t, path.len + 1); // UTF-16 never needs more units than UTF-8 bytes
    if (!wide) return CX_ERR_OOM;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)path.ptr, (int)path.len,
                            wide, (int)path.len);
    if (n <= 0) return CX_ERR_INVALID_ARG;
    wide[n] = 0;
    *out = wide;
    return CX_OK;
}

Status win32_utf8(Arena *a, const wchar_t *wide, isize len, Str *out) {
    u8 *buf;
    int need;
    *out = (Str){0};
    if (len == 0) return CX_OK;
    if (len < 0 || len > INT32_MAX) return CX_ERR_INVALID_ARG;
    need = WideCharToMultiByte(CP_UTF8, 0, wide, (int)len, NULL, 0, NULL, NULL);
    if (need <= 0) return CX_ERR_IO;
    buf = ARENA_ARRAY(a, u8, need);
    if (!buf) return CX_ERR_OOM;
    if (WideCharToMultiByte(CP_UTF8, 0, wide, (int)len, (char *)buf, need, NULL, NULL) != need) {
        return CX_ERR_IO;
    }
    *out = (Str){buf, need};
    return CX_OK;
}

Status win32_status(DWORD error) {
    switch (error) {
    case ERROR_SUCCESS: return CX_OK;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH: return CX_ERR_NOT_FOUND;
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_FILENAME_EXCED_RANGE: return CX_ERR_BAD_NAME;
    case ERROR_ACCESS_DENIED:
    case ERROR_WRITE_PROTECT:
    case ERROR_PRIVILEGE_NOT_HELD: return CX_ERR_ACCESS;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: return CX_ERR_BUSY;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return CX_ERR_EXISTS;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return CX_ERR_OOM;
    default: return CX_ERR_IO;
    }
}

// Records a failed file operation: "cannot <verb> '<path>': <reason>".
static Status fail(Err *err, DWORD error, const char *verb, Str path) {
    Status st = win32_status(error);
    if (st == CX_OK) st = CX_ERR_IO;
    return ERR(err, st, "cannot %s '%.*s': %s", verb, (int)path.len, (const char *)path.ptr,
               status_name(st));
}

Status file_open(Arena *scratch, Str path, FileMode mode, File *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    HANDLE h;
    DWORD error;
    Status st;

    *out = (File){0};
    st = win32_wide_path(scratch, path, &wide);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot open '%.*s': the path is not usable", (int)path.len,
                   (const char *)path.ptr);
    }
    if (mode == FILE_READ) {
        // Share generously: reading a file should not stop other programs
        // from writing, renaming or deleting it.
        h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    } else if (mode == FILE_APPEND) {
        // With the right to append and not to write, every write goes at
        // the end, as O_APPEND does.
        h = CreateFileW(wide, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    } else {
        // FILE_CREATE is not named here: <windows.h> defines a macro of
        // that name (an NtCreateFile disposition), and it would be that.
        h = CreateFileW(wide, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        mode == FILE_CREATE_NEW ? CREATE_NEW : CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    }
    error = GetLastError();
    arena_rewind(mark);
    if (h == INVALID_HANDLE_VALUE) return fail(err, error, mode == FILE_READ ? "open" : "create", path);
    out->handle = (i64)(intptr_t)h;
    out->open = true;
    return CX_OK;
}

void file_close(File *f) {
    if (!f->open) return;
    CloseHandle((HANDLE)(intptr_t)f->handle);
    *f = (File){0};
}

void file_stdin(File *out) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    *out = (File){(i64)(intptr_t)in, true};
}

Status file_read(File *f, u8 *buf, isize cap, isize *out_len) {
    DWORD want = cap > 0x40000000 ? 0x40000000U : (DWORD)cap;
    DWORD got = 0;
    *out_len = 0;
    ASSERT(f->open && cap >= 0);
    if (!ReadFile((HANDLE)(intptr_t)f->handle, buf, want, &got, NULL)) {
        DWORD error = GetLastError();
        // The writing end of a pipe closing is its end of file.
        if (error == ERROR_BROKEN_PIPE) return CX_OK;
        return win32_status(error);
    }
    *out_len = (isize)got;
    return CX_OK;
}

Status file_write(File *f, Str bytes) {
    ASSERT(f->open && bytes.len >= 0);
    while (bytes.len > 0) {
        DWORD chunk = bytes.len > 0x40000000 ? 0x40000000U : (DWORD)bytes.len;
        DWORD written = 0;
        if (!WriteFile((HANDLE)(intptr_t)f->handle, bytes.ptr, chunk, &written, NULL)) {
            return win32_status(GetLastError());
        }
        if (written == 0) return CX_ERR_IO;
        bytes.ptr += written;
        bytes.len -= (isize)written;
    }
    return CX_OK;
}

Status file_seek(File *f, i64 offset) {
    LARGE_INTEGER to;
    ASSERT(f->open && offset >= 0);
    to.QuadPart = offset;
    if (!SetFilePointerEx((HANDLE)(intptr_t)f->handle, to, NULL, FILE_BEGIN)) {
        return win32_status(GetLastError());
    }
    return CX_OK;
}

Status file_flush(File *f) {
    ASSERT(f->open);
    return FlushFileBuffers((HANDLE)(intptr_t)f->handle) ? CX_OK : win32_status(GetLastError());
}

// MOVEFILE_WRITE_THROUGH returns only once the move is on the disk, the
// directory's part of it included: unlike POSIX, there is no directory to
// sync afterwards.
Status file_replace(Arena *scratch, Str from, Str to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide_from = NULL, *wide_to = NULL;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, from, &wide_from);
    if (st == CX_OK) st = win32_wide_path(scratch, to, &wide_to);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot replace '%.*s': a path is not usable", (int)to.len,
                   (const char *)to.ptr);
    }
    if (!MoveFileExW(wide_from, wide_to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = GetLastError();
    }
    if (error == ERROR_ACCESS_DENIED) {
        // Windows will not replace a file marked read-only; the caller has
        // already decided that this one is to be. Take the mark off for the
        // move, and put it back if the move fails.
        DWORD attr = GetFileAttributesW(wide_to);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY) &&
            !(attr & FILE_ATTRIBUTE_DIRECTORY) &&
            SetFileAttributesW(wide_to, attr & ~(DWORD)FILE_ATTRIBUTE_READONLY)) {
            if (MoveFileExW(wide_from, wide_to,
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                error = ERROR_SUCCESS;
            } else {
                error = GetLastError();
                if (!SetFileAttributesW(wide_to, attr)) error = GetLastError();
            }
        }
    }
    arena_rewind(mark);
    if (error != ERROR_SUCCESS) return fail(err, error, "replace", to);
    return CX_OK;
}

Status file_rename(Arena *scratch, Str from, Str to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide_from = NULL, *wide_to = NULL;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, from, &wide_from);
    if (st == CX_OK) st = win32_wide_path(scratch, to, &wide_to);
    if (st == CX_OK && !MoveFileExW(wide_from, wide_to, MOVEFILE_WRITE_THROUGH)) {
        error = GetLastError();
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        return ERR(err, st, "cannot rename '%.*s': a path is not usable", (int)from.len,
                   (const char *)from.ptr);
    }
    return error != ERROR_SUCCESS ? fail(err, error, "rename", from) : CX_OK;
}

// Windows has no permission bits. What a file carries of the kind, besides
// its access-control list, are the attributes read-only, hidden, system and
// not-content-indexed, and those are what is copied. The access-control list
// and the owner are not: the new file has those that the directory gives new
// files, which is what a file usually has anyway. A file given a list of its
// own loses it on saving, where on POSIX its mode and owner are kept.
Status file_copy_permissions(Arena *scratch, Str from, File *to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    FILE_BASIC_INFO info = {0};
    DWORD attr = INVALID_FILE_ATTRIBUTES, error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, from, &wide);
    ASSERT(to->open);
    if (st == CX_OK) {
        attr = GetFileAttributesW(wide);
        if (attr == INVALID_FILE_ATTRIBUTES) error = GetLastError();
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        return ERR(err, st, "cannot copy the permissions of '%.*s': the path is not usable",
                   (int)from.len, (const char *)from.ptr);
    }
    if (error != ERROR_SUCCESS) return fail(err, error, "copy the permissions of", from);
    // Zero leaves the attributes, and the times, as they are.
    info.FileAttributes = attr & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN |
                                  FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
    if (info.FileAttributes != 0 &&
        !SetFileInformationByHandle((HANDLE)(intptr_t)to->handle, FileBasicInfo, &info,
                                    sizeof info)) {
        return fail(err, GetLastError(), "copy the permissions of", from);
    }
    return CX_OK;
}

Status file_stat(Arena *scratch, Str path, FileStat *out) {
    // FILETIME counts 100 ns steps from 1601; this many of them to 1970.
    enum { FILETIME_STEP_NS = 100 };
    const i64 filetime_1970 = 116444736000000000;
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    WIN32_FILE_ATTRIBUTE_DATA data = {0};
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, path, &wide);
    *out = (FileStat){0};
    if (st == CX_OK && !GetFileAttributesExW(wide, GetFileExInfoStandard, &data)) {
        error = GetLastError();
    }
    if (error == ERROR_SUCCESS && (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        // Those were the link's own: the file it leads to is asked through a
        // handle, as POSIX stat() does.
        BY_HANDLE_FILE_INFORMATION info = {0};
        HANDLE h = CreateFileW(wide, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            error = GetLastError();
        } else {
            if (!GetFileInformationByHandle(h, &info)) error = GetLastError();
            CloseHandle(h);
            data.dwFileAttributes = info.dwFileAttributes;
            data.ftLastWriteTime = info.ftLastWriteTime;
            data.nFileSizeHigh = info.nFileSizeHigh;
            data.nFileSizeLow = info.nFileSizeLow;
        }
    }
    arena_rewind(mark);
    if (st != CX_OK) return st;
    if (error != ERROR_SUCCESS) return win32_status(error);
    out->size = (i64)(((u64)data.nFileSizeHigh << 32) | data.nFileSizeLow);
    out->writable = !(data.dwFileAttributes & FILE_ATTRIBUTE_READONLY);
    out->is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out->mtime_ns = ((i64)(((u64)data.ftLastWriteTime.dwHighDateTime << 32) |
                           data.ftLastWriteTime.dwLowDateTime) -
                     filetime_1970) *
                    FILETIME_STEP_NS;
    return CX_OK;
}

Status file_remove(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, path, &wide);
    if (st == CX_OK && !DeleteFileW(wide)) error = GetLastError();
    // Windows will not delete a file marked read-only; elsewhere that
    // mark is no bar to removing a file from a directory one may write
    // to. Do as elsewhere: take the mark off and try once more.
    if (st == CX_OK && error == ERROR_ACCESS_DENIED) {
        DWORD attr = GetFileAttributesW(wide);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY) &&
            !(attr & FILE_ATTRIBUTE_DIRECTORY) &&
            SetFileAttributesW(wide, attr & ~(DWORD)FILE_ATTRIBUTE_READONLY)) {
            error = DeleteFileW(wide) ? ERROR_SUCCESS : GetLastError();
        }
    }
    arena_rewind(mark);
    return st != CX_OK ? st : win32_status(error);
}

// Opened with nothing shared, the file cannot be opened by another taker
// while this handle lives, and the system closes the handle when the process
// ends. The right to delete is asked for so that file_lock_release can remove
// the file through the handle.
Status file_lock_take(Arena *scratch, Str path, File *out, bool *out_left, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    HANDLE h;
    DWORD error;
    Status st;

    *out = (File){0};
    *out_left = false;
    st = win32_wide_path(scratch, path, &wide);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot lock '%.*s': the path is not usable", (int)path.len,
                   (const char *)path.ptr);
    }
    h = CreateFileW(wide, GENERIC_WRITE | DELETE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                    NULL);
    error = GetLastError();
    arena_rewind(mark);
    if (h == INVALID_HANDLE_VALUE) return fail(err, error, "lock", path);
    out->handle = (i64)(intptr_t)h;
    out->open = true;
    *out_left = error == ERROR_ALREADY_EXISTS;
    return CX_OK;
}

// The file is marked to go when its last handle closes, which is this one:
// no taker can come between the removal and the release. A taker that tries
// in that instant is refused with CX_ERR_ACCESS, which is what the system
// says of a file on its way out.
void file_lock_release(Arena *scratch, Str path, File *f) {
    FILE_DISPOSITION_INFO gone = {TRUE};
    (void)scratch;
    (void)path;
    if (!f->open) return;
    // A file that stays is found left by the next taker, as the header says.
    (void)SetFileInformationByHandle((HANDLE)(intptr_t)f->handle, FileDispositionInfo, &gone,
                                     sizeof gone);
    file_close(f);
}

// Whether `path` exists and is a directory (`want_dir`) or something else.
static bool exists_as(Arena *scratch, Str path, bool want_dir) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    bool exists = false;
    if (win32_wide_path(scratch, path, &wide) == CX_OK) {
        DWORD attr = GetFileAttributesW(wide);
        exists = attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY) == !want_dir;
    }
    arena_rewind(mark);
    return exists;
}

bool dir_exists(Arena *scratch, Str path) {
    return exists_as(scratch, path, true);
}

bool file_exists(Arena *scratch, Str path) {
    return exists_as(scratch, path, false);
}

bool file_is_link(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    bool link = false;
    if (win32_wide_path(scratch, path, &wide) == CX_OK) {
        DWORD attr = GetFileAttributesW(wide);
        link = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    }
    arena_rewind(mark);
    return link;
}

Status file_id(Arena *scratch, Str path, FileId *out) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    BY_HANDLE_FILE_INFORMATION info = {0};
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, path, &wide);
    *out = (FileId){0};
    if (st == CX_OK) {
        // No access is asked for: only the file's details are wanted, and
        // this way a file that another program has open can still be asked.
        HANDLE h = CreateFileW(wide, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            error = GetLastError();
        } else {
            if (!GetFileInformationByHandle(h, &info)) error = GetLastError();
            CloseHandle(h);
        }
    }
    arena_rewind(mark);
    if (st != CX_OK) return st;
    if (error != ERROR_SUCCESS) return win32_status(error);
    out->volume = info.dwVolumeSerialNumber;
    out->index = ((u64)info.nFileIndexHigh << 32) | info.nFileIndexLow;
    return CX_OK;
}

Status file_link(Arena *scratch, Str existing, Str link_path) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide_existing, *wide_link = NULL;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, existing, &wide_existing);
    if (st == CX_OK) st = win32_wide_path(scratch, link_path, &wide_link);
    if (st == CX_OK && !CreateHardLinkW(wide_link, wide_existing, NULL)) error = GetLastError();
    arena_rewind(mark);
    return st != CX_OK ? st : win32_status(error);
}

// Older headers lack the flag that lets a user without the privilege make a
// link where developer mode is on (Windows 10 1703 and later).
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

Status file_symlink(Arena *scratch, Str target, Str link_path) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide_target, *wide_link = NULL;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, target, &wide_target);
    if (st == CX_OK) st = win32_wide_path(scratch, link_path, &wide_link);
    if (st == CX_OK && !CreateSymbolicLinkW(wide_link, wide_target,
                                            SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        error = GetLastError();
    }
    arena_rewind(mark);
    return st != CX_OK ? st : win32_status(error);
}

// Windows names the file a link leads to only once it can be opened, so a
// link that leads nowhere is CX_ERR_NOT_FOUND here, where POSIX gives the
// path it would lead to.
Status file_follow_links(Arena *a, Str path, Str *out) {
    wchar_t *wide, *final;
    DWORD attr, len, error = ERROR_SUCCESS;
    HANDLE h;
    Str result = {0};
    *out = (Str){0};
    TRY(win32_wide_path(a, path, &wide));
    attr = GetFileAttributesW(wide);
    if (attr == INVALID_FILE_ATTRIBUTES) return win32_status(GetLastError());
    if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        *out = path;
        return CX_OK;
    }
    h = CreateFileW(wide, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return win32_status(GetLastError());
    len = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    final = len > 0 ? ARENA_ARRAY(a, wchar_t, len) : NULL;
    if (len == 0) {
        error = GetLastError();
    } else if (!final) {
        error = ERROR_NOT_ENOUGH_MEMORY;
    } else {
        DWORD cap = len;
        len = GetFinalPathNameByHandleW(h, final, cap, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (len == 0) error = GetLastError();
        if (len >= cap) error = ERROR_FILE_NOT_FOUND; // renamed meanwhile: gone from where it was
    }
    CloseHandle(h);
    if (error != ERROR_SUCCESS) return win32_status(error);
    // The name comes as "\\?\C:\..." or "\\?\UNC\server\...", which other
    // calls here would not take; it is made "C:\..." or "\\server\...".
    if (len >= 8 && wcsncmp(final, L"\\\\?\\UNC\\", 8) == 0) {
        final += 6;
        len -= 6;
        final[0] = L'\\';
    } else if (len >= 4 && wcsncmp(final, L"\\\\?\\", 4) == 0) {
        final += 4;
        len -= 4;
    }
    TRY(win32_utf8(a, final, (isize)len, &result));
    *out = result;
    return CX_OK;
}

Status dir_read(Arena *a, Str path, DirList *out, Err *err) {
    WIN32_FIND_DATAW data;
    Str pattern = {0};
    wchar_t *wide = NULL;
    HANDLE h;
    Status st;

    *out = (DirList){0};
    st = path.len > 0 ? str_concat(a, path, S("/*"), &pattern) : CX_ERR_INVALID_ARG;
    if (st == CX_OK) st = win32_wide_path(a, pattern, &wide);
    if (st != CX_OK) {
        return ERR(err, st, "cannot list '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   status_name(st));
    }
    // Only the names and attributes are wanted, and many at a time.
    h = FindFirstFileExW(wide, FindExInfoBasic, &data, FindExSearchNameMatch, NULL,
                         FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return fail(err, GetLastError(), "list", path);
    do {
        const wchar_t *name = data.cFileName;
        DirEntry entry = {0};
        if (name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0))) continue;
        st = win32_utf8(a, name, (isize)wcslen(name), &entry.name);
        if (st == CX_ERR_IO) st = CX_OK; // a name that will not convert is passed over
        if (st != CX_OK || entry.name.len == 0) continue;
        entry.is_link = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        entry.is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && !entry.is_link;
        st = ARRAY_PUSH(a, out, &entry);
    } while (st == CX_OK && FindNextFileW(h, &data));
    FindClose(h);
    if (st != CX_OK) {
        *out = (DirList){0};
        return ERR(err, st, "cannot list '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   status_name(st));
    }
    return CX_OK;
}

Status dir_create(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, path, &wide);
    if (st == CX_OK && !CreateDirectoryW(wide, NULL)) error = GetLastError();
    arena_rewind(mark);
    return st != CX_OK ? st : win32_status(error);
}

Status dir_remove(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    DWORD error = ERROR_SUCCESS;
    Status st = win32_wide_path(scratch, path, &wide);
    if (st == CX_OK && !RemoveDirectoryW(wide)) error = GetLastError();
    arena_rewind(mark);
    return st != CX_OK ? st : win32_status(error);
}
