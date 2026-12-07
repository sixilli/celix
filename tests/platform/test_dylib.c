// Loading a shared library: the C grammar the build puts in the runtime
// directory is the one to hand.
#include "platform/dylib.h"

#include "core/path.h"
#include "platform/file.h"

#include "test.h"

void test_dylib(void) {
    Arena a;
    Dylib lib = {0};
    Err err = {0};
    Str dir, path, not_a_library = S("celix_test_not_a_library" CX_DYLIB_SUFFIX);
    usize used;
    Status cleanup;

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(path_join(&a, S(TEST_RUNTIME_DIR), S("grammars"), &dir) == CX_OK);
    CHECK(path_join(&a, dir, S("c" CX_DYLIB_SUFFIX), &path) == CX_OK);
    used = a.used;

    CHECK(dylib_open(&a, path, &lib, &err) == CX_OK && lib.handle != NULL);
    CHECK(a.used == used); // scratch is left as it was found
    CHECK(dylib_function(lib, "tree_sitter_c") != NULL);
    CHECK(dylib_function(lib, "no_such_function_in_here") == NULL);
    dylib_close(&lib);
    CHECK(lib.handle == NULL);
    dylib_close(&lib); // harmless twice
    CHECK(dylib_function(lib, "tree_sitter_c") == NULL);

    // No such file, with and without a directory in the name: the second
    // must not go looking through the system's libraries.
    CHECK(path_join(&a, dir, S("no_such_grammar" CX_DYLIB_SUFFIX), &path) == CX_OK);
    CHECK(dylib_open(&a, path, &lib, &err) == CX_ERR_NOT_FOUND && lib.handle == NULL);
    CHECK(strstr(err.msg, "no_such_grammar") != NULL);
    CHECK(dylib_open(&a, S("no_such_grammar" CX_DYLIB_SUFFIX), &lib, &err) == CX_ERR_NOT_FOUND);
    CHECK(dylib_open(&a, (Str){0}, &lib, &err) != CX_OK && lib.handle == NULL);

    // A file that is there and is not a library.
    CHECK(test_write_file(&a, not_a_library, S("this is not a library\n")));
    CHECK(path_join(&a, S("."), not_a_library, &path) == CX_OK);
    CHECK(dylib_open(&a, path, &lib, &err) == CX_ERR_IO && lib.handle == NULL);
    CHECK(strstr(err.msg, "celix_test_not_a_library") != NULL);
    cleanup = file_remove(&a, not_a_library);
    CHECK(cleanup == CX_OK);

    arena_destroy(&a);
}
