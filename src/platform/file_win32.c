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
    arena_rewind(mark);
    if (st != CX_OK) return st;
    if (error != ERROR_SUCCESS) return win32_status(error);
    out->size = (i64)(((u64)data.nFileSizeHigh << 32) | data.nFileSizeLow);
    out->writable = !(data.dwFileAttributes & FILE_ATTRIBUTE_READONLY);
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

// What Windows identifies a file by: the volume it is on and its number
// there. False if the file cannot be opened to ask.
static bool file_identity(Arena *scratch, Str path, BY_HANDLE_FILE_INFORMATION *out) {
    wchar_t *wide;
    HANDLE h;
    bool ok;
    if (win32_wide_path(scratch, path, &wide) != CX_OK) return false;
    // No access is asked for: only the file's details are wanted, and
    // this way a file that another program has open can still be asked.
    h = CreateFileW(wide, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = GetFileInformationByHandle(h, out) != 0;
    CloseHandle(h);
    return ok;
}

bool file_same(Arena *scratch, Str a, Str b) {
    ArenaMark mark = arena_mark(scratch);
    BY_HANDLE_FILE_INFORMATION ia, ib;
    bool same = file_identity(scratch, a, &ia) && file_identity(scratch, b, &ib) &&
                ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber &&
                ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
    arena_rewind(mark);
    return same;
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
    if (st != CX_OK) return fail(err, ERROR_INVALID_NAME, "list", path);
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
