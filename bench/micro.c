// Micro-benchmarks for core primitives. Add one function per primitive and
// a row in BENCHES. Each returns nanoseconds per operation.
#include <stdio.h>

#include "base/base.h"
#include "core/array.h"
#include "core/autopair.h"
#include "core/base64.h"
#include "core/comment.h"
#include "core/fuzzy.h"
#include "core/grapheme.h"
#include "core/jump_label.h"
#include "core/layout.h"
#include "core/line_edit.h"
#include "core/line_history.h"
#include "core/number.h"
#include "core/markdown.h"
#include "core/motion.h"
#include "core/reflow.h"
#include "core/snippet.h"
#include "core/regex.h"
#include "core/rope.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/textobject.h"
#include "core/utf8.h"
#include "core/wrap.h"
#include "editor/diagnostics.h"
#include "editor/document.h"
#include "editor/editor.h"
#include "editor/theme.h"
#include "editor/view.h"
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
#include "term/encode.h"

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
static bool bench_picker_fill(Picker *picker, int items) {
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

static bool bench_picker_query(Picker *picker, const char *text, isize len) {
    line_edit_clear(&picker->query);
    return line_edit_insert(&picker->query, (Str){(const u8 *)text, len}) == CX_OK &&
           picker_filter(picker) == CX_OK;
}

// Matching all 50,000 against a whole query: what a key press costs when
// the query did not just grow (a backspace, a paste over). Per query.
static double bench_picker_filter(BenchCtx *ctx) {
    enum { N = 20 };
    static Picker picker;
    u64 start, end;
    int i;
    (void)ctx;
    if (!bench_picker_fill(&picker, 50000)) return -1.0;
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
    if (!bench_picker_fill(&picker, 200000)) return -1.0;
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
    if (!bench_picker_fill(&picker, 50000)) return -1.0;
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
    LanguageInfo c = {S_INIT("c"), S_INIT("c h"), {0}, {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0};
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
        if (file_walk(&ctx->perm, &ctx->scratch, S(BENCH_REPO_ROOT), 50000, false, NULL, NULL, &walk, NULL) != CX_OK) {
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

// Judging the unit of indentation of a source file, as each file load does.
// Per file.
static double bench_detect_indent(BenchCtx *ctx) {
    enum { N = 1000 };
    Rope r = bench_source(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"));
    u64 start, end;
    usize acc = 0;
    int i;
    if (r.len == 0) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        i32 indent;
        acc += text_detect_indent(r, &indent) ? (usize)indent + 1 : 0;
    }
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

// Finding where the trailing blanks of each line start, as saving with the
// trim setting on does. Per line.
static double bench_trailing_start(BenchCtx *ctx) {
    enum { N = 100 };
    Rope r = bench_source(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"));
    u64 start, end;
    usize acc = 0, lines = 0;
    int i;
    if (r.len == 0) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize at = 0;
        while (at < r.len) {
            acc += (usize)text_trailing_start(r, at);
            at = text_next_line_start(r, at);
            lines++;
        }
    }
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return (double)(end - start) / (double)lines;
}

// Encoding the text of a yank for the terminal's clipboard. Per input byte.
static double bench_base64(BenchCtx *ctx) {
    enum { N = 100, BYTES = 64 * 1024 };
    u64 start, end;
    StrBuf out;
    u8 *in;
    usize acc = 0;
    isize i;
    int run;
    arena_reset(&ctx->scratch);
    in = arena_push(&ctx->scratch, BYTES, 1);
    if (!in) return -1.0;
    for (i = 0; i < BYTES; i++) in[i] = (u8)(i * 31 + 7);
    strbuf_init(&out, &ctx->scratch);
    start = clock_now_ns();
    for (run = 0; run < N; run++) {
        strbuf_clear(&out);
        if (base64_encode((Str){in, BYTES}, &out) != CX_OK) return -1.0;
        acc += (usize)out.len;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / ((double)N * (double)BYTES);
}

// The partner of a bracket at the far end of the most text a frame looks
// through for it (VIEW_HIGHLIGHT_MAX_BYTES), as the worst frame does. Per byte.
static double bench_matching_bracket(BenchCtx *ctx) {
    enum { N = 20 };
    isize len = (isize)VIEW_HIGHLIGHT_MAX_BYTES, partner = 0;
    u8 *buf;
    Rope r;
    u64 start, end;
    int i;
    arena_reset(&ctx->scratch);
    buf = arena_push(&ctx->scratch, (usize)len, 1);
    if (!buf) return -1.0;
    memset(buf, 'x', (usize)len);
    buf[0] = '(';
    buf[len - 1] = ')';
    if (rope_from_str(&ctx->ropes, (Str){buf, len}, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (!textobject_matching_bracket(r, 0, 0, r.len, &partner)) return -1.0;
    }
    end = clock_now_ns();
    g_sink = (usize)partner;
    rope_release(&r);
    return (double)(end - start) / ((double)N * (double)len);
}

// The bracket a position is in, with none to be found, over the most text a
// frame looks through (VIEW_HIGHLIGHT_MAX_BYTES), as signature help does
// after each typed character. Per byte.
static double bench_open_before(BenchCtx *ctx) {
    enum { N = 20 };
    isize len = (isize)VIEW_HIGHLIGHT_MAX_BYTES, found = 0;
    u8 *buf;
    Rope r;
    u64 start, end;
    int i;
    arena_reset(&ctx->scratch);
    buf = arena_push(&ctx->scratch, (usize)len, 1);
    if (!buf) return -1.0;
    memset(buf, 'x', (usize)len);
    if (rope_from_str(&ctx->ropes, (Str){buf, len}, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (textobject_open_before(r, len, 0, '(', ')', &found)) return -1.0;
    }
    end = clock_now_ns();
    g_sink = (usize)found;
    rope_release(&r);
    return (double)(end - start) / ((double)N * (double)len);
}

// The offset of a signature's parameter along a 200-character label in
// UTF-16 units, some characters outside ASCII.
static double bench_units_to_bytes(BenchCtx *ctx) {
    enum { N = 100000 };
    StrBuf label;
    u64 start, end;
    isize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&label, &ctx->scratch);
    for (i = 0; i < 20; i++) {
        if (strbuf_append(&label, S("abc d\xC3\xA9" "f gh\xE6\x97\xA5")) != CX_OK) return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        acc += lsp_units_to_bytes(strbuf_str(&label), 180 + (i & 7), LSP_ENCODING_UTF16);
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
    return (double)(end - start) / (double)N;
}

// A needle that is only found at the end of 64 KB of text that nearly
// matches it all along. Per byte.
static double bench_str_find(BenchCtx *ctx) {
    enum { N = 200, BYTES = 64 * 1024 };
    u8 *buf;
    Str needle = S("aaaaaaab");
    u64 start, end;
    isize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    buf = arena_push(&ctx->scratch, BYTES, 1);
    if (!buf) return -1.0;
    memset(buf, 'a', BYTES);
    memcpy(buf + BYTES - needle.len, needle.ptr, (usize)needle.len);
    start = clock_now_ns();
    for (i = 0; i < N; i++) acc += str_find((Str){buf, BYTES - (i & 3)}, needle);
    end = clock_now_ns();
    g_sink = (usize)acc;
    return (double)(end - start) / ((double)N * (double)BYTES);
}

// Whether a file name ends in an extension, as language detection asks it.
static double bench_str_ends_with(BenchCtx *ctx) {
    enum { N = 1000000 };
    Str names[] = {S_INIT("src/editor/language_servers.c"), S_INIT("README.md"),
                   S_INIT("tests/editor/test_language_servers.c"), S_INIT("a.h")};
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) acc += str_ends_with(names[i & 3], S(".c")) ? 1U : 0U;
    end = clock_now_ns();
    g_sink = acc;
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

// Breaking a 64 KB line of prose into rows of 80 columns, as a frame with
// soft wrap does for each row it draws: the cost per row.
static double bench_wrap_rows(BenchCtx *ctx) {
    enum { N = 20 };
    StrBuf line;
    Rope text;
    u64 start, end;
    isize rows = 0;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&line, &ctx->scratch);
    while (line.len < (isize)KB(64)) {
        if (strbuf_append(&line, S("the quick brown fox jumps over\tthe lazy d\xC3\xB6g ")) != CX_OK) {
            return -1.0;
        }
    }
    if (rope_from_str(&ctx->ropes, strbuf_str(&line), &text) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize row = 0;
        i32 room = 80, continued = 80 - wrap_prefix(text, 0, 80, 4);
        while (wrap_row(text, row, text.len, room, 4, &row)) {
            room = continued;
            rows++;
        }
    }
    end = clock_now_ns();
    rope_release(&text);
    g_sink = (usize)rows;
    return rows > 0 ? (double)(end - start) / (double)rows : -1.0;
}

// Finding the number under a cursor in a line of code and adding one to it:
// what C-a costs per selection.
static double bench_number_add(BenchCtx *ctx) {
    enum { N = 100000 };
    Str line = S("    static const u32 table[] = {0x00ff, 0b1010, 1234567, -42};");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        isize from, to;
        Str sum;
        if (!number_find(line, 52, &from, &to)) return -1.0;
        if (number_add(&ctx->scratch, (Str){line.ptr + from, to - from}, 1, &sum) != CX_OK) {
            return -1.0;
        }
        acc += (usize)sum.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// Placing 16 windows, half side by side and half stacked, on a 200 by 60
// screen: what a frame, a click or a scrolling command with splits pays.
static double bench_layout_place(BenchCtx *ctx) {
    enum { N = 100000, WINDOWS = 16 };
    static Layout l;
    static LayoutRect rects[LAYOUT_NODES_MAX];
    i32 window = layout_init(&l), added, k;
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    for (k = 1; k < WINDOWS; k++) {
        if (layout_split(&l, window, k % 2 == 0, &added) != CX_OK) return -1.0;
        window = added;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        acc += layout_place(&l, (LayoutRect){0, 0, 200, 60}, 2, rects) ? 1U : 0U;
        acc += (usize)rects[window].width;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// Commenting out 50 lines of code with a line token and then with a block
// pair: what a toggle costs per call.
static double bench_comment_toggle(BenchCtx *ctx) {
    enum { N = 2000, LINES = 50 };
    Str line = S("    if (x > 0) { y = table[x] + 1; }\n");
    Rope text;
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    {
        RopeBuilder b;
        rope_builder_init(&b, &ctx->ropes);
        for (i = 0; i < LINES; i++) {
            if (rope_builder_append(&b, line) != CX_OK) {
                Status ignored = rope_builder_finish(&b, &text);
                (void)ignored;
                return -1.0;
            }
        }
        if (rope_builder_finish(&b, &text) != CX_OK) return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        TextEdits edits = {0};
        if (comment_toggle_lines(&ctx->scratch, text, 0, LINES - 1, S("//"), &edits) != CX_OK) {
            rope_release(&text);
            return -1.0;
        }
        acc += (usize)edits.len;
        edits = (TextEdits){0};
        if (comment_toggle_block(&ctx->scratch, text, 0, text.len, S("/*"), S("*/"), &edits) !=
            CX_OK) {
            rope_release(&text);
            return -1.0;
        }
        acc += (usize)edits.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    rope_release(&text);
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// Typing a short line with a word in the middle replaced: insert, move,
// delete by word. Per keystroke.
static double bench_line_edit(BenchCtx *ctx) {
    enum { N = 100000 };
    u8 buf[256];
    LineEdit e;
    Str word = S("word ");
    u64 start, end;
    int i;
    (void)ctx;
    line_edit_init(&e, buf, (isize)sizeof buf);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (line_edit_insert(&e, word) != CX_OK) return -1.0;
        if (i % 8 == 7) {
            line_edit_move(&e, LINE_EDIT_START);
            line_edit_move(&e, LINE_EDIT_END);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            line_edit_delete(&e, LINE_EDIT_WORD_BACK);
            (void)line_edit_fit(&e, 80);
        }
    }
    end = clock_now_ns();
    g_sink = (usize)e.len;
    return (double)(end - start) / (double)N;
}

// Adding a line to a full history, which drops the oldest, and reading one back.
static double bench_line_history(BenchCtx *ctx) {
    enum { N = 100000 };
    u8 buf[4096];
    LineHistory h;
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    line_history_init(&h, buf, (isize)sizeof buf);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        line_history_add(&h, S("set-language c"));
        line_history_add(&h, S("w"));
        acc += (usize)line_history_get(&h, h.count - 1).len;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)(N * 2);
}

// Per byte of a paragraph wrapped to 72 columns.
static double bench_reflow(BenchCtx *ctx) {
    enum { N = 2000 };
    Str para = S("The quick brown fox jumps over the lazy dog, again and again, until the "
                 "line is long enough that it has to be broken in several places.\n"
                 "A second paragraph follows, with tabs\tand  doubled spaces in it.\n");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        Str out;
        if (reflow_text(&ctx->scratch, para, 72, 4, S("\n"), &out) != CX_OK) return -1.0;
        acc += (usize)out.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)(N * para.len);
}

// Per byte of a hover answer whose code fences are dropped.
static double bench_markdown(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = S("```c\nint parse(const char *buffer, size_t length);\n```\n\n"
                 "Parses **length** bytes of `buffer`.\n\n- returns 0 on success\n"
                 "- returns -1 and sets `errno` otherwise\n");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        Str out;
        if (markdown_to_text(&ctx->scratch, text, &out) != CX_OK) return -1.0;
        acc += (usize)out.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)(N * text.len);
}

// Per byte of a completion's snippet parsed into its text and tab stops.
static double bench_snippet(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = S("for (${1:size_t} ${2:i} = ${3:0}; $2 < ${4:count}; $2++) {\n\t$0\n}\n"
                 "${1|printf,puts|}(\"${2:%s}\\\\n\", ${TM_SELECTED_TEXT:value});\n");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        Snippet out;
        if (snippet_parse(&ctx->scratch, text, &out) != CX_OK) return -1.0;
        acc += (usize)(out.text.len + out.count);
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)(N * text.len);
}

// Per byte of a pasted text whose LF line breaks become CRLF.
static double bench_convert_line_breaks(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = S("int main(void) {\n    return parse(buffer, length);\n}\n\n"
                 "static int count = 0; /* a line of ordinary length */\n");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        Str out;
        if (text_convert_line_breaks(&ctx->scratch, text, TEXT_LINE_ENDING_CRLF, &out) != CX_OK) {
            return -1.0;
        }
        acc += (usize)out.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)(N * text.len);
}

// Per word start found, over a screenful of source (a rope of 4 KB).
static double bench_word_starts(BenchCtx *ctx) {
    enum { N = 2000, CAP = 4096 };
    static const char line[] = "    return parse(buffer, length) + table[index_of(key)];\n";
    static u8 bytes[4096];
    static isize starts[CAP];
    Rope r;
    u64 start, end;
    usize acc = 0;
    isize len = 0;
    int i;
    while (len + (isize)sizeof line - 1 <= (isize)sizeof bytes) {
        memcpy(bytes + len, line, sizeof line - 1);
        len += (isize)sizeof line - 1;
    }
    if (rope_from_str(&ctx->ropes, (Str){bytes, len}, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) acc += (usize)motion_word_starts(r, 0, r.len, false, starts, CAP);
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return acc > 0 ? (double)(end - start) / (double)acc : -1.0;
}

// Per place labelled, for a screen's worth of places and the default alphabet.
static double bench_jump_labels(BenchCtx *ctx) {
    enum { N = 20000, PLACES = 600 };
    static isize places[PLACES];
    static JumpLabel labels[JUMP_LABEL_MAX];
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    for (i = 0; i < PLACES; i++) places[i] = i * 7;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        acc += (usize)jump_label_assign(places, PLACES, (isize)(i % PLACES) * 7,
                                        S(JUMP_LABEL_ALPHABET_DEFAULT), labels);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)((usize)N * PLACES);
}

// One typed character against its neighbours.
static double bench_autopair(BenchCtx *ctx) {
    enum { N = 1000000 };
    static const u32 typed[] = {'(', ')', '"', 'a', '[', '\'', '{', '}'};
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        u32 c = typed[i % (int)ARRAY_COUNT(typed)];
        AutoPairAction action = autopair_typed('a', c, ')');
        acc += (usize)action + (usize)autopair_closer(c);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// An 80x24 screen of syntax-coloured text, one line retyped between frames:
// the work of deciding what to send, alternating between two such screens.
static double bench_encode_frame(BenchCtx *ctx) {
    enum { N = 20000, W = 80, H = 24 };
    static const char *const LINES[2] = {"static int count = parse(buffer, length);",
                                         "static int total = 0;"};
    const TermCaps caps = {COLOR_LEVEL_TRUE, true, false, COLOR_DEFAULT};
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0};
    const Style keyword = {color_rgb(198, 120, 221), COLOR_DEFAULT, ATTR_BOLD};
    Grid grids[2];
    StrBuf out;
    u64 start, end;
    usize acc = 0;
    int i, row, g;
    arena_reset(&ctx->scratch);
    strbuf_init(&out, &ctx->scratch);
    for (g = 0; g < 2; g++) {
        if (grid_init(&grids[g], &ctx->scratch, W, H) != CX_OK) return -1.0;
        for (row = 0; row < H; row++) {
            Str line = str_from_cstr(row == 10 ? LINES[g] : LINES[0]);
            if (grid_put_text(&grids[g], 4, row, line, plain, NULL) != CX_OK ||
                grid_put_text(&grids[g], 4, row, S("static int"), keyword, NULL) != CX_OK) {
                return -1.0;
            }
        }
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        strbuf_clear(&out);
        if (term_encode_frame(&grids[i % 2], &grids[1 - i % 2], &caps, &out) != CX_OK) return -1.0;
        acc += (usize)out.len;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// --- Per-frame work that grows with the document -----------------------------------

// One frame of 80x24 drawn 90,000 lines down a document of 100,000 lines
// with a cursor on each: what the view costs before it reaches the cursors
// that are on screen.
static double bench_view_many_selections(BenchCtx *ctx) {
    enum { N = 200, LINES = 100000, TOP = 90000, W = 80, H = 24 };
    static const Str LINE = S_INIT("x = 1;\n");
    static Document d;
    const Theme theme = theme_default();
    const ViewOptions options = {.tab_width = 4};
    View view = {.top_line = TOP};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Range *ranges;
    StrBuf text;
    Grid grid;
    u64 start, end;
    double ns;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    ranges = arena_push(&ctx->scratch, (usize)LINES * sizeof *ranges, 8);
    if (!ranges) return -1.0;
    for (i = 0; i < LINES; i++) {
        if (strbuf_append(&text, LINE) != CX_OK) return -1.0;
        ranges[i] = range_point((isize)i * LINE.len + 2);
    }
    if (selection_from_ranges(&ctx->scratch, ranges, LINES, 0, &sel) != CX_OK ||
        grid_init(&grid, &ctx->scratch, W, H) != CX_OK ||
        document_init(&d, &ctx->ropes, MB(1), 0) != CX_OK) {
        return -1.0;
    }
    rope_release(&d.text);
    if (rope_from_str(&ctx->ropes, (Str){text.ptr, text.len}, &d.text) != CX_OK) {
        document_destroy(&d);
        return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        if (view_render(&view, &d, &sel, &theme, &ctx->perm, options, &grid, 0, 0, W, H, &cursor,
                        &highlight) != CX_OK) {
            document_destroy(&d);
            return -1.0;
        }
        arena_rewind(mark);
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
    document_destroy(&d);
    return ns;
}

// How bench_view_long_line draws its frames.
typedef enum BenchLongLine {
    BENCH_LONG_AT_END,        // the cursor at the line's end
    BENCH_LONG_AT_END_WRAP,   // the same, with soft wrap
    BENCH_LONG_TYPING,        // a character typed at the line's end before each frame
    BENCH_LONG_COLOUR_START,  // in C, the cursor at the line's start
    BENCH_LONG_COLOUR_WRAP,   // in C, the cursor at the line's end, with soft wrap
    BENCH_LONG_MOVE_WRAP      // with soft wrap, the cursor in the middle, moved a row up and down
} BenchLongLine;

// A frame of 100x30 of a document that is one line of 1 MB ("x = 1; " over
// and over): scrolled to the cursor, then drawn, as the editor does. Per
// frame, after the first. With BENCH_LONG_MOVE_WRAP, per move of the cursor
// by a row (wrap_move, as j and k under soft wrap do), the frame's scroll
// included and its drawing not.
static double bench_view_long_line(BenchCtx *ctx, BenchLongLine how) {
    enum { N = 100, W = 100, H = 30, REPEAT = MB(1) / 7 };
    static Document d;
    const Theme theme = theme_default();
    bool wrap = how == BENCH_LONG_AT_END_WRAP || how == BENCH_LONG_COLOUR_WRAP ||
                how == BENCH_LONG_MOVE_WRAP;
    bool colour = how == BENCH_LONG_COLOUR_START || how == BENCH_LONG_COLOUR_WRAP;
    ViewOptions options = {.tab_width = 4, .wrap = wrap};
    View view = {.top_line = 0};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Range range;
    StrBuf text;
    Grid grid;
    Language *c = NULL;
    Languages *languages = colour ? bench_languages(ctx, &c) : NULL;
    u64 start, end;
    double ns = -1.0;
    int i;
    if (colour && !languages) return -1.0;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    for (i = 0; i < REPEAT; i++) {
        if (strbuf_append(&text, S("x = 1; ")) != CX_OK) return -1.0;
    }
    if (grid_init(&grid, &ctx->scratch, W, H) != CX_OK ||
        document_init(&d, &ctx->ropes, MB(64), 0) != CX_OK) {
        return -1.0;
    }
    rope_release(&d.text);
    range = range_point(how == BENCH_LONG_COLOUR_START  ? 0
                        : how == BENCH_LONG_MOVE_WRAP ? text.len / 2
                                                      : text.len);
    if (rope_from_str(&ctx->ropes, (Str){text.ptr, text.len}, &d.text) != CX_OK ||
        selection_from_ranges(&ctx->scratch, &range, 1, 0, &sel) != CX_OK ||
        document_set_selection(&d, &sel) != CX_OK) {
        goto done;
    }
    if (colour) {
        document_set_language(&d, c);
        if (syntax_update(&d.syntax, languages, &ctx->scratch, d.text, 60000, NULL, NULL) !=
            CX_OK) {
            goto done;
        }
    }
    // The first frame, as when the line is first shown, is reported apart.
    start = clock_now_ns();
    for (i = 0; i <= N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        if (i == 1) {
            fprintf(stderr, "  (first frame %.2f ms)\n", (double)(clock_now_ns() - start) / 1e6);
            start = clock_now_ns();
        }
        if (how == BENCH_LONG_TYPING) {
            TextEdit edit = {d.text.len, d.text.len, S("x")};
            Transaction t = {{0}, {0}};
            if (changeset_from_edits(&ctx->perm, d.text.len, &edit, 1, &t.changes) != CX_OK ||
                document_apply(&d, &t) != CX_OK) {
                goto done;
            }
        }
        range = selection_primary(&d.selection);
        view_scroll_to(&view, &d, range.head, W, H, options.tab_width, 5, wrap);
        if (how == BENCH_LONG_MOVE_WRAP) {
            i32 wrap_at = view_wrap_width(d.text, W);
            isize goal = -1;
            range = range_point(view_wrap_move(&view, &d, range.head, i % 2 ? 1 : -1, wrap_at,
                                               options.tab_width, &goal));
            if (selection_from_ranges(&ctx->perm, &range, 1, 0, &sel) != CX_OK ||
                document_set_selection(&d, &sel) != CX_OK) {
                goto done;
            }
            arena_rewind(mark);
            continue;
        }
        if (view_render(&view, &d, &d.selection, &theme, &ctx->perm, options, &grid, 0, 0, W, H,
                        &cursor, &highlight) != CX_OK ||
            highlight != CX_OK) {
            goto done;
        }
        arena_rewind(mark);
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    document_destroy(&d);
    return ns;
}
static double bench_view_long_line_end(BenchCtx *ctx) {
    return bench_view_long_line(ctx, BENCH_LONG_AT_END);
}
static double bench_view_long_line_end_wrap(BenchCtx *ctx) {
    return bench_view_long_line(ctx, BENCH_LONG_AT_END_WRAP);
}
static double bench_view_long_line_typing(BenchCtx *ctx) {
    return bench_view_long_line(ctx, BENCH_LONG_TYPING);
}
static double bench_view_long_line_colour(BenchCtx *ctx) {
    return bench_view_long_line(ctx, BENCH_LONG_COLOUR_START);
}
static double bench_view_long_line_colour_wrap(BenchCtx *ctx) {
    return bench_view_long_line(ctx, BENCH_LONG_COLOUR_WRAP);
}
static double bench_view_long_line_move_wrap(BenchCtx *ctx) {
    return bench_view_long_line(ctx, BENCH_LONG_MOVE_WRAP);
}

// The worst diagnostic of one row, among 100,000 diagnostics one to a line,
// for the rows of a screen 90,000 lines down. Per row.
static double bench_diagnostics_row(BenchCtx *ctx) {
    enum { N = 20000, COUNT = 100000, TOP = 90000, H = 24, LINE = 7 };
    static Diagnostics diagnostics;
    Diagnostic *items;
    u64 start, end;
    usize acc = 0;
    int i, row;
    arena_reset(&ctx->scratch);
    items = arena_push(&ctx->scratch, (usize)COUNT * sizeof *items, 8);
    if (!items) return -1.0;
    for (i = 0; i < COUNT; i++) {
        items[i] = (Diagnostic){
            .from = i * LINE, .to = i * LINE + 3, .severity = (DiagnosticSeverity)(i % 4)};
    }
    if (diagnostics_set(&diagnostics, items, COUNT, COUNT * LINE) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        for (row = 0; row < H; row++) {
            isize from = (TOP + row) * LINE;
            DiagnosticSeverity worst = diagnostics_worst_in(&diagnostics, from, from + LINE);
            acc += (usize)worst;
        }
    }
    end = clock_now_ns();
    diagnostics_destroy(&diagnostics);
    g_sink = acc;
    return (double)(end - start) / ((double)N * H);
}

// The URI a language server knows a buffer by, asked for once a frame by
// each open buffer. Per call.
static double bench_document_uri(BenchCtx *ctx) {
    enum { N = 20000 };
    static Document d;
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    if (document_init(&d, &ctx->ropes, MB(1), 0) != CX_OK ||
        document_set_path(&d, S("src/editor/view.c")) != CX_OK) {
        return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        Str uri;
        ArenaMark mark = arena_mark(&ctx->scratch);
        if (document_uri(&d, &ctx->scratch, &uri) != CX_OK) {
            document_destroy(&d);
            return -1.0;
        }
        acc += (usize)uri.len;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    document_destroy(&d);
    g_sink = acc;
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
    {"text_detect_indent, command.c", bench_detect_indent},
    {"text_trailing_start, command.c (per line)", bench_trailing_start},
    {"base64_encode 64 KiB (per byte)", bench_base64},
    {"matching bracket, 256 KB apart (per byte)", bench_matching_bracket},
    {"open bracket before, none, 256 KB (per byte)", bench_open_before},
    {"lsp_units_to_bytes, UTF-16, 200 cols", bench_units_to_bytes},
    {"str_find, 64 KB, near misses (per byte)", bench_str_find},
    {"str_ends_with, file names", bench_str_ends_with},
    {"editor_init (keymaps, document)", bench_editor_init},
    {"config load, typical file", bench_config_load},
    {"health_probe (PATH walk)", bench_health_probe},
    {"lsp frame, 1 KB messages, per message", bench_lsp_frame},
    {"lsp position <-> offset, UTF-16, 200 cols", bench_lsp_position},
    {"soft wrap, 64 KB line, 80 cols (per row)", bench_wrap_rows},
    {"number find + add one", bench_number_add},
    {"layout place, 16 windows", bench_layout_place},
    {"comment toggle, 50 lines, both", bench_comment_toggle},
    {"line edit insert/move/delete", bench_line_edit},
    {"line history add + get", bench_line_history},
    {"reflow to 72 columns (per byte)", bench_reflow},
    {"markdown_to_text, hover answer (per byte)", bench_markdown},
    {"snippet_parse, completion snippet (per byte)", bench_snippet},
    {"line breaks LF -> CRLF (per byte)", bench_convert_line_breaks},
    {"autopair typed + closer", bench_autopair},
    {"motion word starts", bench_word_starts},
    {"jump label assign", bench_jump_labels},
    {"encode frame, 80x24, one line", bench_encode_frame},
    {"view frame, 100000 selections", bench_view_many_selections},
    {"view frame, 1 MB line, at end", bench_view_long_line_end},
    {"view frame, 1 MB line, at end, wrap", bench_view_long_line_end_wrap},
    {"view frame, 1 MB line, typing at end", bench_view_long_line_typing},
    {"view frame, 1 MB C line, at start", bench_view_long_line_colour},
    {"view frame, 1 MB C line, at end, wrap", bench_view_long_line_colour_wrap},
    {"j/k under soft wrap, 1 MB line (per move)", bench_view_long_line_move_wrap},
    {"diagnostics worst in row, 100000", bench_diagnostics_row},
    {"document uri, per buffer per frame", bench_document_uri},
};

int main(void) {
    static BenchCtx ctx;
    usize i;
    int failed = 0;
    if (arena_init(&ctx.perm, MB(64)) != CX_OK || arena_init(&ctx.scratch, GB(1)) != CX_OK ||
        arena_init(&ctx.rope_nodes, GB(1)) != CX_OK) {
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
