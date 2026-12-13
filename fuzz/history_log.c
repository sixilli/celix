// Fuzz target: undo log records (core/history_log). The input is the body of
// a record, framed here with its length and a check that holds, so that
// the decoder's reading of what a record holds is reached; and, as it is,
// a run of bytes that may be anything. A record that decodes encodes to
// bytes that decode to the same record, and encode the same again.
#include "fuzz/fuzz.h"

#include "core/hash.h"
#include "core/history_log.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Arena a;
    StrBuf framed, once, twice;
    HistoryLogRecord rec, again;
    isize len = 0, len_again = 0;
    u32 check;
    Status s;

    if (size > (size_t)MB(1) || arena_init(&a, MB(64)) != CX_OK) return 0;

    s = history_log_decode(&a, FUZZ_STR(data, size), &rec, &len);
    FUZZ_REQUIRE(s == CX_OK || s == CX_ERR_INVALID_ARG);
    FUZZ_REQUIRE(s != CX_OK || (len > 0 && len <= (isize)size));

    strbuf_init(&framed, &a);
    {
        u8 head[4] = {(u8)size, (u8)(size >> 8), (u8)(size >> 16), (u8)(size >> 24)};
        FUZZ_REQUIRE(strbuf_append(&framed, (Str){head, 4}) == CX_OK);
        FUZZ_REQUIRE(strbuf_append(&framed, FUZZ_STR(data, size)) == CX_OK);
        check = (u32)hash_bytes(strbuf_str(&framed));
        head[0] = (u8)check;
        head[1] = (u8)(check >> 8);
        head[2] = (u8)(check >> 16);
        head[3] = (u8)(check >> 24);
        FUZZ_REQUIRE(strbuf_append(&framed, (Str){head, 4}) == CX_OK);
    }
    s = history_log_decode(&a, strbuf_str(&framed), &rec, &len);
    FUZZ_REQUIRE(s == CX_OK || s == CX_ERR_INVALID_ARG);
    if (s == CX_OK) {
        FUZZ_REQUIRE(len == framed.len);
        strbuf_init(&once, &a);
        strbuf_init(&twice, &a);
        FUZZ_REQUIRE(history_log_encode(&once, &rec) == CX_OK);
        FUZZ_REQUIRE(history_log_decode(&a, strbuf_str(&once), &again, &len_again) == CX_OK);
        FUZZ_REQUIRE(len_again == once.len && again.kind == rec.kind &&
                     again.index == rec.index && again.doc_len == rec.doc_len);
        FUZZ_REQUIRE(history_log_encode(&twice, &again) == CX_OK);
        FUZZ_REQUIRE(str_eq(strbuf_str(&once), strbuf_str(&twice)));
    }
    arena_destroy(&a);
    return 0;
}
