// Fuzz target: config.toml loaded from text (editor/config, through tomlc17).
// A faulty file is reported and never fails the load, whatever it holds.
#include "fuzz/fuzz.h"

#include "editor/editor.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Arena perm;
    Arena scratch;
    Editor *ed;
    Err err = {0};

    if (arena_init(&perm, MB(64)) != CX_OK) return 0;
    if (arena_init(&scratch, MB(64)) != CX_OK) {
        arena_destroy(&perm);
        return 0;
    }
    ed = ARENA_NEW(&perm, Editor);
    if (ed && editor_init(ed, &perm, &scratch, &err) == CX_OK) {
        FUZZ_REQUIRE(editor_load_config_text(ed, S("fuzz.toml"), FUZZ_STR(data, size), &err) ==
                     CX_OK);
        editor_destroy(ed);
    }
    arena_destroy(&scratch);
    arena_destroy(&perm);
    return 0;
}
