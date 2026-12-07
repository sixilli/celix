// Dylib: loading a shared library at run time and finding functions in it.
// This is how grammars reach celix: none is linked into the executable.
//
// A library, once loaded, runs with every right the editor has. Load only
// what the user put where the editor looks for such things.
#ifndef CELIX_PLATFORM_DYLIB_H
#define CELIX_PLATFORM_DYLIB_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct Dylib {
    void *handle; // NULL when nothing is loaded
} Dylib;

// A function found in a library. Cast it to its real type before calling.
typedef void (*DylibFn)(void);

// Loads the library at `path`, which is used as given: no search of the
// system's library directories is asked for. Uses `scratch` for conversions
// and leaves it as it found it. CX_ERR_NOT_FOUND if there is no such file;
// CX_ERR_IO, with the system's reason in `err`, if it is there and will not
// load (not a library, built for another machine, missing what it needs).
MUST_CHECK Status dylib_open(Arena *scratch, Str path, Dylib *out, Err *err);

// The function called `name`, or NULL if the library has none.
DylibFn dylib_function(Dylib lib, const char *name);

// Unloads the library. Everything found in it is invalid afterwards. Safe
// on a zeroed Dylib.
void dylib_close(Dylib *lib);

#endif
