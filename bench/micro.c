// Micro-benchmarks for core primitives. Add one function per primitive and
// a row in BENCHES. Each returns nanoseconds per operation.
#include <stdio.h>

#include "base/base.h"
#include "core/array.h"
#include "core/fuzzy.h"
#include "core/grapheme.h"
#include "core/regex.h"
#include "core/rope.h"
#include "core/strbuf.h"
#include "core/utf8.h"
#include "editor/editor.h"
#include "editor/file_walk.h"
#include "editor/picker.h"
#include "editor/health.h"
#include "lsp/frame.h"
#include "lsp/position.h"
#include "mem/arena.h"
#include "mem/pool.h"
#include "platform/file.h"
#include "port/clock.h"
#include "syntax/syntax.h"

typedef struct BenchCtx {
    Arena perm;
    Arena scratch;
    Arena rope_nodes;
    RopePool ropes;
} BenchCtx;

typedef double (*BenchFn)(BenchCtx *ctx);

static volatile usize g_sink; // keeps the optimizer from deleting the work

static double bench_arena_push_64(BenchCtx *ctx) {
    enum { N = 1000000 };
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        u8 *p = arena_push(&ctx->scratch, 64, 8);
        if (!p) return -1.0;
        acc += (usize)p;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// Same loop over memory that is already committed: the steady-state cost.
static double bench_arena_push_64_warm(BenchCtx *ctx) {
    (void)bench_arena_push_64(ctx);
    return bench_arena_push_64(ctx);
}

static double bench_arena_mark_rewind(BenchCtx *ctx) {
    enum { N = 1000000 };
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        u8 *p = arena_push(&ctx->scratch, 256, 8);
        if (!p) return -1.0;
        acc += (usize)p;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

static double bench_pool_alloc_free(BenchCtx *ctx) {
    enum { N = 1000000 };
    Pool pool;
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    pool_init(&pool, &ctx->scratch, 64, 8);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        void *x = pool_alloc(&pool);
        void *y = pool_alloc(&pool);
        if (!x || !y) return -1.0;
        acc += (usize)x ^ (usize)y;
        pool_free(&pool, x);
        pool_free(&pool, y);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / ((double)N * 2.0);
}

static double bench_array_push(BenchCtx *ctx) {
    enum { N = 1000000 };
    ARRAY_OF(u64) xs = {0};
    u64 start, end;
    u64 i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (ARRAY_PUSH(&ctx->scratch, &xs, &i) != CX_OK) return -1.0;
    }
    end = clock_now_ns();
    g_sink = (usize)xs.items[N - 1];
    return (double)(end - start) / (double)N;
}

typedef isize (*ScanFn)(Str s);

// Reported per byte of input. `text` is repeated to about 4 MiB.
static double bench_scan(BenchCtx *ctx, Str text, ScanFn scan) {
    enum { TARGET = 4 << 20, ROUNDS = 8 };
    u8 *buf;
    Str all;
    isize len = 0, total = 0, bytes = 0;
    u64 start, end;
    isize r;
    arena_reset(&ctx->scratch);
    buf = arena_push(&ctx->scratch, TARGET, 1);
    if (!buf) return -1.0;
    while (len + text.len <= TARGET) {
        memcpy(buf + len, text.ptr, (usize)text.len);
        len += text.len;
    }
    all = (Str){buf, len};
    start = clock_now_ns();
    for (r = 0; r < ROUNDS; r++) {
        // A different slice each round, so the compiler cannot reuse a result.
        Str part = {all.ptr + r * text.len, all.len - r * text.len};
        total += scan(part);
        bytes += part.len;
    }
    end = clock_now_ns();
    g_sink = (usize)total;
    return (double)(end - start) / (double)bytes;
}

#define BENCH_TEXT_ASCII S("The quick brown fox jumps over the lazy dog. ")

static double bench_utf8_count_ascii(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_ASCII, utf8_count);
}

static double bench_grapheme_width_ascii(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_ASCII, grapheme_str_width);
}

#define BENCH_TEXT_MIXED S("na\xC3\xAF" "ve \xE2\x82\xAC 12 \xE6\x97\xA5\xE6\x9C\xAC " \
                                  "\xF0\x9F\x98\x80 caf\xC3\xA9 ")

static double bench_utf8_count_mixed(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_MIXED, utf8_count);
}

static double bench_grapheme_width_mixed(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_MIXED, grapheme_str_width);
}

// --- Rope ------------------------------------------------------------------

enum { ROPE_BENCH_BYTES = 4 << 20 };

// About 4 MiB of prose-like text, in ctx->scratch.
static Str bench_rope_text(BenchCtx *ctx) {
    Str line = S("The quick brown fox jumps over the lazy dog, again and again.\n");
    u8 *buf;
    isize len = 0;
    arena_reset(&ctx->scratch);
    buf = arena_push(&ctx->scratch, ROPE_BENCH_BYTES, 1);
    if (!buf) return (Str){0};
    while (len + line.len <= ROPE_BENCH_BYTES) {
        memcpy(buf + len, line.ptr, (usize)line.len);
        len += line.len;
    }
    return (Str){buf, len};
}

// Per byte.
static double bench_rope_build(BenchCtx *ctx) {
    Str text = bench_rope_text(ctx);
    Rope r;
    u64 start, end;
    if (text.len == 0) return -1.0;
    start = clock_now_ns();
    if (rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    end = clock_now_ns();
    g_sink = (usize)r.len;
    rope_release(&r);
    return (double)(end - start) / (double)text.len;
}

// Per byte.
static double bench_rope_iterate(BenchCtx *ctx) {
    Str text = bench_rope_text(ctx);
    Rope r;
    RopeIter it;
    Str chunk;
    isize chunk_start;
    usize acc = 0;
    u64 start, end;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &chunk_start)) acc += chunk.ptr[0] + (usize)chunk.len;
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return (double)(end - start) / (double)text.len;
}

// Copying a 4 MiB document out into one string, which every search does
// first. Per byte.
static double bench_rope_flatten(BenchCtx *ctx) {
    Str text = bench_rope_text(ctx), flat;
    ArenaMark mark;
    Rope r;
    u64 start, end;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    mark = arena_mark(&ctx->scratch);
    start = clock_now_ns();
    if (rope_to_str(&ctx->scratch, r, &flat) != CX_OK) return -1.0;
    end = clock_now_ns();
    g_sink = (usize)flat.len;
    arena_rewind(mark);
    rope_release(&r);
    return (double)(end - start) / (double)text.len;
}

// Compiling a pattern of ordinary size, to machine code where available.
static double bench_regex_compile(BenchCtx *ctx) {
    enum { N = 2000 };
    u64 start, end;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        Regex re;
        if (regex_compile(S("\\bfn\\s+(\\w+)\\("), REGEX_SMART_CASE, &re, NULL) != CX_OK) return -1.0;
        regex_destroy(&re);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

// Searching 4 MiB for something that is not there. Per byte.
static double bench_regex_scan(BenchCtx *ctx, Str pattern) {
    Str text = bench_rope_text(ctx);
    Regex re;
    bool found = false;
    isize from = 0, to = 0;
    u64 start, end;
    if (text.len == 0 || regex_compile(pattern, REGEX_SMART_CASE, &re, NULL) != CX_OK) return -1.0;
    start = clock_now_ns();
    if (regex_find(&re, text, 0, &found, &from, &to) != CX_OK || found) return -1.0;
    end = clock_now_ns();
    regex_destroy(&re);
    return (double)(end - start) / (double)text.len;
}

static double bench_regex_scan_literal(BenchCtx *ctx) {
    return bench_regex_scan(ctx, S("xyzzy plugh"));
}

static double bench_regex_scan_pattern(BenchCtx *ctx) {
    return bench_regex_scan(ctx, S("\\b\\w+_\\d{9}\\b"));
}

// Scoring a path against a few letters that match it.
static double bench_fuzzy_score(BenchCtx *ctx) {
    enum { N = 200000 };
    Str text = S("src/editor/some_directory/another_one/command_palette.c");
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        i32 score;
        if (!fuzzy_score(S("edcmd"), text, &score)) return -1.0;
        acc += (usize)score;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// A picker holding `items` paths, a tenth of which match "edit".
static bool bench_picker_fill_n(Picker *picker, int items) {
    int i;
    if (picker_begin(picker, "bench", NULL) != CX_OK) return false;
    for (i = 0; i < items; i++) {
        char path[96];
        int len = snprintf(path, sizeof path, "src/module_%03d/%s/file_%05d.%s", i % 200,
                           (i % 10 == 0) ? "editor" : "other", i, (i % 3 != 0) ? "c" : "h");
        if (picker_add(picker, (Str){(const u8 *)path, len}, i) != CX_OK) return false;
    }
    return true;
}

static bool bench_picker_fill(Picker *picker) {
    return bench_picker_fill_n(picker, 50000);
}

static bool bench_picker_query(Picker *picker, const char *text, isize len) {
    memcpy(picker->query, text, (usize)len);
    picker->query_len = len;
    return picker_filter(picker) == CX_OK;
}

// Matching all 50,000 against a whole query: what a key press costs when
// the query did not just grow (a backspace, a paste over). Per query.
static double bench_picker_filter(BenchCtx *ctx) {
    enum { N = 20 };
    static Picker picker;
    u64 start, end;
    int i;
    (void)ctx;
    if (!bench_picker_fill(&picker)) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        // Neither begins with the other, so each starts from every item.
        if (!bench_picker_query(&picker, (i % 2) ? "edit 42" : "edit 43", 7)) return -1.0;
    }
    end = clock_now_ns();
    g_sink = (usize)picker.match_count;
    picker_destroy(&picker);
    return (double)(end - start) / (double)N;
}

// The worst there is: the file picker's limit of 200,000 paths and a
// single letter that all of them have, so that every one is scored and
// all of them have to be put in order. Per query.
static double bench_picker_worst(BenchCtx *ctx) {
    enum { N = 4 };
    static Picker picker;
    u64 start, end;
    int i;
    (void)ctx;
    if (!bench_picker_fill_n(&picker, 200000)) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (!bench_picker_query(&picker, (i % 2) ? "e" : "s", 1)) return -1.0;
    }
    end = clock_now_ns();
    g_sink = (usize)picker.match_count;
    picker_destroy(&picker);
    return (double)(end - start) / (double)N;
}

// Typing "edit 42" a letter at a time, matching after each: what typing
// costs when every key is drawn. Per key.
static double bench_picker_typing(BenchCtx *ctx) {
    enum { N = 20, KEYS = 7 };
    static Picker picker;
    u64 start, end;
    int i;
    isize k;
    (void)ctx;
    if (!bench_picker_fill(&picker)) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        for (k = 0; k <= KEYS; k++) {
            if (!bench_picker_query(&picker, "edit 42", k)) return -1.0;
        }
    }
    end = clock_now_ns();
    g_sink = (usize)picker.match_count;
    picker_destroy(&picker);
    return (double)(end - start) / (N * KEYS);
}

// --- Syntax -----------------------------------------------------------------------

// A file of the repository as a rope, or of nothing if it cannot be read.
static Rope bench_source(BenchCtx *ctx, Str path) {
    ArenaMark mark = arena_mark(&ctx->scratch);
    Rope r = rope_empty(&ctx->ropes);
    Str text;
    if (file_read_all(&ctx->scratch, path, MB(16), &text, NULL) == CX_OK &&
        rope_from_str(&ctx->ropes, text, &r) != CX_OK) {
        r = rope_empty(&ctx->ropes);
    }
    arena_rewind(mark);
    return r;
}

// C, as the list of languages would have made it known.
static bool bench_languages_add(Languages *languages) {
    LanguageInfo c = {S_INIT("c"), S_INIT("c h"), {0}, {0}, {0}, {0}, NULL, 0};
    return languages_add(languages, &c) == CX_OK;
}

// Finding the C grammar's library and query, loading both and compiling
// the query: what the first C file of a session waits for. Per load, the
// library already in the system's file cache.
static double bench_language_load(BenchCtx *ctx) {
    enum { N = 5 };
    static Languages languages;
    u64 start, end;
    int i;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        Language *c;
        languages_init(&languages);
        if (!bench_languages_add(&languages)) return -1.0;
        c = languages_by_name(&languages, S("c"));
        if (languages_add_runtime_dir(&languages, S(BENCH_RUNTIME_DIR)) != CX_OK ||
            language_load(&languages, c, &ctx->scratch, NULL) != CX_OK ||
            c->state != LANGUAGE_READY) {
            return -1.0;
        }
        languages_destroy(&languages);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

// The languages, with C loaded, for the benchmarks below.
static Languages *bench_languages(BenchCtx *ctx, Language **out_c) {
    static Languages languages;
    if (languages.count == 0) {
        languages_init(&languages);
        if (!bench_languages_add(&languages)) return NULL;
        if (languages_add_runtime_dir(&languages, S(BENCH_RUNTIME_DIR)) != CX_OK) return NULL;
    }
    *out_c = languages_by_name(&languages, S("c"));
    if (language_load(&languages, *out_c, &ctx->scratch, NULL) != CX_OK) return NULL;
    return (*out_c)->state == LANGUAGE_READY ? &languages : NULL;
}

// Parsing a file from nothing. Per byte.
static double bench_parse(BenchCtx *ctx, Str path, int runs) {
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    Rope text = bench_source(ctx, path);
    u64 start, end;
    int i;
    if (!languages || text.len == 0) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < runs; i++) {
        Syntax s;
        syntax_init(&s, c);
        if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK) return -1.0;
        syntax_destroy(&s);
    }
    end = clock_now_ns();
    fprintf(stderr, "  (parsed %d bytes in %.1f ms)\n", (int)text.len,
            (double)(end - start) / runs / 1e6);
    g_sink = (usize)text.len;
    rope_release(&text);
    return (double)(end - start) / runs / (double)g_sink;
}
static double bench_parse_source(BenchCtx *ctx) {
    return bench_parse(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"), 10);
}
// A generated parser: four megabytes, most of it tables.
static double bench_parse_large(BenchCtx *ctx) {
    return bench_parse(ctx, S(BENCH_REPO_ROOT "/third_party/grammars/c/src/parser.c"), 1);
}

// Typing a character in the middle of command.c and bringing the tree up
// to date: what highlighting adds to a key press. Per key.
static double bench_reparse(BenchCtx *ctx) {
    enum { N = 200 };
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    Rope text = bench_source(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"));
    Syntax s;
    u64 total = 0;
    int i;
    if (!languages || text.len == 0) return -1.0;
    syntax_init(&s, c);
    if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK) return -1.0;
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        TextEdit edit = {text.len / 2, text.len / 2, S_INIT("x")};
        ChangeSet cs;
        Rope next;
        u64 start;
        if (changeset_from_edits(&ctx->scratch, text.len, &edit, 1, &cs) != CX_OK ||
            changeset_apply(&cs, text, &next) != CX_OK) {
            return -1.0;
        }
        start = clock_now_ns();
        syntax_edit(&s, text, &cs);
        if (syntax_update(&s, languages, &ctx->scratch, next, 60000, NULL, NULL) != CX_OK) return -1.0;
        total += clock_now_ns() - start;
        rope_release(&text);
        text = next;
        arena_rewind(mark);
    }
    syntax_destroy(&s);
    rope_release(&text);
    return (double)total / (double)N;
}

// Working out the colours of fifty lines from the middle of command.c:
// what highlighting adds to a frame. Per frame.
static double bench_highlight(BenchCtx *ctx) {
    enum { N = 200, LINES = 50 };
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    Rope text = bench_source(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"));
    Syntax s;
    isize from, to;
    u64 start, end;
    usize acc = 0;
    int i;
    if (!languages || text.len == 0) return -1.0;
    syntax_init(&s, c);
    if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK) return -1.0;
    from = rope_line_to_byte(text, rope_line_count(text) / 2);
    to = rope_line_to_byte(text, rope_line_count(text) / 2 + LINES);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        u8 *scopes;
        if (syntax_highlight(&s, &ctx->scratch, text, from, to, &scopes) != CX_OK || !scopes) {
            return -1.0;
        }
        acc += scopes[(to - from) / 2];
        arena_rewind(mark);
    }
    end = clock_now_ns();
    g_sink = acc;
    fprintf(stderr, "  (highlighted %d bytes a frame)\n", (int)(to - from));
    syntax_destroy(&s);
    rope_release(&text);
    return (double)(end - start) / (double)N;
}

// Listing this repository's files past its ignore rules. Per walk.
static double bench_file_walk(BenchCtx *ctx) {
    enum { N = 5 };
    u64 start, end;
    isize count = 0;
    int i;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        FileWalk walk;
        if (file_walk(&ctx->perm, &ctx->scratch, S(BENCH_REPO_ROOT), 50000, NULL, NULL, &walk, NULL) != CX_OK) {
            return -1.0;
        }
        count = walk.count;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    g_sink = (usize)count;
    fprintf(stderr, "  (file walk found %d files)\n", (int)count);
    return (double)(end - start) / (double)N;
}

static u64 bench_xorshift(u64 *state) {
    u64 x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

// One character inserted at a scattered position in a 4 MiB document. Per edit.
static double bench_rope_insert_char(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = bench_rope_text(ctx);
    Rope r, next;
    u64 start, end, seed = 88172645463325252ULL;
    int i;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize at = (isize)(bench_xorshift(&seed) % (u64)r.len);
        if (rope_insert(r, at, S("x"), &next) != CX_OK) return -1.0;
        rope_release(&r);
        r = next;
    }
    end = clock_now_ns();
    g_sink = (usize)r.len;
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

// Typing: successive characters at an advancing cursor. Per edit.
static double bench_rope_insert_typing(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = bench_rope_text(ctx);
    Rope r, next;
    u64 start, end;
    isize at;
    int i;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    at = r.len / 2;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (rope_insert(r, at++, S("x"), &next) != CX_OK) return -1.0;
        rope_release(&r);
        r = next;
    }
    end = clock_now_ns();
    g_sink = (usize)r.len;
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

// Line number to byte offset at scattered lines. Per lookup.
static double bench_rope_line_lookup(BenchCtx *ctx) {
    enum { N = 200000 };
    Str text = bench_rope_text(ctx);
    Rope r;
    u64 start, end, seed = 88172645463325252ULL;
    usize acc = 0;
    int i;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize line = (isize)(bench_xorshift(&seed) % (u64)rope_line_count(r));
        acc += (usize)rope_line_to_byte(r, line);
    }
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

// --- Editor startup pieces -----------------------------------------------------

// Creating an editor: its arenas, an empty document, the default keymaps.
static double bench_editor_init(BenchCtx *ctx) {
    enum { N = 200 };
    static Editor editor;
    Err err = {0};
    u64 start, end;
    int i;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        arena_reset(&ctx->perm);
        if (editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) return -1.0;
        editor_destroy(&editor);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

// Applying a configuration of ordinary size to an editor that exists.
static double bench_config_load(BenchCtx *ctx) {
    enum { N = 200 };
    static Editor editor;
    Err err = {0};
    Str toml;
    u64 start, end;
    int i;
    arena_reset(&ctx->perm);
    if (file_read_all(&ctx->perm, S(BENCH_CONFIG_PATH), (isize)MB(1), &toml, &err) != CX_OK) return -1.0;
    if (editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (editor_load_config_text(&editor, S("bench"), toml, &err) != CX_OK) return -1.0;
    }
    end = clock_now_ns();
    if (editor.config.total != 0) return -1.0; // the file must be a valid one
    editor_destroy(&editor);
    return (double)(end - start) / (double)N;
}

static double bench_health_probe(BenchCtx *ctx) {
    enum { N = 20 };
    u64 start, end;
    int i;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        Health h;
        ArenaMark m = arena_mark(&ctx->perm);
        if (health_probe(&h, &ctx->perm, &ctx->scratch) != CX_OK) return -1.0;
        arena_rewind(m);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

// A language server's stream cut into messages: a thousand of about a
// kilobyte each, fed in pieces of 4 KB as a pipe hands them over.
static double bench_lsp_frame(BenchCtx *ctx) {
    enum { MESSAGES = 1000, BODY = 1000, PIECE = 4096 };
    LspFrame frame;
    StrBuf stream;
    u8 *body;
    u64 start, end;
    isize at, got = 0;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&stream, &ctx->scratch);
    body = arena_push(&ctx->scratch, BODY, 1);
    if (!body) return -1.0;
    memset(body, 'x', BODY);
    for (i = 0; i < MESSAGES; i++) {
        if (lsp_frame_write(&stream, (Str){body, BODY}) != CX_OK) return -1.0;
    }
    if (lsp_frame_init(&frame) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (at = 0; at < stream.len; at += PIECE) {
        isize n = stream.len - at < PIECE ? stream.len - at : PIECE;
        bool found = true;
        Str message;
        if (lsp_frame_feed(&frame, (Str){stream.ptr + at, n}) != CX_OK) return -1.0;
        while (found) {
            if (lsp_frame_next(&frame, &found, &message) != CX_OK) return -1.0;
            got += found;
        }
    }
    end = clock_now_ns();
    lsp_frame_destroy(&frame);
    g_sink = (usize)got;
    return got == MESSAGES ? (double)(end - start) / (double)MESSAGES : -1.0;
}

// A place in UTF-16 units, as most servers count, at the end of a line of
// 200 characters, some of them outside ASCII: what each change and each
// diagnostic costs to convert.
static double bench_lsp_position(BenchCtx *ctx) {
    enum { N = 100000 };
    StrBuf line;
    Rope text;
    u64 start, end;
    isize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&line, &ctx->scratch);
    for (i = 0; i < 20; i++) {
        if (strbuf_append(&line, S("abc d\xC3\xA9" "f gh\xE6\x97\xA5")) != CX_OK) return -1.0;
    }
    if (strbuf_append(&line, S("\nnext line\n")) != CX_OK) return -1.0;
    if (rope_from_str(&ctx->ropes, strbuf_str(&line), &text) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        LspPosition p = lsp_position_at(text, line.len - 11, LSP_ENCODING_UTF16);
        acc += lsp_position_offset(text, p, LSP_ENCODING_UTF16);
    }
    end = clock_now_ns();
    rope_release(&text);
    g_sink = (usize)acc;
    return (double)(end - start) / (double)N;
}

static const struct {
    const char *name;
    BenchFn fn;
} BENCHES[] = {
    {"arena_push 64B (cold, commits)", bench_arena_push_64},
    {"arena_push 64B (warm)", bench_arena_push_64_warm},
    {"arena mark+push+rewind", bench_arena_mark_rewind},
    {"pool alloc+free 64B", bench_pool_alloc_free},
    {"array push u64", bench_array_push},
    {"utf8_count ASCII (per byte)", bench_utf8_count_ascii},
    {"utf8_count mixed (per byte)", bench_utf8_count_mixed},
    {"grapheme width ASCII (per byte)", bench_grapheme_width_ascii},
    {"grapheme width mixed (per byte)", bench_grapheme_width_mixed},
    {"rope build 4MiB (per byte)", bench_rope_build},
    {"rope iterate 4MiB (per byte)", bench_rope_iterate},
    {"rope flatten 4MiB (per byte)", bench_rope_flatten},
    {"regex compile", bench_regex_compile},
    {"regex scan, literal (per byte)", bench_regex_scan_literal},
    {"regex scan, pattern (per byte)", bench_regex_scan_pattern},
    {"fuzzy score, one path", bench_fuzzy_score},
    {"picker filter, 50000 paths", bench_picker_filter},
    {"picker typing, 50000 paths", bench_picker_typing},
    {"picker, 200000 paths, 1 letter", bench_picker_worst},
    {"language load, C", bench_language_load},
    {"parse C, command.c, per byte", bench_parse_source},
    {"parse C, 4 MB file, per byte", bench_parse_large},
    {"reparse after one character", bench_reparse},
    {"highlight 50 lines", bench_highlight},
    {"file walk, this repository", bench_file_walk},
    {"rope insert char, random pos", bench_rope_insert_char},
    {"rope insert char, typing", bench_rope_insert_typing},
    {"rope line -> byte lookup", bench_rope_line_lookup},
    {"editor_init (keymaps, document)", bench_editor_init},
    {"config load, typical file", bench_config_load},
    {"health_probe (PATH walk)", bench_health_probe},
    {"lsp frame, 1 KB messages, per message", bench_lsp_frame},
    {"lsp position <-> offset, UTF-16, 200 cols", bench_lsp_position},
};

int main(void) {
    static BenchCtx ctx;
    usize i;
    int failed = 0;
    if (arena_init(&ctx.perm, MB(64)) != CX_OK || arena_init(&ctx.scratch, GB(1)) != CX_OK) {
        fprintf(stderr, "micro_bench: cannot reserve arenas\n");
        return 1;
    }
    if (arena_init(&ctx.rope_nodes, GB(1)) != CX_OK) {
        fprintf(stderr, "micro_bench: cannot reserve arenas\n");
        return 1;
    }
    rope_pool_init(&ctx.ropes, &ctx.rope_nodes);
    printf("%-34s %14s\n", "benchmark", "ns/op");
    for (i = 0; i < ARRAY_COUNT(BENCHES); i++) {
        double ns = BENCHES[i].fn(&ctx);
        if (ns < 0) {
            printf("%-34s %14s\n", BENCHES[i].name, "FAILED");
            failed = 1;
        } else {
            printf("%-34s %14.2f\n", BENCHES[i].name, ns);
        }
    }
    return failed;
}
