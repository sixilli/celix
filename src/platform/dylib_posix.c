// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/dylib.h"

#include <dlfcn.h>
#include <unistd.h>

#include "core/str.h"

Status dylib_open(Arena *scratch, Str path, Dylib *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    void *handle;
    Status st;

    *out = (Dylib){0};
    if (path.len <= 0) return ERR(err, CX_ERR_INVALID_ARG, "cannot load a library with no name");
    st = str_to_cstr(scratch, path, &cpath);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot load '%.*s'", (int)path.len, (const char *)path.ptr);
    }
    // dlopen searches the system's directories for a name with no slash in
    // it, and reports a missing file only in words: so look first.
    if (!memchr(path.ptr, '/', (usize)path.len) || access(cpath, F_OK) != 0) {
        arena_rewind(mark);
        return ERR(err, CX_ERR_NOT_FOUND, "cannot load '%.*s': no such file", (int)path.len,
                   (const char *)path.ptr);
    }
    // Its names stay its own (RTLD_LOCAL): two grammars may define the same
    // helper functions.
    handle = dlopen(cpath, RTLD_NOW | RTLD_LOCAL);
    arena_rewind(mark);
    if (!handle) {
        const char *why = dlerror();
        return ERR(err, CX_ERR_IO, "cannot load '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   why ? why : "unknown error");
    }
    out->handle = handle;
    return CX_OK;
}

DylibFn dylib_function(Dylib lib, const char *name) {
    void *symbol;
    DylibFn fn = NULL;
    if (!lib.handle) return NULL;
    symbol = dlsym(lib.handle, name);
    // ISO C has no conversion from an object pointer to a function pointer;
    // POSIX promises that the one dlsym returns can be used as either, and
    // copying the bits is how to say so without a cast the standard forbids.
    _Static_assert(sizeof fn == sizeof symbol, "function and object pointers differ in size");
    memcpy(&fn, &symbol, sizeof fn);
    return fn;
}

void dylib_close(Dylib *lib) {
    // Failure here means the handle was not a library: nothing to do about it.
    if (lib->handle) dlclose(lib->handle);
    lib->handle = NULL;
}
