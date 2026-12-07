#include "platform/dylib.h"

#include "platform/win32_internal.h"

Status dylib_open(Arena *scratch, Str path, Dylib *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    wchar_t *wide;
    HMODULE module;
    Status st;

    *out = (Dylib){0};
    st = win32_wide_path(scratch, path, &wide);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot load '%.*s': the path is not usable", (int)path.len,
                   (const char *)path.ptr);
    }
    // The altered search path makes Windows look for what the library
    // itself needs beside the library first, and never in the current
    // directory.
    module = LoadLibraryExW(wide, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    arena_rewind(mark);
    if (!module) {
        DWORD error = GetLastError();
        if (error == ERROR_MOD_NOT_FOUND || error == ERROR_FILE_NOT_FOUND ||
            error == ERROR_PATH_NOT_FOUND) {
            return ERR(err, CX_ERR_NOT_FOUND, "cannot load '%.*s': no such file", (int)path.len,
                       (const char *)path.ptr);
        }
        return ERR(err, CX_ERR_IO, "cannot load '%.*s': Windows error %lu", (int)path.len,
                   (const char *)path.ptr, (unsigned long)error);
    }
    out->handle = module;
    return CX_OK;
}

DylibFn dylib_function(Dylib lib, const char *name) {
    if (!lib.handle) return NULL;
    return (DylibFn)GetProcAddress((HMODULE)lib.handle, name);
}

void dylib_close(Dylib *lib) {
    // Failure here means the handle was not a module: nothing to do about it.
    if (lib->handle) FreeLibrary((HMODULE)lib->handle);
    lib->handle = NULL;
}
