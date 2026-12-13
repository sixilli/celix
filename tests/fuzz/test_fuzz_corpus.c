// The fuzz targets (fuzz/), run as an ordinary test: each over every file of
// its checked-in corpus, and over inputs made from those files by a
// deterministic mutator, so that the targets keep building and keep passing.
// A property that breaks stops the test binary, naming it.
#include "fuzz/fuzz.h"

#include "core/str.h"
#include "platform/file.h"

#include "test.h"

int fuzz_key(const uint8_t *data, size_t size);
int fuzz_input(const uint8_t *data, size_t size);
int fuzz_config(const uint8_t *data, size_t size);
int fuzz_lsp_frame(const uint8_t *data, size_t size);
int fuzz_lsp_action(const uint8_t *data, size_t size);
int fuzz_utf8(const uint8_t *data, size_t size);
int fuzz_snippet(const uint8_t *data, size_t size);
int fuzz_encoding(const uint8_t *data, size_t size);
int fuzz_history_log(const uint8_t *data, size_t size);

typedef struct FuzzTarget {
    const char *name; // the corpus directory under FUZZ_CORPUS_DIR
    int (*run)(const uint8_t *, size_t);
    int generated; // mutated inputs to run, fewer for a target that is slow to set up
} FuzzTarget;

#define FUZZ_INPUT_MAX 512

static const u8 interesting[] = {0x00, 0x1b, '[', ']', ';', '$', '{', '}', '\\', '\n', '\r',
                                 '"',  0x7f, 0x80, 0xc0, 0xed, 0xf4, 0xff, '0', '9',  ':',  '%'};

// Makes an input from a corpus entry (or from nothing, when `base` is empty):
// copies it, then changes a few bytes, inserts some, and cuts it short.
static usize fuzz_mutate(uint64_t *rng, Str base, u8 out[FUZZ_INPUT_MAX]) {
    usize len = base.len > 0 ? (usize)base.len : 0;
    u64 edits = test_rand(rng) % 6;

    if (len > FUZZ_INPUT_MAX) len = FUZZ_INPUT_MAX;
    if (len > 0) memcpy(out, base.ptr, len);
    if (len == 0) {
        len = (usize)(test_rand(rng) % 64);
        for (usize i = 0; i < len; i++) out[i] = (u8)test_rand(rng);
    }
    for (u64 e = 0; e < edits; e++) {
        u64 r = test_rand(rng);
        usize at = len > 0 ? (usize)(r >> 8) % len : 0;
        u8 byte = (r & 1) ? interesting[(r >> 32) % sizeof interesting] : (u8)(r >> 40);
        switch (r % 3) {
        case 0:
            if (len > 0) out[at] = byte;
            break;
        case 1:
            if (len < FUZZ_INPUT_MAX) {
                memmove(out + at + 1, out + at, len - at);
                out[at] = byte;
                len++;
            }
            break;
        default:
            if (len > 0) len = at;
            break;
        }
    }
    return len;
}

void test_fuzz_corpus(void) {
    static const FuzzTarget targets[] = {
        {"key", fuzz_key, 4000},         {"input", fuzz_input, 4000},
        {"config", fuzz_config, 300},    {"lsp_frame", fuzz_lsp_frame, 4000},
        {"lsp_action", fuzz_lsp_action, 4000}, {"utf8", fuzz_utf8, 4000},
        {"snippet", fuzz_snippet, 4000}, {"encoding", fuzz_encoding, 4000},
        {"history_log", fuzz_history_log, 4000},
    };
    Arena a;
    CHECK(arena_init(&a, MB(8)) == CX_OK);

    for (usize t = 0; t < sizeof targets / sizeof targets[0]; t++) {
        ArenaMark mark = arena_mark(&a);
        Str dir = {0};
        DirList list = {0};
        Str *corpus = NULL;
        isize count = 0;
        uint64_t rng = 0x5eed0000u + t;
        u8 input[FUZZ_INPUT_MAX];

        Str dir_parts[2] = {S_INIT(FUZZ_CORPUS_DIR), str_from_cstr(targets[t].name)};
        CHECK(str_join(&a, dir_parts, 2, S("/"), &dir) == CX_OK);
        CHECK(dir_read(&a, dir, &list, NULL) == CX_OK);
        corpus = ARENA_ARRAY(&a, Str, list.len + 1);
        CHECK(corpus != NULL);
        for (isize i = 0; corpus != NULL && i < list.len; i++) {
            Str file_parts[2] = {dir, list.items[i].name};
            Str path = {0};
            Str content = {0};
            if (list.items[i].is_dir) continue;
            CHECK(str_join(&a, file_parts, 2, S("/"), &path) == CX_OK);
            CHECK(test_read_file(&a, path, &content));
            targets[t].run(content.ptr, (size_t)content.len);
            corpus[count++] = content;
        }
        CHECK(count > 0);
        targets[t].run(NULL, 0);
        for (i32 n = 0; n < targets[t].generated && count > 0; n++) {
            Str base = (n % 8 == 0) ? (Str){0} : corpus[(isize)(test_rand(&rng) % (u64)count)];
            usize len = fuzz_mutate(&rng, base, input);
            targets[t].run(input, len);
        }
        arena_rewind(mark);
    }
    arena_destroy(&a);
}
