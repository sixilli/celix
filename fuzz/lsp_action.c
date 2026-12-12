// Fuzz target: a language server's code action read as JSON (lsp/client):
// the one message handler that needs bytes and no process.
#include "fuzz/fuzz.h"

#include "lsp/client.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Arena a;
    LspWorkspaceEdit edit = {0};
    Str error = {0};

    if (arena_init(&a, MB(8)) != CX_OK) return 0;
    if (lsp_code_action_edit(&a, FUZZ_STR(data, size), &edit, &error) == CX_OK) {
        FUZZ_REQUIRE(edit.count >= 0);
    }
    arena_destroy(&a);
    return 0;
}
