// Fuzz target: JSON-RPC framing (lsp/frame). The bytes are fed in two pieces,
// cut where the first byte says; a body written with a header must come out
// whole, whatever the cut.
#include "fuzz/fuzz.h"

#include "core/strbuf.h"
#include "lsp/frame.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    LspFrame f = {0};
    Arena a;
    StrBuf wire;
    Str input;
    Str body = {0};
    bool found = false;
    isize cut;

    if (size == 0) return 0;
    input = FUZZ_STR(data + 1, size - 1);
    cut = (isize)(data[0] % (input.len + 1));
    if (arena_init(&a, MB(1)) != CX_OK) return 0;

    if (lsp_frame_init(&f) == CX_OK) {
        for (i32 part = 0; part < 2; part++) {
            Str piece = part == 0 ? (Str){input.ptr, cut}
                                  : (Str){input.ptr + cut, input.len - cut};
            Status s = lsp_frame_feed(&f, piece);
            FUZZ_REQUIRE(s == CX_OK || s == CX_ERR_INVALID_ARG);
            while (s == CX_OK) {
                s = lsp_frame_next(&f, &found, &body);
                if (s != CX_OK || !found) break;
            }
            FUZZ_REQUIRE(s == CX_OK || s == CX_ERR_INVALID_ARG);
        }
        lsp_frame_destroy(&f);
    }

    strbuf_init(&wire, &a);
    if (lsp_frame_write(&wire, input) == CX_OK && lsp_frame_init(&f) == CX_OK) {
        Str w = strbuf_str(&wire);
        FUZZ_REQUIRE(lsp_frame_feed(&f, (Str){w.ptr, cut}) == CX_OK);
        FUZZ_REQUIRE(lsp_frame_feed(&f, (Str){w.ptr + cut, w.len - cut}) == CX_OK);
        FUZZ_REQUIRE(lsp_frame_next(&f, &found, &body) == CX_OK && found);
        FUZZ_REQUIRE(str_eq(body, input));
        lsp_frame_destroy(&f);
    }
    arena_destroy(&a);
    return 0;
}
