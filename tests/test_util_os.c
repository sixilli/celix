// Test helpers that need the operating system's own headers, which cannot
// share a file with platform/file.h on Windows (<windows.h> defines a macro
// called FILE_CREATE). Declared in test.h.
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "test.h"

#ifdef _WIN32
#include "platform/win32_internal.h"
#else
#include <sys/stat.h>

#include "core/str.h"
#include "platform/file.h"
#endif

bool test_set_writable(Arena *a, Str path, bool writable) {
    ArenaMark mark = arena_mark(a);
    bool ok = false;
#ifdef _WIN32
    wchar_t *wide;
    if (win32_wide_path(a, path, &wide) == CX_OK) {
        DWORD attr = GetFileAttributesW(wide);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            attr = writable ? attr & ~(DWORD)FILE_ATTRIBUTE_READONLY
                            : attr | FILE_ATTRIBUTE_READONLY;
            ok = SetFileAttributesW(wide, attr) != 0;
        }
    }
#else
    char *cpath;
    if (str_to_cstr(a, path, &cpath) == CX_OK) {
        bool dir = dir_exists(a, path);
        mode_t mode = dir ? (writable ? 0755 : 0555) : (writable ? 0644 : 0444);
        ok = chmod(cpath, mode) == 0;
    }
#endif
    arena_rewind(mark);
    return ok;
}

void *test_hold_file(Arena *a, Str path) {
    void *held = NULL;
#ifdef _WIN32
    ArenaMark mark = arena_mark(a);
    wchar_t *wide;
    if (win32_wide_path(a, path, &wide) == CX_OK) {
        HANDLE h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) held = h;
    }
    arena_rewind(mark);
#else
    (void)a;
    (void)path;
#endif
    return held;
}

void test_release_file(void *held) {
#ifdef _WIN32
    if (held) CloseHandle((HANDLE)held);
#else
    (void)held;
#endif
}
