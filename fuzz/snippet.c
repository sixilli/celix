// Fuzz target: LSP snippets (core/snippet). Every tab stop lies inside the
// text, and the last stop is the one numbered 0.
#include "fuzz/fuzz.h"

#include "core/snippet.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Arena a;
    Snippet sn = {0};

    if (arena_init(&a, MB(1)) != CX_OK) return 0;
    FUZZ_REQUIRE(snippet_parse(&a, FUZZ_STR(data, size), &sn) == CX_OK);
    FUZZ_REQUIRE(sn.count >= 1);
    for (isize i = 0; i < sn.count; i++) {
        FUZZ_REQUIRE(sn.stops[i].from >= 0 && sn.stops[i].from <= sn.stops[i].to &&
                     sn.stops[i].to <= sn.text.len);
    }
    FUZZ_REQUIRE(sn.stops[sn.count - 1].number == 0);
    arena_destroy(&a);
    return 0;
}
