// Micro-benchmarks for core primitives. Add one function per primitive and
// a row in BENCHES. Each returns nanoseconds per operation.
#include <stdio.h>
#include <stdlib.h>

#include "base/base.h"
#include "core/array.h"
#include "core/autopair.h"
#include "core/base64.h"
#include "core/bitset.h"
#include "core/column_index.h"
#include "core/comment.h"
#include "core/date.h"
#include "core/editorconfig.h"
#include "core/diff.h"
#include "core/fuzzy.h"
#include "core/glob.h"
#include "core/grapheme.h"
#include "core/hashmap.h"
#include "core/history_log.h"
#include "core/jump_label.h"
#include "core/key.h"
#include "core/layout.h"
#include "core/line_edit.h"
#include "core/line_history.h"
#include "core/number.h"
#include "core/nvim_parsers.h"
#include "core/path.h"
#include "core/markdown.h"
#include "core/motion.h"
#include "core/reflow.h"
#include "core/substitute.h"
#include "core/snippet.h"
#include "core/encoding.h"
#include "core/regex.h"
#include "core/rope.h"
#include "core/str.h"
#include "core/str_id.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/textobject.h"
#include "core/utf8.h"
#include "core/wrap.h"
#include "editor/command.h"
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
#include "lsp/tokens.h"
#include "mem/arena.h"
#include "mem/heap.h"
#include "mem/pool.h"
#include "platform/file.h"
#include "platform/job.h"
#include "platform/loop.h"
#include "plugin/interp.h"
#include "plugin/plugins.h"
#include "port/clock.h"
#include "syntax/locals.h"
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

// Columns as the editor counts them by default: tabs of 4, ambiguous narrow.
static const TextColumns BENCH_TAB4 = {4, false};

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

// A block taken from a heap and given back: the free list of one class.
static double bench_heap_alloc_free(BenchCtx *ctx) {
    enum { N = 1000000 };
    Heap heap;
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    heap_init(&heap, &ctx->scratch, MB(1));
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        void *p = heap_resize(&heap, NULL, 0, 64);
        if (!p) return -1.0;
        acc += (usize)p;
        heap_resize(&heap, p, 64, 0);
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

// Adding 64K string keys and looking each up again: per operation.
static double bench_hashmap_str(BenchCtx *ctx) {
    enum { N = 65536, KEY = 12 };
    HashMap m;
    u8 *keys;
    u64 start, end;
    isize i, v, acc = 0;
    arena_reset(&ctx->scratch);
    keys = arena_push(&ctx->scratch, (usize)N * KEY, 1);
    if (!keys) return -1.0;
    for (i = 0; i < N; i++) {
        isize k = i * 2654435761U % 4294967291U;
        (void)snprintf((char *)keys + i * KEY, KEY, "key%08x", (unsigned)k);
    }
    hashmap_init(&m, HASHMAP_STR);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (hashmap_put(&ctx->scratch, &m, hashkey_str((Str){keys + i * KEY, KEY - 1}), i) != CX_OK) {
            return -1.0;
        }
    }
    for (i = 0; i < N; i++) {
        if (!hashmap_get(&m, hashkey_str((Str){keys + i * KEY, KEY - 1}), &v)) return -1.0;
        acc += v;
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
    return (double)(end - start) / ((double)N * 2.0);
}

// The same with integer keys.
static double bench_hashmap_int(BenchCtx *ctx) {
    enum { N = 65536 };
    HashMap m;
    u64 start, end;
    isize i, v, acc = 0;
    arena_reset(&ctx->scratch);
    hashmap_init(&m, HASHMAP_INT);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (hashmap_put(&ctx->scratch, &m, hashkey_int((u64)i * 64), i) != CX_OK) return -1.0;
    }
    for (i = 0; i < N; i++) {
        if (!hashmap_get(&m, hashkey_int((u64)i * 64), &v)) return -1.0;
        acc += v;
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
    return (double)(end - start) / ((double)N * 2.0);
}

// Interning words that are already in a table of 4096: per call.
static double bench_str_id_intern(BenchCtx *ctx) {
    enum { WORDS = 4096, N = 1000000, KEY = 8 };
    StrIdTable t;
    u8 *words;
    u64 start, end;
    isize i;
    usize acc = 0;
    arena_reset(&ctx->scratch);
    words = arena_push(&ctx->scratch, (usize)WORDS * KEY, 1);
    if (!words) return -1.0;
    str_id_init(&t, &ctx->scratch);
    for (i = 0; i < WORDS; i++) {
        StrId id;
        u8 *word = words + i * KEY;
        isize digit, rest = i;
        word[0] = 'w';
        for (digit = KEY - 2; digit >= 1; digit--, rest /= 10) word[digit] = (u8)('0' + rest % 10);
        word[KEY - 1] = 0;
        if (str_id_intern(&t, (Str){words + i * KEY, KEY - 1}, &id) != CX_OK) return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        StrId id;
        isize w = i % WORDS;
        if (str_id_intern(&t, (Str){words + w * KEY, KEY - 1}, &id) != CX_OK) return -1.0;
        acc += id;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// Setting a bit and testing another in a set of 64K: per pair.
static double bench_bitset(BenchCtx *ctx) {
    enum { BITS = 65536, N = 4000000 };
    Bitset s;
    u64 start, end;
    isize i, acc = 0;
    arena_reset(&ctx->scratch);
    if (bitset_init(&ctx->scratch, BITS, &s) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        bitset_set(&s, (i * 40503) % BITS);
        acc += bitset_test(&s, (i * 9973) % BITS);
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
    return (double)(end - start) / (double)N;
}

// Walking the comma-separated pieces of a line: per piece.
static double bench_str_split(BenchCtx *ctx) {
    enum { N = 200000 };
    Str line = S("alpha,beta,gamma,,delta,epsilon,zeta,eta,theta,iota,kappa,lambda");
    u64 start, end;
    isize i, pieces = 0, acc = 0;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        StrSplit it = str_split(line, S(","));
        Str piece;
        while (str_split_next(&it, &piece)) {
            pieces++;
            acc += piece.len;
        }
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
    return (double)(end - start) / (double)pieces;
}

// Reading a 19-digit decimal number and writing it out again: per pair.
static double bench_number_parse_format(BenchCtx *ctx) {
    enum { N = 1000000 };
    u64 start, end;
    isize i, acc = 0;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        u8 buf[NUMBER_FORMAT_MAX];
        i64 v;
        if (number_parse_i64(S("-1234567890123456789"), &v) != CX_OK) return -1.0;
        acc += number_format_i64(v + i, buf);
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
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

// grapheme_str_width as a ScanFn, with ambiguous characters narrow.
static isize str_width_narrow(Str s) {
    return grapheme_str_width(s, false);
}

static double bench_utf8_count_ascii(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_ASCII, utf8_count);
}

static double bench_grapheme_width_ascii(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_ASCII, str_width_narrow);
}

#define BENCH_TEXT_MIXED S("na\xC3\xAF" "ve \xE2\x82\xAC 12 \xE6\x97\xA5\xE6\x9C\xAC " \
                                  "\xF0\x9F\x98\x80 caf\xC3\xA9 ")

static double bench_utf8_count_mixed(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_MIXED, utf8_count);
}

static double bench_grapheme_width_mixed(BenchCtx *ctx) {
    return bench_scan(ctx, BENCH_TEXT_MIXED, str_width_narrow);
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

// Finding the last of three hundred entries in nvim-treesitter's list of
// grammars, as large as the real one (about 60 KB).
static double bench_nvim_parsers_find(BenchCtx *ctx) {
    enum { ENTRIES = 300, N = 200 };
    ArenaMark mark = arena_mark(&ctx->scratch);
    StrBuf list;
    Str text;
    NvimParser found;
    u64 start, end;
    int i;
    strbuf_init(&list, &ctx->scratch);
    for (i = 0; i < ENTRIES; i++) {
        char entry[256];
        int n = snprintf(entry, sizeof entry,
                         "  lang%d = {\n    install_info = {\n      revision = '%040d',\n"
                         "      url = 'https://github.com/example/tree-sitter-lang%d',\n    },\n"
                         "    tier = 2,\n  },\n",
                         i, i, i);
        if (n < 0 || strbuf_append(&list, (Str){(const u8 *)entry, (isize)n}) != CX_OK) return -1.0;
    }
    text = strbuf_str(&list);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (!nvim_parsers_find(text, S("lang299"), &found)) return -1.0;
        g_sink = (usize)found.url.len;
    }
    end = clock_now_ns();
    arena_rewind(mark);
    return (double)(end - start) / (double)N;
}

// Making a Lua pattern of the size highlight queries use into one of ours.
static double bench_regex_from_lua(BenchCtx *ctx) {
    enum { N = 20000 };
    ArenaMark mark = arena_mark(&ctx->scratch);
    u64 start, end;
    int i;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        StrBuf out;
        arena_rewind(mark);
        strbuf_init(&out, &ctx->scratch);
        if (regex_from_lua_pattern(&out, S("^_*[A-Z][A-Z%d_]*$")) != CX_OK) return -1.0;
    }
    end = clock_now_ns();
    arena_rewind(mark);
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

// What a search of a 4 MiB document costs, per byte: with `every`, walking
// every match of `pattern` from the top (as a backward search does), else
// finding none. With `copy` the document is copied out first and searched
// as one string, as searching did before RegexScan; otherwise RegexScan
// searches the rope.
static double bench_regex_document(BenchCtx *ctx, Str pattern, bool every, bool copy) {
    Str text = bench_rope_text(ctx), flat = {0};
    ArenaMark mark;
    Regex re;
    RegexScan scan;
    Rope r;
    bool found = true;
    isize at = 0, from = 0, to = 0, matches = 0;
    Status st = CX_OK;
    u64 start, end;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    if (regex_compile(pattern, REGEX_SMART_CASE, &re, NULL) != CX_OK) return -1.0;
    mark = arena_mark(&ctx->scratch);
    start = clock_now_ns();
    if (copy) st = rope_to_str(&ctx->scratch, r, &flat);
    regex_scan_init(&scan, &re, &ctx->scratch, r, REGEX_SCAN_WINDOW);
    while (st == CX_OK && found) {
        st = copy ? regex_find(&re, flat, at, &found, &from, &to)
                  : regex_scan_find(&scan, 0, r.len, at, &found, &from, &to);
        matches += found;
        at = to;
        found = found && every;
    }
    end = clock_now_ns();
    g_sink = (usize)matches;
    arena_rewind(mark);
    regex_destroy(&re);
    rope_release(&r);
    if (st != CX_OK || (matches > 0) != every) return -1.0;
    return (double)(end - start) / (double)text.len;
}

static double bench_regex_document_copied(BenchCtx *ctx) {
    return bench_regex_document(ctx, S("xyzzy plugh"), false, true);
}

static double bench_regex_document_rope(BenchCtx *ctx) {
    return bench_regex_document(ctx, S("xyzzy plugh"), false, false);
}

static double bench_regex_every_copied(BenchCtx *ctx) {
    return bench_regex_document(ctx, S("\\w+"), true, true);
}

static double bench_regex_every_rope(BenchCtx *ctx) {
    return bench_regex_document(ctx, S("\\w+"), true, false);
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

static double bench_glob_match_path(BenchCtx *ctx) {
    enum { N = 200000 };
    Str text = S("src/editor/some_directory/another_one/command_palette.c");
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        i32 score;
        if (!glob_match_path(S("*.{c,h}"), text, &score, NULL)) return -1.0;
        acc += (usize)(score + 1);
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
    LanguageInfo c = {S_INIT("c"), S_INIT("c h"), {0}, {0}, {0}, NULL, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0, {0}, 0, 0, 0, {0}, 0, {0}, {0}, {0}};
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

// Reading the list of languages that comes with the program (languages.toml)
// into a Languages: what the first frame of a file waits for, to lay the file
// out as its language says. Per read.
static double bench_languages_read(BenchCtx *ctx) {
    enum { N = 50 };
    static Languages languages;
    LanguagesFileReport report = {0};
    u64 start, end;
    int i;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        languages_init(&languages);
        if (languages_add_runtime_dir(&languages, S(BENCH_RUNTIME_DIR)) != CX_OK ||
            languages_file_load(&languages, &ctx->scratch, &report) != CX_OK ||
            report.problems != 0) {
            return -1.0;
        }
        languages_destroy(&languages);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

static void bench_stop_loop(void *user) {
    loop_stop(user);
}

// Opening a small C file in an editor with an event loop, C not loaded yet,
// up to the first frame drawn: what the first file of a language waits for.
// The time until the frame with colour is reported apart. Per open.
static double bench_first_frame_unloaded(BenchCtx *ctx) {
    enum { N = 5, W = 100, H = 30 };
    static Editor editor;
    Err err = {0};
    Arena loop_arena;
    Loop *loop = NULL;
    Grid grid;
    ViewCursor cursor;
    u64 total = 0, colour = 0, start;
    int i, k;
    if (arena_init(&loop_arena, MB(4)) != CX_OK) return -1.0;
    for (i = 0; i < N; i++) {
        arena_reset(&ctx->perm);
        arena_reset(&ctx->scratch);
        arena_reset(&loop_arena);
        if (loop_create(&loop_arena, &loop, &err) != CX_OK ||
            editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) {
            return -1.0;
        }
        editor_attach_loop(&editor, loop, bench_stop_loop, loop);
        editor_resize(&editor, W, H);
        if (editor_add_runtime_dir(&editor, S(BENCH_RUNTIME_DIR)) != CX_OK ||
            grid_init(&grid, &ctx->perm, W, H) != CX_OK) {
            return -1.0;
        }
        start = clock_now_ns();
        if (editor_open(&editor, S(BENCH_REPO_ROOT "/src/core/str.c"), &err) != CX_OK ||
            editor_render(&editor, &grid, &cursor) != CX_OK) {
            return -1.0;
        }
        total += clock_now_ns() - start;
        for (k = 0; k < 10 && !syntax_is_current(&editor.doc->syntax); k++) {
            if (loop_run(loop) != CX_OK || editor_render(&editor, &grid, &cursor) != CX_OK) {
                return -1.0;
            }
        }
        if (!syntax_is_current(&editor.doc->syntax)) return -1.0;
        colour += clock_now_ns() - start;
        editor_destroy(&editor);
        if (loop_run(loop) != CX_OK) return -1.0;
        loop_destroy(loop);
    }
    arena_destroy(&loop_arena);
    fprintf(stderr, "  (frame with colour %.2f ms)\n", (double)colour / (double)N / 1e6);
    return (double)total / (double)N;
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
// what highlighting adds to a frame. Per frame. With `fresh`, the range
// moves by a byte each time, so that nothing is kept from the frame before:
// what a frame after an edit or a scroll costs.
static double bench_highlight_lines(BenchCtx *ctx, bool fresh) {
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
        isize shift = fresh ? i % 2 : 0;
        if (syntax_highlight(&s, &ctx->scratch, text, from + shift, to, &scopes) != CX_OK ||
            !scopes) {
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
static double bench_highlight(BenchCtx *ctx) { return bench_highlight_lines(ctx, false); }
static double bench_highlight_fresh(BenchCtx *ctx) { return bench_highlight_lines(ctx, true); }

// Colouring twenty lines (a screenful of brackets) from the middle of an
// expression 800 parentheses deep, 40 to a line, with the brackets drawn by
// depth or not; the range moves by a byte each time so that nothing is kept.
// Per frame.
static double bench_rainbow_lines(BenchCtx *ctx, bool rainbow) {
    enum { N = 200, DEPTH = 800, PER_LINE = 40, LINES = 20 };
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    RopeBuilder builder;
    Rope text;
    Syntax s;
    Status st;
    isize from, to;
    u64 start, end;
    usize acc = 0;
    int i;
    if (!languages) return -1.0;
    rope_builder_init(&builder, &ctx->ropes);
    st = rope_builder_append(&builder, S("int x = "));
    for (i = 0; i < DEPTH && st == CX_OK; i++) {
        st = rope_builder_append(&builder, S("("));
        if (st == CX_OK && i % PER_LINE == PER_LINE - 1) st = rope_builder_append(&builder, S("\n"));
    }
    for (i = 0; i < DEPTH && st == CX_OK; i++) st = rope_builder_append(&builder, S(")"));
    if (st == CX_OK) st = rope_builder_append(&builder, S(";\n"));
    if (st != CX_OK || rope_builder_finish(&builder, &text) != CX_OK) return -1.0;
    syntax_init(&s, c);
    s.rainbow = rainbow;
    if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK) return -1.0;
    from = rope_line_to_byte(text, 5);
    to = rope_line_to_byte(text, 5 + LINES);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        u8 *scopes;
        if (syntax_highlight(&s, &ctx->scratch, text, from + i % 2, to, &scopes) != CX_OK ||
            !scopes) {
            return -1.0;
        }
        acc += scopes[(to - from) / 2];
        arena_rewind(mark);
    }
    end = clock_now_ns();
    g_sink = acc;
    syntax_destroy(&s);
    rope_release(&text);
    return (double)(end - start) / (double)N;
}
static double bench_rainbow_off(BenchCtx *ctx) { return bench_rainbow_lines(ctx, false); }
static double bench_rainbow_on(BenchCtx *ctx) { return bench_rainbow_lines(ctx, true); }

// Where a name in the middle of command.c is defined, from its tree and the
// C locals query, with no language server: what `g d` costs there. The
// whole file (it is under LOCALS_REACH) is looked at. Per lookup.
static double bench_locals_definition(BenchCtx *ctx) {
    enum { N = 20 };
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    Rope text = bench_source(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"));
    Syntax s;
    Str flat;
    isize at;
    u64 start, end;
    usize acc = 0;
    int i;
    if (!languages || text.len == 0 || !c->locals ||
        rope_to_str(&ctx->scratch, text, &flat) != CX_OK) {
        return -1.0;
    }
    at = str_find((Str){flat.ptr + flat.len / 2, flat.len - flat.len / 2}, S("ed->"));
    if (at < 0) return -1.0;
    at += flat.len / 2;
    syntax_init(&s, c);
    if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        SyntaxSpan def = {0};
        bool found = false;
        if (locals_definition(&s, &ctx->scratch, text, at, &found, &def) != CX_OK || !found) {
            return -1.0;
        }
        acc += (usize)def.from;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    g_sink = acc;
    syntax_destroy(&s);
    rope_release(&text);
    return (double)(end - start) / (double)N;
}

// A character typed in a C file of 2000 lines, each with C in a string
// (bench/layers has the query that says so), then the tree and its 2000
// layers brought up to date and fifty lines from the middle coloured: what
// a key press costs where text is in another language. Per key.
static double bench_layers_frame(BenchCtx *ctx) {
    enum { N = 100, LINES = 2000, SHOWN = 50 };
    static Languages languages;
    Language *c;
    RopeBuilder builder;
    Rope text;
    Syntax s;
    Status st = CX_OK;
    isize from, to;
    u64 total = 0;
    usize acc = 0;
    int i;

    languages_init(&languages);
    if (!bench_languages_add(&languages) ||
        languages_add_runtime_dir(&languages, S(BENCH_REPO_ROOT "/bench/layers")) != CX_OK ||
        languages_add_runtime_dir(&languages, S(BENCH_RUNTIME_DIR)) != CX_OK) {
        return -1.0;
    }
    c = languages_by_name(&languages, S("c"));
    rope_builder_init(&builder, &ctx->ropes);
    for (i = 0; i < LINES && st == CX_OK; i++) {
        st = rope_builder_append(&builder, S("void f(void) { c(\"int a = b + 1; return a;\"); }\n"));
    }
    if (st != CX_OK || rope_builder_finish(&builder, &text) != CX_OK) return -1.0;
    syntax_init(&s, c);
    if (syntax_update(&s, &languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK ||
        s.layer_count != LINES) {
        return -1.0;
    }
    from = rope_line_to_byte(text, LINES / 2);
    to = rope_line_to_byte(text, LINES / 2 + SHOWN);
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        TextEdit edit = {from + 30, from + 30, S_INIT("x")};
        ChangeSet cs;
        Rope next;
        u8 *scopes;
        u64 start;
        if (changeset_from_edits(&ctx->scratch, text.len, &edit, 1, &cs) != CX_OK ||
            changeset_apply(&cs, text, &next) != CX_OK) {
            return -1.0;
        }
        start = clock_now_ns();
        syntax_edit(&s, text, &cs);
        if (syntax_update(&s, &languages, &ctx->scratch, next, 60000, NULL, NULL) != CX_OK ||
            syntax_highlight(&s, &ctx->scratch, next, from, to, &scopes) != CX_OK || !scopes) {
            return -1.0;
        }
        total += clock_now_ns() - start;
        acc += scopes[(to - from) / 2];
        rope_release(&text);
        text = next;
        arena_rewind(mark);
    }
    g_sink = acc;
    syntax_destroy(&s);
    rope_release(&text);
    languages_destroy(&languages);
    return (double)total / (double)N;
}

// The innermost pair of brackets around the middle of a generated parser
// (four megabytes, most of it tables), from its tree: what "m i m" or "m m"
// costs in a large file. Per lookup.
static double bench_tree_pair(BenchCtx *ctx) {
    enum { N = 200 };
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    Rope text = bench_source(ctx, S(BENCH_REPO_ROOT "/third_party/grammars/c/src/parser.c"));
    Syntax s;
    isize at, open = 0, close = 0;
    u64 start, end;
    int i;
    if (!languages || text.len == 0) return -1.0;
    syntax_init(&s, c);
    if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK) return -1.0;
    at = text.len / 2;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (!syntax_pair(&s, text, at, at + 1, 0, 0, &open, &close)) return -1.0;
    }
    end = clock_now_ns();
    g_sink = (usize)(close - open);
    syntax_destroy(&s);
    rope_release(&text);
    return (double)(end - start) / (double)N;
}

// Jumping across a 10 MB C file and bringing its windowed syntax tree up to
// date and highlighting the visible screen. Per jump.
static double bench_syntax_windowed_jump(BenchCtx *ctx) {
    enum { N = 20 };
    static const char UNIT[] =
        "static uint32_t fn_0(uint32_t x) {\n"
        "    uint32_t y = x * 2u + 1u; // twice\n"
        "    return y + 7u;\n"
        "}\n";
    Language *c;
    Languages *languages = bench_languages(ctx, &c);
    RopeBuilder builder;
    Rope text;
    Syntax s;
    Status st = CX_OK;
    u64 total = 0;
    usize acc = 0;
    isize total_lines;
    int i;

    Str unit = str_from_cstr(UNIT);
    if (!languages) return -1.0;
    rope_builder_init(&builder, &ctx->ropes);
    for (i = 0; i < 120000 && st == CX_OK; i++) {
        st = rope_builder_append(&builder, unit);
    }
    if (st != CX_OK || rope_builder_finish(&builder, &text) != CX_OK) return -1.0;
    total_lines = rope_line_count(text);
    syntax_init(&s, c);
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        isize line = (i % 2 == 0) ? (total_lines - 60) : 10;
        isize from = rope_line_to_byte(text, line);
        isize to = rope_line_to_byte(text, line + 40);
        SyntaxSpan span = {from, to};
        u8 *scopes = NULL;
        u64 start = clock_now_ns();
        syntax_focus(&s, &span, 1);
        if (syntax_update(&s, languages, &ctx->scratch, text, 60000, NULL, NULL) != CX_OK ||
            syntax_highlight(&s, &ctx->scratch, text, from, to, &scopes) != CX_OK || !scopes) {
            syntax_destroy(&s);
            rope_release(&text);
            arena_rewind(mark);
            return -1.0;
        }
        total += clock_now_ns() - start;
        acc += scopes[0];
        arena_rewind(mark);
    }
    g_sink = acc;
    syntax_destroy(&s);
    rope_release(&text);
    return (double)total / (double)N;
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

// A scattered range of a 4 MiB document as a rope of its own, then that
// rope joined to the text before it. Per slice and join.
static double bench_rope_slice_concat(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = bench_rope_text(ctx);
    Rope r, head, tail, joined;
    u64 start, end, seed = 88172645463325252ULL;
    int i;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize from = (isize)(bench_xorshift(&seed) % (u64)r.len);
        isize to = from + (isize)(bench_xorshift(&seed) % (u64)(r.len - from));
        if (rope_slice(r, 0, from, &head) != CX_OK) return -1.0;
        if (rope_slice(r, from, to, &tail) != CX_OK) return -1.0;
        if (rope_concat(head, tail, &joined) != CX_OK) return -1.0;
        g_sink = (usize)joined.len;
        rope_release(&head);
        rope_release(&tail);
        rope_release(&joined);
    }
    end = clock_now_ns();
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

// One change set inserting a character at the start of every `every`-th line
// of a 4 MiB document, as typing with a cursor on each of those lines does.
// Per apply.
static double bench_changeset_apply(BenchCtx *ctx, isize every) {
    enum { N = 20 };
    Str text = bench_rope_text(ctx);
    TextEdits edits = {0};
    ChangeSet cs;
    Rope r, next;
    u64 start, end;
    isize line;
    int i;
    if (text.len == 0 || rope_from_str(&ctx->ropes, text, &r) != CX_OK) return -1.0;
    for (line = 0; line < rope_line_count(r); line += every) {
        isize at = rope_line_to_byte(r, line);
        TextEdit edit = {at, at, S("x")};
        if (ARRAY_PUSH(&ctx->scratch, &edits, &edit) != CX_OK) return -1.0;
    }
    if (changeset_from_edits(&ctx->scratch, r.len, edits.items, edits.len, &cs) != CX_OK) {
        return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (changeset_apply(&cs, r, &next) != CX_OK) return -1.0;
        g_sink = (usize)next.len;
        rope_release(&next);
    }
    end = clock_now_ns();
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

static double bench_changeset_apply_dense(BenchCtx *ctx) {
    return bench_changeset_apply(ctx, 8);
}

static double bench_changeset_apply_sparse(BenchCtx *ctx) {
    return bench_changeset_apply(ctx, 676);
}

// Typing at an advancing cursor through document_apply, every key one
// transaction of the undo step being gathered. Per key.
static double bench_document_typing(BenchCtx *ctx) {
    enum { N = 20000 };
    static Document d;
    Str text = bench_rope_text(ctx);
    Range range;
    Selection sel;
    u64 start, end;
    double ns = -1.0;
    isize at;
    int i;
    if (text.len == 0 || document_init(&d, &ctx->ropes, MB(64), 0) != CX_OK) return -1.0;
    rope_release(&d.text);
    at = text.len / 2;
    range = range_point(at);
    if (rope_from_str(&ctx->ropes, text, &d.text) != CX_OK ||
        selection_from_ranges(&ctx->perm, &range, 1, 0, &sel) != CX_OK ||
        document_set_selection(&d, &sel) != CX_OK) {
        goto done;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        TextEdit edit = {at, at, S("x")};
        Transaction t = {{0}, {0}};
        if (changeset_from_edits(&ctx->perm, d.text.len, &edit, 1, &t.changes) != CX_OK ||
            document_apply(&d, &t) != CX_OK) {
            goto done;
        }
        at++;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    document_destroy(&d);
    return ns;
}

// Typing through document_apply in the undo step a paste of 10 MB began,
// at the paste's end or in its middle. Per key.
static double bench_typing_after_paste(BenchCtx *ctx, bool middle) {
    enum { N = 2000, PASTE = MB(10) };
    static Document d;
    TextEdit edit = {0, 0, {0}};
    Transaction t = {{0}, {0}};
    u8 *paste;
    u64 start, end;
    double ns = -1.0;
    isize at;
    int i;
    arena_reset(&ctx->scratch);
    paste = arena_push(&ctx->scratch, PASTE, 1);
    if (!paste || document_init(&d, &ctx->ropes, MB(64), 0) != CX_OK) return -1.0;
    memset(paste, 'p', PASTE);
    edit.text = (Str){paste, PASTE};
    if (changeset_from_edits(&ctx->scratch, 0, &edit, 1, &t.changes) != CX_OK ||
        document_apply(&d, &t) != CX_OK) {
        goto done;
    }
    at = middle ? PASTE / 2 : PASTE;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        edit = (TextEdit){at, at, S("x")};
        if (changeset_from_edits(&ctx->perm, d.text.len, &edit, 1, &t.changes) != CX_OK ||
            document_apply(&d, &t) != CX_OK) {
            goto done;
        }
        at++;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    document_destroy(&d);
    return ns;
}
static double bench_typing_after_paste_end(BenchCtx *ctx) {
    return bench_typing_after_paste(ctx, false);
}
static double bench_typing_after_paste_middle(BenchCtx *ctx) {
    return bench_typing_after_paste(ctx, true);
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

// The changes a save with trimming and a final newline makes to command.c.
// Per line.
static double bench_tidy_changes(BenchCtx *ctx) {
    enum { N = 100 };
    Rope r = bench_source(ctx, S(BENCH_REPO_ROOT "/src/editor/command.c"));
    u64 start, end;
    usize acc = 0;
    int i;
    if (r.len == 0) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        ChangeSet cs;
        if (text_tidy_changes(&ctx->scratch, r, true, true, S("\n"), &cs) != CX_OK) return -1.0;
        acc += (usize)cs.len_after;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    g_sink = acc;
    acc = (usize)r.newlines + 1;
    rope_release(&r);
    return (double)(end - start) / (double)((usize)N * acc);
}

// Matching the sections of a typical .editorconfig, and reading its
// properties, for one file. Per file.
static double bench_editorconfig(BenchCtx *ctx) {
    enum { N = 20000 };
    static const char CONFIG[] =
        "root = true\n\n[*]\nindent_style = space\nindent_size = 4\nend_of_line = lf\n"
        "charset = utf-8\ntrim_trailing_whitespace = true\ninsert_final_newline = true\n\n"
        "[*.{c,h}]\nindent_size = 4\n\n[Makefile]\nindent_style = tab\n\n"
        "[{package.json,*.yml}]\nindent_size = 2\n\n[src/**/test_*.{c,h}]\ntab_width = 8\n";
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        EditorconfigProps props = {0};
        EditorconfigReport report =
            editorconfig_apply((Str){(const u8 *)CONFIG, (isize)sizeof CONFIG - 1},
                               S("src/editor/test_command.c"), &props);
        editorconfig_settle(&props);
        acc += (usize)props.indent_size + (usize)props.tab_width + (usize)report.problems;
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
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

// Mixed text to UTF-16LE (`encode`) or back, 1 MiB of UTF-8. Per UTF-8 byte.
static double bench_encoding(BenchCtx *ctx, bool encode) {
    enum { N = 10, TARGET = 1 << 20 };
    Str unit = BENCH_TEXT_MIXED, utf8, utf16, out;
    u64 start, end;
    usize acc = 0;
    isize len = 0, bad;
    u8 *buf;
    int run;
    arena_reset(&ctx->scratch);
    buf = arena_push(&ctx->scratch, TARGET, 1);
    if (!buf) return -1.0;
    while (len + unit.len <= TARGET) {
        memcpy(buf + len, unit.ptr, (usize)unit.len);
        len += unit.len;
    }
    utf8 = (Str){buf, len};
    if (encoding_encode(&ctx->scratch, ENCODING_UTF16LE, utf8, &utf16, &bad) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (run = 0; run < N; run++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        Status st = encode ? encoding_encode(&ctx->scratch, ENCODING_UTF16LE, utf8, &out, &bad)
                           : encoding_decode(&ctx->scratch, ENCODING_UTF16LE, utf16, &out, &bad);
        if (st != CX_OK) return -1.0;
        acc += (usize)out.len;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / ((double)N * (double)len);
}

static double bench_encode_utf16(BenchCtx *ctx) {
    return bench_encoding(ctx, true);
}

static double bench_decode_utf16(BenchCtx *ctx) {
    return bench_encoding(ctx, false);
}

// Whether 4 MiB of mixed text in a rope is valid UTF-8, as a load asks. Per byte.
static double bench_text_is_utf8(BenchCtx *ctx) {
    enum { N = 10, TARGET = 4 << 20 };
    Str unit = BENCH_TEXT_MIXED;
    RopeBuilder b;
    Rope r;
    u64 start, end;
    usize acc = 0;
    isize len = 0;
    int run;
    rope_builder_init(&b, &ctx->ropes);
    while (len + unit.len <= TARGET) {
        if (rope_builder_append(&b, unit) != CX_OK) break;
        len += unit.len;
    }
    if (rope_builder_finish(&b, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (run = 0; run < N; run++) acc += text_is_utf8(r);
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return (double)(end - start) / ((double)N * (double)len);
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

// --- Plugins --------------------------------------------------------------------

// Creating the Lua interpreter with its standard library, and closing it.
static double bench_interp_create(BenchCtx *ctx) {
    enum { N = 200 };
    static Interp interp;
    Err err = {0};
    u64 start, end;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (interp_init(&interp, MB(256), NULL, &err) != CX_OK) return -1.0;
        interp_destroy(&interp);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

// A plugins directory with one file, whose plugin has a command that does
// nothing: either what a session with that directory does after its first
// frame (the interpreter, the file read and run, the plugin loaded), or one
// run of the command, which is the cost of going into Lua and coming back.
static double bench_plugins(BenchCtx *ctx, bool start_only) {
    static const PluginsPaths DIRS = {S_INIT(BENCH_FIXTURE_DIR "/plugins_bench/plugins"), {0}, {0}};
    static Editor editor;
    static Plugins plugins;
    const int n = start_only ? 100 : 200000;
    Err err = {0};
    Str file;
    isize id;
    u64 start, end;
    int i;
    arena_reset(&ctx->perm);
    if (dir_create_all(&ctx->scratch, DIRS.plugins) != CX_OK ||
        path_join(&ctx->perm, DIRS.plugins, S("empty.lua"), &file) != CX_OK ||
        file_write_replacing(&ctx->scratch, file,
                             S("return { setup = function()\n"
                               "    require('celix').command('bench_empty', function() end)\n"
                               "end }\n"),
                             &err) != CX_OK ||
        editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) {
        return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; start_only && i < n; i++) {
        if (plugins_start(&plugins, &editor, &ctx->perm, &DIRS, &err) != CX_OK) return -1.0;
        if (plugins.list.len != 1 || plugins.list.items[0]->state != PLUGIN_LOADED) return -1.0;
        plugins_destroy(&plugins);
    }
    if (!start_only) {
        if (plugins_start(&plugins, &editor, &ctx->perm, &DIRS, &err) != CX_OK) return -1.0;
        id = command_lookup(&editor, S("bench_empty"));
        if (id < 0) return -1.0;
        start = clock_now_ns();
        for (i = 0; i < n; i++) {
            if (command_run(&editor, id) != CX_OK) return -1.0;
        }
    }
    end = clock_now_ns();
    if (!start_only) plugins_destroy(&plugins);
    editor_destroy(&editor);
    return (double)(end - start) / (double)n;
}

static double bench_plugins_start(BenchCtx *ctx) {
    return bench_plugins(ctx, true);
}

static double bench_plugin_command(BenchCtx *ctx) {
    return bench_plugins(ctx, false);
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
        i32 room = 80, continued = 80 - wrap_prefix(text, 0, 80, BENCH_TAB4);
        while (wrap_row(text, row, text.len, room, BENCH_TAB4, NULL, &row)) {
            room = continued;
            rows++;
        }
    }
    end = clock_now_ns();
    rope_release(&text);
    g_sink = (usize)rows;
    return rows > 0 ? (double)(end - start) / (double)rows : -1.0;
}

// The same with a piece of virtual text (an inlay hint) of 6 columns every
// 16 bytes, which each row looks up as it goes (core/virtual_text).
static double bench_wrap_rows_virtual(BenchCtx *ctx) {
    enum { N = 20, EVERY = 16 };
    StrBuf line;
    Rope text;
    VirtualText *items;
    VirtualTexts virt;
    u64 start, end;
    isize rows = 0, count, k;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&line, &ctx->scratch);
    while (line.len < (isize)KB(64)) {
        if (strbuf_append(&line, S("the quick brown fox jumps over the lazy dog ")) != CX_OK) {
            return -1.0;
        }
    }
    count = line.len / EVERY;
    items = ARENA_ARRAY(&ctx->scratch, VirtualText, count);
    if (!items || rope_from_str(&ctx->ropes, strbuf_str(&line), &text) != CX_OK) return -1.0;
    for (k = 0; k < count; k++) items[k] = (VirtualText){k * EVERY, 6, 0, S(": u32 ")};
    virt = (VirtualTexts){items, count};
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize row = 0;
        i32 room = 80, continued = 80 - wrap_prefix(text, 0, 80, BENCH_TAB4);
        while (wrap_row(text, row, text.len, room, BENCH_TAB4, &virt, &row)) {
            room = continued;
            rows++;
        }
    }
    end = clock_now_ns();
    rope_release(&text);
    g_sink = (usize)rows;
    return rows > 0 ? (double)(end - start) / (double)rows : -1.0;
}

// The row that holds a random position of one line of 10 MB ("x = 1; " over
// and over) at 80 columns, with nothing known of the line's rows: what the
// first frame with soft wrap pays to find the cursor's row. Per lookup.
static double bench_wrap_row_far(BenchCtx *ctx) {
    enum { N = 200, REPEAT = MB(10) / 7 };
    StrBuf line;
    Rope text;
    u64 start, end, seed = 1;
    isize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&line, &ctx->scratch);
    for (i = 0; i < REPEAT; i++) {
        if (strbuf_append(&line, S("x = 1; ")) != CX_OK) return -1.0;
    }
    if (rope_from_str(&ctx->ropes, strbuf_str(&line), &text) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        acc += wrap_row_start(text, (isize)((seed >> 33) % (u64)text.len), -1, 80, BENCH_TAB4,
                              NULL);
    }
    end = clock_now_ns();
    rope_release(&text);
    g_sink = (usize)acc;
    return (double)(end - start) / (double)N;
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
            (void)line_edit_fit(&e, 80, false);
        }
    }
    end = clock_now_ns();
    g_sink = (usize)e.len;
    return (double)(end - start) / (double)N;
}

// Hashing 16 MiB of text in the rope, as a save does for the undo log: per
// byte.
static double bench_text_hash(BenchCtx *ctx) {
    enum { N = 16 * 1024 * 1024 };
    Rope text = rope_empty(&ctx->ropes);
    u8 *bytes;
    u64 start, end;
    isize i;
    arena_reset(&ctx->scratch);
    bytes = arena_push(&ctx->scratch, N, 1);
    if (!bytes) return -1.0;
    for (i = 0; i < N; i++) bytes[i] = (u8)('a' + i % 23);
    if (rope_from_str(&ctx->ropes, (Str){bytes, N}, &text) != CX_OK) return -1.0;
    start = clock_now_ns();
    g_sink = (usize)text_hash(text);
    end = clock_now_ns();
    rope_release(&text);
    return (double)(end - start) / (double)N;
}

// Encoding and decoding an undo log record of a revision with 1000 edits
// (a change at 1000 cursors, its inverse and both selections): per record.
static double bench_history_log_record(BenchCtx *ctx) {
    enum { CURSORS = 1000, N = 200 };
    HistoryLogRecord rec = {.kind = HISTORY_LOG_REVISION, .index = 1, .parent = 0};
    HistoryLogRecord back;
    TextEdit *edits;
    Range *ranges;
    StrBuf out;
    ArenaMark mark;
    u64 start, end;
    isize i, len = 0;
    arena_reset(&ctx->scratch);
    edits = ARENA_ARRAY(&ctx->scratch, TextEdit, CURSORS);
    ranges = ARENA_ARRAY(&ctx->scratch, Range, CURSORS);
    if (!edits || !ranges) return -1.0;
    for (i = 0; i < CURSORS; i++) {
        edits[i] = (TextEdit){i * 40, i * 40 + 2, S("abc")};
        ranges[i] = range_new(i * 40, i * 40 + 2);
    }
    // An inverse of the right lengths is all the decoder checks of it.
    if (changeset_from_edits(&ctx->scratch, (isize)CURSORS * 40, edits, CURSORS, &rec.forward) !=
            CX_OK ||
        changeset_retain(&ctx->scratch, &rec.inverse, (isize)CURSORS * 40) != CX_OK ||
        changeset_delete(&ctx->scratch, &rec.inverse, CURSORS) != CX_OK ||
        selection_from_ranges(&ctx->scratch, ranges, CURSORS, 0, &rec.before) != CX_OK) {
        return -1.0;
    }
    rec.after = rec.before;
    mark = arena_mark(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        strbuf_init(&out, &ctx->scratch);
        if (history_log_encode(&out, &rec) != CX_OK ||
            history_log_decode(&ctx->scratch, strbuf_str(&out), &back, &len) != CX_OK) {
            return -1.0;
        }
        g_sink += (usize)len;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    return (double)(end - start) / (double)N;
}

// What the main thread waits for one flush of the undo log
// (undo_log_flush) that holds one typed character's revision, with the log
// under BENCH_FIXTURE_DIR: the append and, in place, the system putting it on
// the disk; or, with `background`, the append and the handing of that to a
// job, which is let finish, outside the time, before the next. The slowest
// is printed. Per flush.
static double bench_undo_flush(BenchCtx *ctx, bool background) {
    enum { N = 200 };
    static Editor editor;
    Arena loop_arena = {0};
    Loop *loop = NULL;
    Document *d;
    Str dir, path;
    Err err = {0};
    u64 total = 0, slowest = 0, anew = 0, start, took;
    double ns = -1.0;
    int i;
    arena_reset(&ctx->perm);
    arena_reset(&ctx->scratch);
    if (path_join(&ctx->perm, S(BENCH_FIXTURE_DIR), S("undo_flush"), &dir) != CX_OK ||
        path_join(&ctx->perm, dir, S("typed.txt"), &path) != CX_OK ||
        dir_create_all(&ctx->scratch, dir) != CX_OK ||
        file_write_replacing(&ctx->scratch, path, S("one\n"), &err) != CX_OK ||
        arena_init(&loop_arena, MB(4)) != CX_OK) {
        return -1.0;
    }
    if (loop_create(&loop_arena, &loop, &err) != CX_OK) {
        arena_destroy(&loop_arena);
        return -1.0;
    }
    if (editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) goto done;
    editor.undo_dir = dir;
    editor.disk_watch_on = true;
    if (editor_open(&editor, path, &err) != CX_OK) goto ended;
    d = editor.doc;
    // The first flush writes the log anew, in place, whichever way: printed
    // apart.
    for (i = 0; i <= N; i++) {
        ArenaMark mark = arena_mark(&ctx->scratch);
        Transaction t = {0};
        if (changeset_retain(&ctx->scratch, &t.changes, d->text.len) != CX_OK ||
            changeset_insert(&ctx->scratch, &t.changes, S("x")) != CX_OK ||
            selection_point(&ctx->scratch, d->text.len, &t.selection) != CX_OK ||
            document_apply(d, &t) != CX_OK || document_commit(d, editor.now_ms) != CX_OK) {
            goto ended;
        }
        start = clock_now_ns();
        if (undo_log_flush(&d->undo_log, &ctx->scratch, &d->history, d->history_drops,
                           editor.now_ms, background ? loop : NULL) != CX_OK) {
            goto ended;
        }
        took = clock_now_ns() - start;
        if (i == 0) anew = took;
        if (i > 0) total += took;
        if (i > 0 && took > slowest) slowest = took;
        arena_rewind(mark);
        if (loop_run(loop) != CX_OK) goto ended;
    }
    if (d->undo_log.offsets.len == N + 2 && d->undo_log.problems == 0) {
        ns = (double)total / (double)N;
        fprintf(stderr, "  (slowest %.1f us; the log's first write, in place, %.1f us)\n",
                (double)slowest / 1e3, (double)anew / 1e3);
    }
ended:
    editor_destroy(&editor);
done:
    if (loop_run(loop) == CX_OK) loop_destroy(loop);
    arena_destroy(&loop_arena);
    return ns;
}

static double bench_undo_flush_in_place(BenchCtx *ctx) {
    return bench_undo_flush(ctx, false);
}

static double bench_undo_flush_job(BenchCtx *ctx) {
    return bench_undo_flush(ctx, true);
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
        if (reflow_text(&ctx->scratch, para, 72, BENCH_TAB4, S("\n"), &out) != CX_OK) return -1.0;
        acc += (usize)out.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)(N * para.len);
}

// Per `:s` command line taken apart, with groups and a line break in its
// replacement.
static double bench_substitute_parse(BenchCtx *ctx) {
    enum { N = 100000 };
    Str line = S("10,$s/(\\w+)\\s*=\\s*(\\w+)/\\2 = \\1;\\n& \\/\\/ swapped/g");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        Substitute s;
        if (substitute_parse(&ctx->scratch, line, 0, 100, &s, NULL) != CX_OK) return -1.0;
        acc += (usize)s.part_count;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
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

// Per byte of a hover answer parsed into plain text and styled spans.
static double bench_markdown_parse(BenchCtx *ctx) {
    enum { N = 20000 };
    Str text = S("## Heading\n\n```c\nint parse(const char *buffer, size_t length);\n```\n\n"
                 "Parses **length** bytes of `buffer` with [docs](https://example.org).\n\n"
                 "> Note: _fast_ path for `snake_case_name`.\n");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        MarkdownDoc doc;
        if (markdown_parse(&ctx->scratch, text, &doc) != CX_OK) return -1.0;
        acc += (usize)doc.text.len + (usize)doc.span_count;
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
    static const char LINE[] = "    return parse(buffer, length) + table[index_of(key)];\n";
    static u8 bytes[4096];
    static isize starts[CAP];
    Rope r;
    u64 start, end;
    usize acc = 0;
    isize len = 0;
    int i;
    while (len + (isize)sizeof LINE - 1 <= (isize)sizeof bytes) {
        memcpy(bytes + len, LINE, sizeof LINE - 1);
        len += (isize)sizeof LINE - 1;
    }
    if (rope_from_str(&ctx->ropes, (Str){bytes, len}, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) acc += (usize)motion_word_starts(r, 0, r.len, false, starts, CAP);
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return acc > 0 ? (double)(end - start) / (double)acc : -1.0;
}

// Per part found, walking mixed-case and snake_case names from the start.
static double bench_subword_starts(BenchCtx *ctx) {
    enum { N = 200 };
    static const char LINE[] = "    return parseHTTPServer_v2(tableIndex_of, key) + MAX_COUNT;\n";
    static u8 bytes[4096];
    Rope r;
    u64 start, end;
    usize acc = 0;
    isize len = 0;
    int i;
    while (len + (isize)sizeof LINE - 1 <= (isize)sizeof bytes) {
        memcpy(bytes + len, LINE, sizeof LINE - 1);
        len += (isize)sizeof LINE - 1;
    }
    if (rope_from_str(&ctx->ropes, (Str){bytes, len}, &r) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        isize pos = 0;
        while (pos < r.len) {
            pos = motion_next_subword_start(r, pos);
            acc++;
        }
    }
    end = clock_now_ns();
    g_sink = acc;
    rope_release(&r);
    return acc > 0 ? (double)(end - start) / (double)acc : -1.0;
}

// Finding the date under a cursor in a line and adding a day to it: what
// C-a costs per selection on a date.
static double bench_date_add(BenchCtx *ctx) {
    enum { N = 100000 };
    Str line = S("    released 2026-12-11 at 14:05:59, then again");
    u64 start, end;
    usize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark m = arena_mark(&ctx->scratch);
        isize from, to;
        Str sum;
        if (!date_find(line, 17, &from, &to)) return -1.0;
        if (date_add(&ctx->scratch, (Str){line.ptr + from, to - from}, 17 - from, 1, &sum) !=
            CX_OK) {
            return -1.0;
        }
        acc += (usize)sum.len;
        arena_rewind(m);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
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
    for (i = 0; i < PLACES; i++) places[i] = (isize)i * 7;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        acc += (usize)jump_label_assign(places, PLACES, (isize)(i % PLACES) * 7,
                                        S(JUMP_LABEL_ALPHABET_DEFAULT), labels);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)((usize)N * PLACES);
}

// Per match scanned, for a screen's worth of flash matches and the default alphabet.
static double bench_jump_label_matches(BenchCtx *ctx) {
    enum { N = 20000, MATCHES = 200 };
    static JumpMatch matches[MATCHES];
    static JumpLabel labels[JUMP_LABEL_ALPHABET_MAX];
    static isize targets[JUMP_LABEL_ALPHABET_MAX];
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    for (i = 0; i < MATCHES; i++) {
        matches[i] = (JumpMatch){(isize)i * 7, (isize)i * 7 + 2, (u8)('a' + (i % 6))};
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        acc += (usize)jump_label_assign_matches(matches, MATCHES, (isize)(i % MATCHES) * 7,
                                                S(JUMP_LABEL_ALPHABET_DEFAULT), true, labels,
                                                targets);
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)((usize)N * MATCHES);
}

// Per line, a 100,000-line file against itself with every thousandth line
// changed and one put in after it: a file being worked on.
static double bench_diff_lines(BenchCtx *ctx) {
    enum { N = 5, LINES = 100000 };
    StrBuf old, fresh;
    DiffHunk *hunks = NULL;
    isize count = 0;
    bool exact = false;
    u64 start = 0, end = 0;
    int i;
    Status st = CX_OK;
    strbuf_init(&old, &ctx->perm);
    strbuf_init(&fresh, &ctx->scratch);
    for (i = 0; i < LINES && st == CX_OK; i++) {
        st = strbuf_appendf(&old, "    value = compute(%d, table[%d]);\n", i, i % 97);
        if (st == CX_OK && i % 1000 == 500) {
            st = strbuf_appendf(&fresh, "    value = changed(%d);\n    added();\n", i);
        } else if (st == CX_OK) {
            st = strbuf_appendf(&fresh, "    value = compute(%d, table[%d]);\n", i, i % 97);
        }
    }
    if (st == CX_OK) {
        ArenaMark mark = arena_mark(&ctx->perm);
        start = clock_now_ns();
        for (i = 0; i < N && st == CX_OK; i++) {
            st = diff_lines(&ctx->perm, &ctx->scratch, strbuf_str(&old), strbuf_str(&fresh),
                            DIFF_WORK_DEFAULT, &hunks, &count, &exact);
        }
        end = clock_now_ns();
        arena_rewind(mark);
    }
    arena_reset(&ctx->perm);
    arena_reset(&ctx->scratch);
    if (st != CX_OK || count != LINES / 1000 || !exact) return -1.0;
    return (double)(end - start) / ((double)N * (double)LINES);
}

// One typed character against its neighbours.
static double bench_autopair(BenchCtx *ctx) {
    enum { N = 1000000 };
    static const u32 TYPED[] = {'(', ')', '"', 'a', '[', '\'', '{', '}'};
    Str pairs = S(AUTOPAIR_DEFAULT_PAIRS);
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        u32 c = TYPED[i % (int)ARRAY_COUNT(TYPED)];
        AutoPairAction action = autopair_typed(pairs, 'a', c, ')');
        acc += (usize)action + (usize)autopair_closer(pairs, c);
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
    const TermCaps caps = {COLOR_LEVEL_TRUE, true, false, COLOR_DEFAULT, true, COLOR_DEFAULT};
    const Style plain = {COLOR_DEFAULT, COLOR_DEFAULT, 0, COLOR_DEFAULT};
    const Style keyword = {color_rgb(198, 120, 221), COLOR_DEFAULT, ATTR_BOLD, COLOR_DEFAULT};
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

// What one capture of a highlight query is drawn in, against a theme of 200
// names, for a fine name that falls back two steps and one that falls back
// through a name syntax/scope.h knows by another: the work, per capture,
// of loading a query or choosing a theme. Per capture.
static double bench_theme_scope_for(BenchCtx *ctx) {
    enum { N = 200000, NAMES = 200 };
    static const char *const CAPTURES[] = {"keyword.control.return", "constant.numeric.integer",
                                           "variable.other.member.private", "punctuation"};
    static Theme theme;
    u64 start, end;
    usize acc = 0;
    int i;
    (void)ctx;
    theme = theme_default();
    for (i = (int)theme.scope_count; i < NAMES; i++) {
        char name[32];
        snprintf(name, sizeof name, "markup.part%d.sub", i);
        if (theme_set(&theme, str_from_cstr(name), (Style){0}) != THEME_KEY_SET) return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        acc += theme_scope_for(&theme, str_from_cstr(CAPTURES[(usize)i % ARRAY_COUNT(CAPTURES)]));
    }
    end = clock_now_ns();
    g_sink = acc;
    return (double)(end - start) / (double)N;
}

// --- Per-frame work that grows with the document -----------------------------------

// The gutter the views below draw: the editor's, but for the diff's column.
static const ViewGutters BENCH_GUTTERS = {
    {VIEW_GUTTER_DIAGNOSTICS, VIEW_GUTTER_LINE_NUMBERS, VIEW_GUTTER_SPACER},
    3,
    VIEW_NUMBERS_ABSOLUTE,
    false};

// One frame of 80x24 drawn 90,000 lines down a document of 100,000 lines
// with a cursor on each: what the view costs before it reaches the cursors
// that are on screen.
static double bench_view_many_selections(BenchCtx *ctx) {
    enum { N = 200, LINES = 100000, TOP = 90000, W = 80, H = 24 };
    static const Str LINE = S_INIT("x = 1;\n");
    static Document d;
    const Theme theme = theme_default();
    const ViewOptions options = {.cols = BENCH_TAB4};
    View view = {.top_line = TOP, .gutters = &BENCH_GUTTERS};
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

// A document of 100,000 lines of "x = foo(1);" with the semantic tokens a
// server would give it, three a line: in `d` (initialised here), the
// protocol's numbers in `*out_data` (in the scratch arena).
static bool bench_tokens_document(BenchCtx *ctx, Document *d, u32 **out_data, isize *out_count) {
    enum { LINES = 100000 };
    static const Str LINE = S_INIT("x = foo(1);\n");
    static const u32 TOKENS[] = {0, 0, 1, 0, 0, 0, 4, 3, 1, 0, 0, 4, 1, 2, 0};
    StrBuf text;
    u32 *data;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    data = arena_push(&ctx->scratch, (usize)LINES * sizeof TOKENS, 8);
    if (!data) return false;
    for (i = 0; i < LINES; i++) {
        if (strbuf_append(&text, LINE) != CX_OK) return false;
        memcpy(data + (isize)i * 15, TOKENS, sizeof TOKENS);
        data[(isize)i * 15] = i == 0 ? 0 : 1;
    }
    if (document_init(d, &ctx->ropes, MB(1), 0) != CX_OK) return false;
    rope_release(&d->text);
    if (rope_from_str(&ctx->ropes, (Str){text.ptr, text.len}, &d->text) != CX_OK) {
        document_destroy(d);
        return false;
    }
    *out_data = data;
    *out_count = (isize)LINES * 15;
    return true;
}

// Taking in a full answer of semantic tokens about a document of 100,000
// lines, 300,000 tokens: reading the server's numbers into places in the text
// and keeping them as styled spans, as language_servers.c does. Per token.
static double bench_tokens_apply(BenchCtx *ctx) {
    enum { N = 5 };
    static Document d;
    u32 *data;
    isize count, k, tokens = 0;
    u64 start, end;
    int i;
    if (!bench_tokens_document(ctx, &d, &data, &count)) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        LspToken *decoded;
        SemanticSpan *spans;
        if (lsp_tokens_decode(&ctx->perm, d.text, LSP_ENCODING_UTF16, data, count, 3, &decoded,
                              &tokens) != CX_OK) {
            document_destroy(&d);
            return -1.0;
        }
        spans = arena_push(&ctx->perm, (usize)tokens * sizeof *spans, 8);
        for (k = 0; spans && k < tokens; k++) {
            spans[k] = (SemanticSpan){decoded[k].from, decoded[k].to, (u8)(decoded[k].type + 1)};
        }
        if (!spans || semantic_tokens_set(&d.semantic_tokens, spans, tokens) != CX_OK) {
            document_destroy(&d);
            return -1.0;
        }
        arena_rewind(mark);
    }
    end = clock_now_ns();
    fprintf(stderr, "  (%.2f ms an answer)\n", (double)(end - start) / (double)N / 1e6);
    document_destroy(&d);
    return (double)(end - start) / (double)(N * tokens);
}

// What is left on the main thread of the answer of bench_tokens_apply once
// language_servers.c decodes it on a worker: an arena of its own for the job,
// the numbers copied into it before, and the spans kept as the document's
// after. Per token.
static double bench_tokens_main_thread(BenchCtx *ctx) {
    enum { N = 5 };
    static Document d;
    u32 *data;
    LspToken *decoded;
    SemanticSpan *spans = NULL;
    isize count, k, tokens = 0;
    u64 start, end;
    int i;
    if (!bench_tokens_document(ctx, &d, &data, &count)) return -1.0;
    if (lsp_tokens_decode(&ctx->perm, d.text, LSP_ENCODING_UTF16, data, count, 3, &decoded,
                          &tokens) == CX_OK) {
        spans = arena_push(&ctx->perm, (usize)tokens * sizeof *spans, 8);
    }
    if (!spans) {
        document_destroy(&d);
        return -1.0;
    }
    for (k = 0; k < tokens; k++) {
        spans[k] = (SemanticSpan){decoded[k].from, decoded[k].to, (u8)(decoded[k].type + 1)};
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        Arena job;
        u32 *numbers;
        bool ok = arena_init(&job, (usize)count * sizeof *data +
                                       (usize)(tokens + 1) * (sizeof *decoded + sizeof *spans) +
                                       KB(64)) == CX_OK;
        numbers = ok ? arena_push(&job, (usize)count * sizeof *data, 8) : NULL;
        if (numbers) memcpy(numbers, data, (usize)count * sizeof *data);
        if (ok) arena_destroy(&job);
        if (!numbers || semantic_tokens_set(&d.semantic_tokens, spans, tokens) != CX_OK) {
            document_destroy(&d);
            return -1.0;
        }
    }
    end = clock_now_ns();
    fprintf(stderr, "  (%.2f ms an answer)\n", (double)(end - start) / (double)N / 1e6);
    document_destroy(&d);
    return (double)(end - start) / (double)(N * tokens);
}

// One frame of 80x24 drawn 90,000 lines down the document of
// bench_tokens_apply with its 300,000 tokens laid over the text. Per frame;
// compare with the frame of 100000 selections, which has none.
static double bench_tokens_frame(BenchCtx *ctx) {
    enum { N = 200, TOP = 90000, W = 80, H = 24 };
    static Document d;
    const Theme theme = theme_default();
    const ViewOptions options = {.cols = BENCH_TAB4};
    View view = {.top_line = TOP, .gutters = &BENCH_GUTTERS};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Grid grid;
    LspToken *decoded;
    SemanticSpan *spans = NULL;
    u32 *data;
    isize count, k, tokens;
    u64 start, end;
    int i;
    if (!bench_tokens_document(ctx, &d, &data, &count)) return -1.0;
    if (lsp_tokens_decode(&ctx->scratch, d.text, LSP_ENCODING_UTF16, data, count, 3, &decoded,
                          &tokens) == CX_OK) {
        spans = arena_push(&ctx->scratch, (usize)tokens * sizeof *spans, 8);
    }
    if (!spans) {
        document_destroy(&d);
        return -1.0;
    }
    for (k = 0; k < tokens; k++) {
        spans[k] = (SemanticSpan){decoded[k].from, decoded[k].to, (u8)(decoded[k].type + 1)};
    }
    if (semantic_tokens_set(&d.semantic_tokens, spans, tokens) != CX_OK ||
        selection_point(&ctx->scratch, rope_line_to_byte(d.text, TOP), &sel) != CX_OK ||
        grid_init(&grid, &ctx->scratch, W, H) != CX_OK) {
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
    document_destroy(&d);
    return (double)(end - start) / (double)N;
}

enum { DECORATED_LINES = 100000 };
static const Str DECORATED_LINE = S_INIT("x = foo(1); // TODO\n");

// A document of 100,000 lines of "x = foo(1); // TODO" with a decoration on
// each, as a scan for such comments would leave it: a style over the word,
// and on every tenth line a sign and a text after the line as well. In `d`,
// initialised here.
static bool bench_decorated_document(BenchCtx *ctx, Document *d) {
    StrBuf text;
    isize len = (isize)DECORATED_LINES * DECORATED_LINE.len;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    for (i = 0; i < DECORATED_LINES; i++) {
        if (strbuf_append(&text, DECORATED_LINE) != CX_OK) return false;
    }
    if (document_init(d, &ctx->ropes, MB(64), 0) != CX_OK) return false;
    rope_release(&d->text);
    if (rope_from_str(&ctx->ropes, (Str){text.ptr, text.len}, &d->text) != CX_OK) {
        document_destroy(d);
        return false;
    }
    for (i = 0; i < DECORATED_LINES; i++) {
        isize line = (isize)i * DECORATED_LINE.len;
        Decoration word = {.from = line + 15, .to = line + 19, .kind = DECORATION_STYLE,
                           .style = 1};
        Decoration sign = {.from = line, .to = line + 19, .ns = 1, .kind = DECORATION_SIGN,
                           .text = S("!")};
        Decoration note = {.from = line, .to = line + 19, .ns = 1, .kind = DECORATION_EOL,
                           .text = S("to do")};
        if (decoration_add(&d->decorations, &word, len) != CX_OK ||
            (i % 10 == 0 && (decoration_add(&d->decorations, &sign, len) != CX_OK ||
                             decoration_add(&d->decorations, &note, len) != CX_OK))) {
            document_destroy(d);
            return false;
        }
    }
    return true;
}

// One frame of 80x24 drawn 90,000 lines down the document of
// bench_decorated_document, with its 120,000 decorations. Per frame; the same
// frame once they are cleared is printed beside it.
static double bench_decorations_frame(BenchCtx *ctx) {
    enum { N = 200, TOP = 90000, W = 80, H = 24 };
    static const ViewGutters GUTTERS = {
        {VIEW_GUTTER_DIAGNOSTICS, VIEW_GUTTER_SIGNS, VIEW_GUTTER_LINE_NUMBERS, VIEW_GUTTER_SPACER},
        4,
        VIEW_NUMBERS_ABSOLUTE,
        false};
    static Document d;
    const Theme theme = theme_default();
    const ViewOptions options = {.cols = BENCH_TAB4};
    View view = {.top_line = TOP, .gutters = &GUTTERS};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Grid grid;
    u64 start, end;
    double ns[2];
    int i, pass;
    if (!bench_decorated_document(ctx, &d)) return -1.0;
    if (selection_point(&ctx->scratch, rope_line_to_byte(d.text, TOP), &sel) != CX_OK ||
        grid_init(&grid, &ctx->scratch, W, H) != CX_OK) {
        document_destroy(&d);
        return -1.0;
    }
    for (pass = 0; pass < 2; pass++) {
        start = clock_now_ns();
        for (i = 0; i < N; i++) {
            ArenaMark mark = arena_mark(&ctx->perm);
            if (view_render(&view, &d, &sel, &theme, &ctx->perm, options, &grid, 0, 0, W, H,
                            &cursor, &highlight) != CX_OK) {
                document_destroy(&d);
                return -1.0;
            }
            arena_rewind(mark);
        }
        end = clock_now_ns();
        ns[pass] = (double)(end - start) / (double)N;
        decoration_clear_all(&d.decorations);
    }
    fprintf(stderr, "  (%.0f ns without them)\n", ns[1]);
    document_destroy(&d);
    return ns[0];
}

// Typing through document_apply in the document of bench_decorated_document:
// at an advancing cursor in its middle line, with 60,000 decorations after
// it; or, with `far`, by turns in its first line and its last, so that every
// key has all 120,000 between it and the key before. Per key; compare with
// document typing, which has none.
static double bench_decorations_edit(BenchCtx *ctx, bool far) {
    enum { N = 2000 };
    static Document d;
    u64 start, end;
    double ns = -1.0;
    isize at;
    int i;
    if (!bench_decorated_document(ctx, &d)) return -1.0;
    at = far ? 0 : d.text.len / 2;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        TextEdit edit = {at, at, S("x")};
        Transaction t = {{0}, {0}};
        if (changeset_from_edits(&ctx->perm, d.text.len, &edit, 1, &t.changes) != CX_OK ||
            document_apply(&d, &t) != CX_OK) {
            goto done;
        }
        at = !far ? at + 1 : at == 0 ? d.text.len - 2 : 0;
        arena_rewind(mark);
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    document_destroy(&d);
    return ns;
}

static double bench_decorations_typing(BenchCtx *ctx) {
    return bench_decorations_edit(ctx, false);
}

static double bench_decorations_typing_far(BenchCtx *ctx) {
    return bench_decorations_edit(ctx, true);
}

// One frame of 100x30 drawn half way down a document of `bytes` bytes of
// ordinary source lines (about 60 columns, indented, no tabs), the cursor on
// the screen's middle row: the same screen whatever the document's size. Per
// frame.
static double bench_view_ordinary(BenchCtx *ctx, isize bytes) {
    enum { N = 200, W = 100, H = 30 };
    static Document d;
    const Theme theme = theme_default();
    const ViewOptions options = {.cols = BENCH_TAB4};
    View view = {.gutters = &BENCH_GUTTERS};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Range range;
    StrBuf text;
    Grid grid;
    char buf[128];
    u64 start, end;
    double ns = -1.0;
    isize line;
    int i, n;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    for (line = 0; text.len < bytes; line++) {
        n = snprintf(buf, sizeof buf, "    if (value_%u > limit) total += compute(value_%u, %u);\n",
                     (unsigned)(line % 97), (unsigned)(line % 89), (unsigned)line);
        if (strbuf_append(&text, (Str){(const u8 *)buf, n}) != CX_OK) return -1.0;
    }
    if (grid_init(&grid, &ctx->scratch, W, H) != CX_OK ||
        document_init(&d, &ctx->ropes, MB(1), 0) != CX_OK) {
        return -1.0;
    }
    rope_release(&d.text);
    if (rope_from_str(&ctx->ropes, strbuf_str(&text), &d.text) != CX_OK) goto done;
    view.top_line = d.text.newlines / 2 - H / 2;
    range = range_point(rope_line_to_byte(d.text, d.text.newlines / 2) + 8);
    if (selection_from_ranges(&ctx->scratch, &range, 1, 0, &sel) != CX_OK) goto done;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        if (view_render(&view, &d, &sel, &theme, &ctx->perm, options, &grid, 0, 0, W, H, &cursor,
                        &highlight) != CX_OK) {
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
static double bench_view_ordinary_small(BenchCtx *ctx) {
    return bench_view_ordinary(ctx, KB(10));
}
static double bench_view_ordinary_large(BenchCtx *ctx) {
    return bench_view_ordinary(ctx, MB(10));
}

// The same lines in an editor 100x30, half way down, and the frame it draws
// after each of j and k in turn, status line included. Per key and frame.
static double bench_editor_ordinary(BenchCtx *ctx, isize bytes) {
    enum { N = 200, W = 100, H = 30 };
    static Editor editor;
    Err err = {0};
    StrBuf text;
    Grid grid;
    ViewCursor cursor;
    Selection sel;
    Range middle;
    char buf[128];
    u64 start, end;
    double ns = -1.0;
    isize line;
    int i, n;
    arena_reset(&ctx->perm);
    arena_reset(&ctx->scratch);
    if (editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) return -1.0;
    editor_resize(&editor, W, H);
    strbuf_init(&text, &ctx->perm);
    for (line = 0; text.len < bytes; line++) {
        n = snprintf(buf, sizeof buf, "    if (value_%u > limit) total += compute(value_%u, %u);\n",
                     (unsigned)(line % 97), (unsigned)(line % 89), (unsigned)line);
        if (strbuf_append(&text, (Str){(const u8 *)buf, n}) != CX_OK) goto done;
    }
    editor_handle_key(&editor, key_new('i', 0));
    if (command_insert_text(&editor, strbuf_str(&text)) != CX_OK ||
        grid_init(&grid, &ctx->perm, W, H) != CX_OK) {
        goto done;
    }
    editor_handle_key(&editor, key_new(KEY_ESC, 0));
    middle = range_point(rope_line_to_byte(editor.doc->text, editor.doc->text.newlines / 2) + 8);
    if (selection_from_ranges(&ctx->perm, &middle, 1, 0, &sel) != CX_OK ||
        document_set_selection(editor.doc, &sel) != CX_OK ||
        editor_render(&editor, &grid, &cursor) != CX_OK) {
        goto done;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        editor_handle_key(&editor, key_new((i % 2 != 0) ? 'k' : 'j', 0));
        if (editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    editor_destroy(&editor);
    return ns;
}
static double bench_editor_ordinary_small(BenchCtx *ctx) {
    return bench_editor_ordinary(ctx, KB(10));
}
static double bench_editor_ordinary_large(BenchCtx *ctx) {
    return bench_editor_ordinary(ctx, MB(10));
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
    ViewOptions options = {.cols = BENCH_TAB4, .wrap = wrap};
    View view = {.top_line = 0, .gutters = &BENCH_GUTTERS};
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
        view_scroll_to(&view, &d, range.head, W, H, options.cols, 5, wrap);
        if (how == BENCH_LONG_MOVE_WRAP) {
            i32 wrap_at = view_wrap_width(&view, &d, W);
            isize goal = -1;
            range = range_point(view_wrap_move(&view, &d, range.head, (i % 2 != 0) ? 1 : -1,
                                               wrap_at, options.cols, &goal));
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

// An editor 100x30 holding one line of 10 MB ("x = 1; " over and over), and
// the frame it draws after each key, status line included: with `typing`, a
// character typed at the line's end in insert mode, in an undo step of its
// own; otherwise, from the middle of the line, half a screen down and back up
// under soft wrap (C-d, C-u) and 80 columns right and back left without
// (8 0 l, 8 0 h). Per key and frame, after the first, which is reported apart.
static double bench_editor_long_line(BenchCtx *ctx, bool typing, bool wrap) {
    enum { N = 100, W = 100, H = 30, REPEAT = MB(10) / 7 };
    static Editor editor;
    static const char *const MOVES[2][2][3] = {{{"8", "0", "l"}, {"8", "0", "h"}},
                                               {{"C-d"}, {"C-u"}}};
    Err err = {0};
    StrBuf text;
    Grid grid;
    ViewCursor cursor;
    Selection sel;
    Range middle;
    u64 start = 0, end;
    double ns = -1.0;
    int i, k;
    arena_reset(&ctx->perm);
    arena_reset(&ctx->scratch);
    if (editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) return -1.0;
    editor_resize(&editor, W, H);
    editor.soft_wrap = wrap;
    strbuf_init(&text, &ctx->perm);
    for (i = 0; i < REPEAT; i++) {
        if (strbuf_append(&text, S("x = 1; ")) != CX_OK) goto done;
    }
    editor_handle_key(&editor, key_new('i', 0));
    if (command_insert_text(&editor, strbuf_str(&text)) != CX_OK ||
        grid_init(&grid, &ctx->perm, W, H) != CX_OK) {
        goto done;
    }
    editor_handle_key(&editor, key_new(KEY_ESC, 0));
    if (typing) {
        editor_handle_key(&editor, key_new('A', 0));
    } else {
        middle = range_new(text.len / 2, text.len / 2 + 1);
        if (selection_from_ranges(&ctx->perm, &middle, 1, 0, &sel) != CX_OK ||
            document_set_selection(editor.doc, &sel) != CX_OK) {
            goto done;
        }
    }
    start = clock_now_ns();
    for (i = 0; i <= N; i++) {
        if (i == 1) {
            fprintf(stderr, "  (first frame %.2f ms)\n", (double)(clock_now_ns() - start) / 1e6);
            start = clock_now_ns();
        }
        if (typing) {
            editor_handle_key(&editor, key_new('x', 0));
        } else {
            for (k = 0; k < 3 && MOVES[wrap][i % 2][k]; k++) {
                Key key;
                if (key_parse(str_from_cstr(MOVES[wrap][i % 2][k]), &key) != CX_OK) goto done;
                editor_handle_key(&editor, key);
            }
        }
        if (editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    editor_destroy(&editor);
    return ns;
}
// The column of a random position of a line of 10 MB ("x = 1;\t" over and
// over) from a column index that has walked the line once. Per lookup.
static double bench_column_index(BenchCtx *ctx) {
    enum { N = 10000, REPEAT = MB(10) / 7 };
    static ColumnIndex ci;
    StrBuf text;
    Rope r;
    u64 start, end, seed = 1;
    isize acc = 0;
    int i;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    for (i = 0; i < REPEAT; i++) {
        if (strbuf_append(&text, S("x = 1;\t")) != CX_OK) return -1.0;
    }
    if (rope_from_str(&ctx->ropes, strbuf_str(&text), &r) != CX_OK) return -1.0;
    ci = (ColumnIndex){0};
    acc += column_index_column(&ci, r, r.len, BENCH_TAB4);
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        acc += column_index_column(&ci, r, (isize)((seed >> 33) % (u64)r.len), BENCH_TAB4);
    }
    end = clock_now_ns();
    g_sink = (usize)acc;
    rope_release(&r);
    return (double)(end - start) / (double)N;
}

static double bench_editor_long_line_typing(BenchCtx *ctx) {
    return bench_editor_long_line(ctx, true, false);
}
static double bench_editor_long_line_typing_wrap(BenchCtx *ctx) {
    return bench_editor_long_line(ctx, true, true);
}
static double bench_editor_long_line_scroll(BenchCtx *ctx) {
    return bench_editor_long_line(ctx, false, false);
}
static double bench_editor_long_line_scroll_wrap(BenchCtx *ctx) {
    return bench_editor_long_line(ctx, false, true);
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
            .from = (isize)i * LINE,
            .to = (isize)i * LINE + 3,
            .severity = (DiagnosticSeverity)(i % 4)};
    }
    if (diagnostics_set(&diagnostics, 0, items, COUNT, (isize)COUNT * LINE) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        for (row = 0; row < H; row++) {
            isize from = (isize)(TOP + row) * LINE;
            DiagnosticSeverity worst = diagnostics_worst_in(&diagnostics, from, from + LINE);
            acc += (usize)worst;
        }
    }
    end = clock_now_ns();
    diagnostics_destroy(&diagnostics);
    g_sink = acc;
    return (double)(end - start) / ((double)N * (double)H);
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

// The torture files of the roadmap, and a large log for transactions. Each is
// generated at run time and written under BENCH_FIXTURE_DIR (in the build
// directory), then loaded as the editor loads a file.
typedef enum BenchFixture {
    BENCH_FIXTURE_JSON_LINE, // 10 MB on one line
    BENCH_FIXTURE_WIDE_LINES, // 40 lines of about 80,000 columns, most of them wide characters
    BENCH_FIXTURE_NESTED,    // C, a thousand blocks deep, each indented one level more
    BENCH_FIXTURE_LOG        // 100 MB of log lines
} BenchFixture;

// Makes the fixture `which`, writes it to its file and loads it into `d`
// (initialised here, to be destroyed by the caller on success). `*out_cursor` is
// where the benchmark for it puts the cursor. False if anything fails.
static bool bench_fixture_load(BenchCtx *ctx, BenchFixture which, Document *d,
                               isize *out_cursor) {
    static const char *const NAMES[] = {"json_line.json", "wide_lines.txt", "nested.c",
                                        "log_100mb.log"};
    static const Str UNIT = S_INIT("\xE6\xBC\xA2\xE5\xAD\x97\xE3\x81\x8B\xE3\x81\xAA"
                                   "\xED\x95\x9C\xEA\xB8\x80 ab ");
    enum { JSON_BYTES = MB(10), LOG_BYTES = MB(100), UNITS = 5000, WIDE_LINES = 40, DEPTH = 1000 };
    Str parts[2] = {S_INIT(BENCH_FIXTURE_DIR), {0}};
    Str path = {0};
    char buf[160];
    char indent[2 * DEPTH + 2];
    StrBuf text;
    File file;
    Err err = {0};
    bool ok = false;
    isize i;
    int n;
    parts[1] = str_from_cstr(NAMES[which]);
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    *out_cursor = 0;
    if (which == BENCH_FIXTURE_JSON_LINE) {
        if (strbuf_append(&text, S("[")) != CX_OK) return false;
        for (i = 0; text.len < JSON_BYTES; i++) {
            n = snprintf(buf, sizeof buf, "{\"id\":%u,\"name\":\"item-%u\",\"tags\":[\"a\",\"b\"],\"v\":1.5},",
                         (unsigned)i, (unsigned)(i % 977));
            if (strbuf_append(&text, (Str){(const u8 *)buf, n}) != CX_OK) return false;
        }
        if (strbuf_append(&text, S("null]")) != CX_OK) return false;
        *out_cursor = text.len;
    } else if (which == BENCH_FIXTURE_WIDE_LINES) {
        for (i = 0; i < (isize)WIDE_LINES * UNITS; i++) {
            if (strbuf_append(&text, UNIT) != CX_OK) return false;
            if (i % UNITS == UNITS - 1 && strbuf_append(&text, S("\n")) != CX_OK) return false;
        }
        *out_cursor = (WIDE_LINES / 2) * (UNITS * UNIT.len + 1) + (UNITS / 2) * UNIT.len;
    } else if (which == BENCH_FIXTURE_NESTED) {
        if (strbuf_append(&text, S("void f(int x) {\n")) != CX_OK) return false;
        memset(indent, ' ', sizeof indent);
        for (i = 0; i < DEPTH; i++) {
            if (i == DEPTH - 1) *out_cursor = text.len;
            n = snprintf(buf, sizeof buf, "if (x > %u) {\n", (unsigned)i);
            if (strbuf_append(&text, (Str){(const u8 *)indent, 2 * i + 2}) != CX_OK ||
                strbuf_append(&text, (Str){(const u8 *)buf, n}) != CX_OK) {
                return false;
            }
        }
        for (i = DEPTH; i > 0; i--) {
            if (strbuf_append(&text, (Str){(const u8 *)indent, 2 * i}) != CX_OK ||
                strbuf_append(&text, S("}\n")) != CX_OK) {
                return false;
            }
        }
        if (strbuf_append(&text, S("}\n")) != CX_OK) return false;
    } else {
        for (i = 0; text.len < LOG_BYTES; i++) {
            n = snprintf(buf, sizeof buf,
                         "2026-12-11T10:15:%02u.%03u INFO  worker-%u request %u took %u ms path=/api/v1/items/%u status=200\n",
                         (unsigned)(i % 60), (unsigned)(i % 1000), (unsigned)(i % 16),
                         (unsigned)i, (unsigned)(i % 400), (unsigned)(i * 7 % 100000));
            if (strbuf_append(&text, (Str){(const u8 *)buf, n}) != CX_OK) return false;
        }
        *out_cursor = text.len / 2;
    }
    if (dir_create_all(&ctx->scratch, S(BENCH_FIXTURE_DIR)) != CX_OK ||
        str_join(&ctx->scratch, parts, 2, S("/"), &path) != CX_OK ||
        file_open(&ctx->scratch, path, FILE_CREATE, &file, &err) != CX_OK) {
        return false;
    }
    ok = file_write(&file, strbuf_str(&text)) == CX_OK;
    file_close(&file);
    if (!ok) return false;
    if (document_init(d, &ctx->ropes, MB(256), 0) != CX_OK) return false;
    if (document_load(d, &ctx->scratch, path, 0, &err) != CX_OK) {
        document_destroy(d);
        return false;
    }
    arena_reset(&ctx->scratch);
    return true;
}

// A frame of 100x30 of a torture file, scrolled to the cursor and drawn as
// the editor does. Per frame, after the first, which is reported apart.
static double bench_torture_frame(BenchCtx *ctx, BenchFixture which) {
    enum { N = 20, W = 100, H = 30 };
    static Document d;
    const Theme theme = theme_default();
    ViewOptions options = {.cols = BENCH_TAB4, .wrap = which == BENCH_FIXTURE_WIDE_LINES};
    View view = {.top_line = 0, .gutters = &BENCH_GUTTERS};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Range range;
    Grid grid;
    Language *c = NULL;
    Languages *languages = which == BENCH_FIXTURE_NESTED ? bench_languages(ctx, &c) : NULL;
    u64 start, end;
    double ns = -1.0;
    isize at;
    int i;
    if (which == BENCH_FIXTURE_NESTED && !languages) return -1.0;
    if (!bench_fixture_load(ctx, which, &d, &at)) return -1.0;
    range = range_point(at);
    if (grid_init(&grid, &ctx->scratch, W, H) != CX_OK ||
        selection_from_ranges(&ctx->scratch, &range, 1, 0, &sel) != CX_OK ||
        document_set_selection(&d, &sel) != CX_OK) {
        goto done;
    }
    if (languages) {
        start = clock_now_ns();
        document_set_language(&d, c);
        if (syntax_update(&d.syntax, languages, &ctx->scratch, d.text, 60000, NULL, NULL) !=
            CX_OK) {
            goto done;
        }
        fprintf(stderr, "  (parse %.2f ms)\n", (double)(clock_now_ns() - start) / 1e6);
    }
    start = clock_now_ns();
    for (i = 0; i <= N; i++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        if (i == 1) {
            fprintf(stderr, "  (first frame %.2f ms)\n", (double)(clock_now_ns() - start) / 1e6);
            start = clock_now_ns();
        }
        range = selection_primary(&d.selection);
        view_scroll_to(&view, &d, range.head, W, H, options.cols, 5, options.wrap);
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

static double bench_torture_json_line(BenchCtx *ctx) {
    return bench_torture_frame(ctx, BENCH_FIXTURE_JSON_LINE);
}
static double bench_torture_wide_lines(BenchCtx *ctx) {
    return bench_torture_frame(ctx, BENCH_FIXTURE_WIDE_LINES);
}
static double bench_torture_nested(BenchCtx *ctx) {
    return bench_torture_frame(ctx, BENCH_FIXTURE_NESTED);
}

// How bench_transaction_large changes the 100 MB log, and what it times.
typedef enum BenchTransaction {
    BENCH_TX_ONE_EDIT,   // one insertion in the middle, as typing makes: per edit
    BENCH_TX_MANY_EDITS, // a change set of 10,000 insertions, built, applied and ended: per apply
    BENCH_TX_UNDO        // undoing that change set: per undo
} BenchTransaction;

// Transactions on a document of 100 MB. The 10,000-edit change set is undone
// after each apply, so that every round starts from the loaded text.
static double bench_transaction_large(BenchCtx *ctx, BenchTransaction how) {
    enum { EDITS = 10000, ROUNDS = 5, KEYS = 200 };
    static Document d;
    TextEdit *edits;
    isize cursor, lines, i;
    u64 spent = 0, start;
    int round, rounds = how == BENCH_TX_ONE_EDIT ? KEYS : ROUNDS;
    double ns = -1.0;
    if (!bench_fixture_load(ctx, BENCH_FIXTURE_LOG, &d, &cursor)) return -1.0;
    lines = rope_line_count(d.text);
    edits = arena_push(&ctx->scratch, (usize)EDITS * sizeof *edits, 8);
    if (!edits) goto done;
    for (i = 0; i < EDITS; i++) {
        isize at = rope_line_to_byte(d.text, i * (lines / EDITS));
        edits[i] = (TextEdit){at, at, S("xx")};
    }
    for (round = 0; round < rounds; round++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        Transaction t = {{0}, {0}};
        bool moved = false;
        TextEdit one = {cursor + round, cursor + round, S("x")};
        start = clock_now_ns();
        if (changeset_from_edits(&ctx->perm, d.text.len, how == BENCH_TX_ONE_EDIT ? &one : edits,
                                 how == BENCH_TX_ONE_EDIT ? 1 : EDITS, &t.changes) != CX_OK ||
            document_apply(&d, &t) != CX_OK) {
            goto done;
        }
        if (how != BENCH_TX_ONE_EDIT && document_commit(&d, 0) != CX_OK) goto done;
        if (how != BENCH_TX_UNDO) spent += clock_now_ns() - start;
        arena_rewind(mark);
        if (how == BENCH_TX_ONE_EDIT) continue;
        start = clock_now_ns();
        if (document_history_move(&d, &ctx->scratch, 0, HISTORY_UNDO, 0, &moved) != CX_OK ||
            !moved) {
            goto done;
        }
        if (how == BENCH_TX_UNDO) spent += clock_now_ns() - start;
    }
    ns = (double)spent / (double)rounds;
done:
    document_destroy(&d);
    return ns;
}

static double bench_transaction_one_edit(BenchCtx *ctx) {
    return bench_transaction_large(ctx, BENCH_TX_ONE_EDIT);
}
static double bench_transaction_many_edits(BenchCtx *ctx) {
    return bench_transaction_large(ctx, BENCH_TX_MANY_EDITS);
}
static double bench_transaction_undo(BenchCtx *ctx) {
    return bench_transaction_large(ctx, BENCH_TX_UNDO);
}

// Presses keys given in notation, separated by spaces ("g e"). False if one
// cannot be read.
static bool bench_press(Editor *ed, const char *keys) {
    const char *p = keys;
    while (*p) {
        const char *start;
        Key key;
        while (*p == ' ') p++;
        start = p;
        while (*p && *p != ' ') p++;
        if (p > start) {
            if (key_parse((Str){(const u8 *)start, p - start}, &key) != CX_OK) return false;
            editor_handle_key(ed, key);
        }
    }
    return true;
}

static void bench_count_wake(void *user) {
    *(int *)user += 1;
}

// A log of `size` bytes called `name` under BENCH_FIXTURE_DIR, written once
// and kept for later runs: line i (from 0) says "request i". Its path, in
// `ctx->perm`, goes to `*out`. False if it cannot be written. Resets
// `ctx->scratch`.
static bool bench_log_file(BenchCtx *ctx, i64 size, Str name, Str *out) {
    enum { PIECE = MB(4) };
    Str parts[2] = {S_INIT(BENCH_FIXTURE_DIR), name};
    FileStat disk;
    StrBuf text;
    File file;
    Err err = {0};
    char buf[192];
    u64 start = clock_now_ns();
    i64 lines = 0, written = 0;
    int n;
    bool ok = true;
    arena_reset(&ctx->scratch);
    if (dir_create_all(&ctx->scratch, S(BENCH_FIXTURE_DIR)) != CX_OK ||
        str_join(&ctx->perm, parts, 2, S("/"), out) != CX_OK) {
        return false;
    }
    if (file_stat(&ctx->scratch, *out, &disk) == CX_OK && disk.size >= size) return true;
    if (file_open(&ctx->scratch, *out, FILE_CREATE, &file, &err) != CX_OK) return false;
    strbuf_init(&text, &ctx->scratch);
    while (ok && written < size) {
        n = snprintf(buf, sizeof buf,
                     "2026-12-11T10:15:%02u.%03u INFO  worker-%u request %u took %u ms "
                     "path=/api/v1/items/%u status=200\n",
                     (unsigned)(lines % 60), (unsigned)(lines % 1000), (unsigned)(lines % 16),
                     (unsigned)lines, (unsigned)(lines % 400), (unsigned)(lines * 7 % 100000));
        ok = strbuf_append(&text, (Str){(const u8 *)buf, n}) == CX_OK;
        lines++;
        written += n;
        if (ok && (text.len >= PIECE || written >= size)) {
            ok = file_write(&file, strbuf_str(&text)) == CX_OK;
            text.len = 0;
        }
    }
    file_close(&file);
    arena_reset(&ctx->scratch);
    if (ok) {
        fprintf(stderr, "  (wrote %.*s in %.2f s)\n", (int)name.len, (const char *)name.ptr,
                (double)(clock_now_ns() - start) / 1e9);
    }
    return ok;
}

typedef enum BenchSearch {
    BENCH_SEARCH_FAR,      // "/request N ", N nine tenths of the way down, from the top
    BENCH_SEARCH_BACKWARD, // "?request N ", N a tenth of the way down, from the end
    BENCH_SEARCH_PATTERN   // "/request\sN\s", as the first
} BenchSearch;

// A search typed over a log of `size` bytes in an editor with an event loop,
// the keys one straight after the other as from someone typing fast. The row
// is the slowest key: the longest the main thread is held. Printed: all the
// keys together, the time from the last key until its match is shown (the
// loop turned until no job is left) and what enter then takes. Fails if the
// match shown, or the one enter goes to, is not on line N.
static double bench_search_typed(BenchCtx *ctx, i64 size, Str name, BenchSearch what) {
    enum { W = 100, H = 30 };
    static Editor editor;
    Str path = {0};
    Arena loop_arena = {0};
    Loop *loop = NULL;
    Grid grid;
    ViewCursor cursor;
    Err err = {0};
    char pattern[64];
    u64 start, typed, shown, slowest = 0;
    double ns = -1.0;
    isize target;
    int wakes = 0, n, k;
    arena_reset(&ctx->perm);
    if (!bench_log_file(ctx, size, name, &path) ||
        editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) {
        return -1.0;
    }
    editor_resize(&editor, W, H);
    if (arena_init(&loop_arena, MB(4)) != CX_OK || grid_init(&grid, &ctx->perm, W, H) != CX_OK ||
        loop_create(&loop_arena, &loop, &err) != CX_OK) {
        goto done;
    }
    editor_attach_loop(&editor, loop, bench_count_wake, &wakes);
    if (editor_open(&editor, path, &err) != CX_OK) goto done;
    while (editor.doc->load) loop_turn(loop);
    target = rope_line_count(editor.doc->text) / 10 * (what == BENCH_SEARCH_BACKWARD ? 1 : 9);
    n = snprintf(pattern, sizeof pattern,
                 what == BENCH_SEARCH_PATTERN ? "request\\s%u\\s" : "request %u ", (unsigned)target);
    if (!bench_press(&editor, what == BENCH_SEARCH_BACKWARD ? "g e ?" : "g g /") ||
        editor_render(&editor, &grid, &cursor) != CX_OK) {
        goto done;
    }
    start = clock_now_ns();
    for (k = 0; k < n; k++) {
        u64 key_start = clock_now_ns();
        editor_handle_key(&editor, key_new((u8)pattern[k], 0));
        key_start = clock_now_ns() - key_start;
        if (key_start > slowest) slowest = key_start;
    }
    typed = clock_now_ns();
    while (job_live_count(loop) > 0) loop_turn(loop);
    if (editor_render(&editor, &grid, &cursor) != CX_OK ||
        rope_byte_to_line(editor.doc->text, selection_primary(&editor.doc->selection).head) !=
            target) {
        goto done;
    }
    shown = clock_now_ns();
    if (!bench_press(&editor, "enter") || editor_render(&editor, &grid, &cursor) != CX_OK ||
        rope_byte_to_line(editor.doc->text, selection_primary(&editor.doc->selection).head) !=
            target) {
        goto done;
    }
    fprintf(stderr, "  (%d keys %.2f ms, then shown after %.2f ms, enter and its frame %.2f ms)\n",
            n, (double)(typed - start) / 1e6, (double)(shown - typed) / 1e6,
            (double)(clock_now_ns() - shown) / 1e6);
    ns = (double)slowest;
done:
    editor_destroy(&editor);
    if (loop) {
        if (loop_run(loop) != CX_OK) ns = -1.0;
        loop_destroy(loop);
    }
    if (loop_arena.base) arena_destroy(&loop_arena);
    return ns;
}

static double bench_search_far(BenchCtx *ctx) {
    return bench_search_typed(ctx, (i64)MB(100), S("log_100mb.log"), BENCH_SEARCH_FAR);
}
static double bench_search_backward(BenchCtx *ctx) {
    return bench_search_typed(ctx, (i64)MB(100), S("log_100mb.log"), BENCH_SEARCH_BACKWARD);
}
static double bench_search_pattern(BenchCtx *ctx) {
    return bench_search_typed(ctx, (i64)MB(100), S("log_100mb.log"), BENCH_SEARCH_PATTERN);
}

// The same over the 1 GB log. Skipped, as 0, unless CELIX_BENCH_HUGE is set.
static double bench_search_huge(BenchCtx *ctx, BenchSearch what) {
    if (!getenv("CELIX_BENCH_HUGE")) return 0.0;
    return bench_search_typed(ctx, (i64)GB(1), S("log_1gb.log"), what);
}
static double bench_search_huge_far(BenchCtx *ctx) {
    return bench_search_huge(ctx, BENCH_SEARCH_FAR);
}
static double bench_search_huge_backward(BenchCtx *ctx) {
    return bench_search_huge(ctx, BENCH_SEARCH_BACKWARD);
}
static double bench_search_huge_pattern(BenchCtx *ctx) {
    return bench_search_huge(ctx, BENCH_SEARCH_PATTERN);
}

// A log of 1 GB, written under BENCH_FIXTURE_DIR (once; kept for later runs)
// and opened in an editor 100x30 with an event loop, as a person would: the
// time to the first frame, to the first text on screen, and until the file
// is loaded, drawing a frame whenever the editor asks; then a search for a
// line near the end (all of it and its slowest key), and a jump to the end,
// each with its frame. Printed;
// the row is the time until loaded. Skipped, as 0, unless CELIX_BENCH_HUGE
// is set: it needs the disk, a gigabyte of memory and some seconds.
static double bench_huge_log(BenchCtx *ctx) {
    enum { W = 100, H = 30 };
    static Editor editor;
    Str path = {0};
    Arena loop_arena = {0};
    Loop *loop = NULL;
    Grid grid;
    ViewCursor cursor;
    Err err = {0};
    char buf[192];
    u64 start, first_frame, first_text = 0, loaded, at, slowest = 0;
    double ns = -1.0;
    i64 lines;
    int wakes = 0, frames = 0, n, k;
    if (!getenv("CELIX_BENCH_HUGE")) {
        fprintf(stderr, "  (1 GB log skipped: set CELIX_BENCH_HUGE to run it)\n");
        return 0.0;
    }
    arena_reset(&ctx->perm);
    if (!bench_log_file(ctx, (i64)GB(1), S("log_1gb.log"), &path) ||
        editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) {
        return -1.0;
    }
    editor_resize(&editor, W, H);
    if (arena_init(&loop_arena, MB(4)) != CX_OK || grid_init(&grid, &ctx->perm, W, H) != CX_OK ||
        loop_create(&loop_arena, &loop, &err) != CX_OK) {
        goto done;
    }
    editor_attach_loop(&editor, loop, bench_count_wake, &wakes);

    start = clock_now_ns();
    if (editor_open(&editor, path, &err) != CX_OK ||
        editor_render(&editor, &grid, &cursor) != CX_OK) {
        goto done;
    }
    first_frame = clock_now_ns();
    while (editor.doc->load) {
        loop_turn(loop);
        if (wakes > 0) {
            wakes = 0;
            frames++;
            if (editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
            if (!first_text && editor.doc->text.len > 0) first_text = clock_now_ns();
        }
    }
    loaded = clock_now_ns();
    if (editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
    fprintf(stderr, "  (first frame %.2f ms, first text %.2f ms, loaded %.2f s in %d frames, "
                    "%.0f MB of rope nodes)\n",
            (double)(first_frame - start) / 1e6, (double)(first_text - start) / 1e6,
            (double)(loaded - start) / 1e9, frames, (double)editor.rope_arena.peak / 1e6);

    lines = rope_line_count(editor.doc->text);
    at = clock_now_ns();
    if (!bench_press(&editor, "/ r e q u e s t space")) goto done;
    n = snprintf(buf, sizeof buf, "%u", (unsigned)(lines - 10));
    for (k = 0; k <= n + 1; k++) {
        char key[8] = {buf[k], 0};
        u64 key_start = clock_now_ns();
        if (k >= n) memcpy(key, k == n ? "space" : "enter", 6);
        if (!bench_press(&editor, key)) goto done;
        key_start = clock_now_ns() - key_start;
        if (key_start > slowest) slowest = key_start;
    }
    if (editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
    fprintf(stderr, "  (search for line %u, typed: %.2f ms, slowest key %.2f ms; at line %u)\n",
            (unsigned)(lines - 10), (double)(clock_now_ns() - at) / 1e6, (double)slowest / 1e6,
            (unsigned)rope_byte_to_line(editor.doc->text,
                                        selection_primary(&editor.doc->selection).head));
    if (!bench_press(&editor, "g g") || editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
    at = clock_now_ns();
    if (!bench_press(&editor, "g e") || editor_render(&editor, &grid, &cursor) != CX_OK) goto done;
    fprintf(stderr, "  (jump to the end and its frame %.3f ms)\n",
            (double)(clock_now_ns() - at) / 1e6);
    ns = (double)(loaded - start);
done:
    editor_destroy(&editor);
    if (loop) {
        if (loop_run(loop) != CX_OK) ns = -1.0;
        loop_destroy(loop);
    }
    if (loop_arena.base) arena_destroy(&loop_arena);
    return ns;
}

// 100,000 cursors, one on each line, and a character typed at every one before
// each frame (the change set, the cursors carried through it, and the frame
// at the top of the document). With `kept`, as after `i`: the selection the
// cursors came from, a character wide each, is parked in the document and
// carried through every change as well. Per key.
static double bench_selections_typing_how(BenchCtx *ctx, bool kept) {
    enum { N = 10, LINES = 100000, W = 80, H = 24 };
    static const Str LINE = S_INIT("x = 1;\n");
    static Document d;
    static DocumentSelection parked;
    const Theme theme = theme_default();
    const ViewOptions options = {.cols = BENCH_TAB4};
    View view = {.top_line = 0, .gutters = &BENCH_GUTTERS};
    ViewCursor cursor;
    Status highlight;
    Selection sel;
    Range *ranges;
    TextEdit *edits;
    StrBuf text;
    Grid grid;
    u64 start, end;
    double ns = -1.0;
    isize i;
    int round;
    arena_reset(&ctx->scratch);
    strbuf_init(&text, &ctx->scratch);
    ranges = arena_push(&ctx->scratch, (usize)LINES * sizeof *ranges, 8);
    edits = arena_push(&ctx->scratch, (usize)LINES * sizeof *edits, 8);
    if (!ranges || !edits) return -1.0;
    for (i = 0; i < LINES; i++) {
        if (strbuf_append(&text, LINE) != CX_OK) return -1.0;
        ranges[i] = range_new(i * LINE.len + 2, i * LINE.len + 3);
    }
    if (selection_from_ranges(&ctx->scratch, ranges, LINES, 0, &sel) != CX_OK ||
        grid_init(&grid, &ctx->scratch, W, H) != CX_OK ||
        document_init(&d, &ctx->ropes, MB(256), 0) != CX_OK) {
        return -1.0;
    }
    rope_release(&d.text);
    if (rope_from_str(&ctx->ropes, strbuf_str(&text), &d.text) != CX_OK ||
        document_set_selection(&d, &sel) != CX_OK ||
        (kept && document_park_selection(&d, &parked) != CX_OK)) {
        goto done;
    }
    for (i = 0; i < LINES; i++) ranges[i] = range_point(ranges[i].anchor);
    if (selection_from_ranges(&ctx->scratch, ranges, LINES, 0, &sel) != CX_OK ||
        document_set_selection(&d, &sel) != CX_OK) {
        goto done;
    }
    start = clock_now_ns();
    for (round = 0; round < N; round++) {
        ArenaMark mark = arena_mark(&ctx->perm);
        Transaction t = {{0}, {0}};
        for (i = 0; i < LINES; i++) {
            isize at = d.selection.items[i].head;
            edits[i] = (TextEdit){at, at, S("y")};
        }
        if (changeset_from_edits(&ctx->perm, d.text.len, edits, LINES, &t.changes) != CX_OK ||
            document_apply(&d, &t) != CX_OK ||
            view_render(&view, &d, &d.selection, &theme, &ctx->perm, options, &grid, 0, 0, W, H,
                        &cursor, &highlight) != CX_OK) {
            goto done;
        }
        arena_rewind(mark);
    }
    end = clock_now_ns();
    ns = (double)(end - start) / (double)N;
done:
    document_destroy(&d);
    document_selection_destroy(&parked);
    return ns;
}

static double bench_selections_typing(BenchCtx *ctx) {
    return bench_selections_typing_how(ctx, false);
}
static double bench_selections_typing_kept(BenchCtx *ctx) {
    return bench_selections_typing_how(ctx, true);
}

// Full editor frame with an open docked immediate-mode plugin panel drawing
// a virtualized 10,000-item list (only visible rows call Lua). Per frame.
static double bench_plugin_panel_frame(BenchCtx *ctx) {
    static const char *const LUA =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'bench_panel',\n"
        "    setup = function()\n"
        "        local win = cx.ui.window({\n"
        "            id = 'b', kind = 'panel', side = 'bottom', size = 12, title = 'List',\n"
        "        })\n"
        "        win:draw(function(ui)\n"
        "            ui.list(10000, function(i, cell)\n"
        "                cell.text('row ' .. i .. ': some sample item text', 'ui.text')\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    enum { N = 200, W = 100, H = 40 };
    static Editor editor;
    static Plugins plugins;
    PluginsPaths paths = {S_INIT(BENCH_FIXTURE_DIR "/plugin_panel/plugins"),
                          S_INIT(BENCH_FIXTURE_DIR "/plugin_panel/installed"),
                          S_INIT(BENCH_FIXTURE_DIR "/plugin_panel/plugins.log")};
    Grid grid;
    ViewCursor cursor;
    Err err = {0};
    u64 start, end;
    int i;

    arena_reset(&ctx->perm);
    arena_reset(&ctx->scratch);
    if (dir_create_all(&ctx->scratch, paths.plugins) != CX_OK ||
        file_write_replacing(&ctx->scratch, S(BENCH_FIXTURE_DIR "/plugin_panel/plugins/p.lua"),
                             str_from_cstr(LUA), &err) != CX_OK ||
        editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) {
        return -1.0;
    }
    editor_resize(&editor, W, H);
    if (grid_init(&grid, &ctx->perm, W, H) != CX_OK ||
        plugins_start(&plugins, &editor, &ctx->perm, &paths, &err) != CX_OK ||
        editor_render(&editor, &grid, &cursor) != CX_OK) {
        plugins_destroy(&plugins);
        editor_destroy(&editor);
        return -1.0;
    }
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (editor_render(&editor, &grid, &cursor) != CX_OK) {
            plugins_destroy(&plugins);
            editor_destroy(&editor);
            return -1.0;
        }
    }
    end = clock_now_ns();
    g_sink = (usize)grid.cells[0].width;
    plugins_destroy(&plugins);
    editor_destroy(&editor);
    return (double)(end - start) / (double)N;
}

// Starting and tearing down a realistic 8-plugin configuration (2 eager,
// 6 lazy) from bench/plugins_config/plugins. Per start+destroy.
static double bench_plugins_realistic(BenchCtx *ctx) {
    static const PluginsPaths DIRS = {S_INIT(BENCH_REPO_ROOT "/bench/plugins_config/plugins"),
                                      {0}, {0}};
    static Editor editor;
    static Plugins plugins;
    enum { N = 50 };
    Err err = {0};
    u64 start, end;
    int i;

    arena_reset(&ctx->perm);
    arena_reset(&ctx->scratch);
    if (editor_init(&editor, &ctx->perm, &ctx->scratch, &err) != CX_OK) return -1.0;
    start = clock_now_ns();
    for (i = 0; i < N; i++) {
        if (plugins_start(&plugins, &editor, &ctx->perm, &DIRS, &err) != CX_OK ||
            plugins.list.len != 8 || plugins.problems != 0) {
            plugins_destroy(&plugins);
            editor_destroy(&editor);
            return -1.0;
        }
        plugins_destroy(&plugins);
    }
    end = clock_now_ns();
    editor_destroy(&editor);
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
    {"heap alloc+free 64B", bench_heap_alloc_free},
    {"array push u64", bench_array_push},
    {"hashmap put+get, 64K string keys", bench_hashmap_str},
    {"hashmap put+get, 64K integer keys", bench_hashmap_int},
    {"str id intern, 4096 words (hit)", bench_str_id_intern},
    {"bitset set+test, 64K bits", bench_bitset},
    {"str_split, 12 pieces (per piece)", bench_str_split},
    {"number parse + format i64", bench_number_parse_format},
    {"utf8_count ASCII (per byte)", bench_utf8_count_ascii},
    {"utf8_count mixed (per byte)", bench_utf8_count_mixed},
    {"grapheme width ASCII (per byte)", bench_grapheme_width_ascii},
    {"grapheme width mixed (per byte)", bench_grapheme_width_mixed},
    {"rope build 4MiB (per byte)", bench_rope_build},
    {"rope iterate 4MiB (per byte)", bench_rope_iterate},
    {"rope flatten 4MiB (per byte)", bench_rope_flatten},
    {"regex compile", bench_regex_compile},
    {"regex from lua pattern", bench_regex_from_lua},
    {"nvim-treesitter list, find 1 of 300", bench_nvim_parsers_find},
    {"regex scan, literal (per byte)", bench_regex_scan_literal},
    {"regex scan, pattern (per byte)", bench_regex_scan_pattern},
    {"search none, copied (per byte)", bench_regex_document_copied},
    {"search none, rope (per byte)", bench_regex_document_rope},
    {"search all \\w+, copied (per byte)", bench_regex_every_copied},
    {"search all \\w+, rope (per byte)", bench_regex_every_rope},
    {"fuzzy score, one path", bench_fuzzy_score},
    {"glob match, one path", bench_glob_match_path},
    {"picker filter, 50000 paths", bench_picker_filter},
    {"picker typing, 50000 paths", bench_picker_typing},
    {"picker, 200000 paths, 1 letter", bench_picker_worst},
    {"language load, C", bench_language_load},
    {"languages.toml read, the built-in list", bench_languages_read},
    {"first frame, C file, C not loaded", bench_first_frame_unloaded},
    {"parse C, command.c, per byte", bench_parse_source},
    {"parse C, 4 MB file, per byte", bench_parse_large},
    {"reparse after one character", bench_reparse},
    {"highlight 50 lines", bench_highlight},
    {"highlight 50 lines, not kept", bench_highlight_fresh},
    {"highlight 20 lines, 800 deep", bench_rainbow_off},
    {"highlight 20 lines, 800 deep, rainbow", bench_rainbow_on},
    {"key + highlight, 2000 layers", bench_layers_frame},
    {"definition from the tree, command.c", bench_locals_definition},
    {"pair from the tree, 4 MB file", bench_tree_pair},
    {"syntax windowed update + highlight, 10 MB C file, jump", bench_syntax_windowed_jump},
    {"file walk, this repository", bench_file_walk},
    {"rope insert char, random pos", bench_rope_insert_char},
    {"rope insert char, typing", bench_rope_insert_typing},
    {"rope line -> byte lookup", bench_rope_line_lookup},
    {"rope two slices + concat, 4 MiB", bench_rope_slice_concat},
    {"changeset apply, cursor per 8 lines, 4 MiB", bench_changeset_apply_dense},
    {"changeset apply, cursor per 676 lines, 4 MiB", bench_changeset_apply_sparse},
    {"document typing, one cursor (per key)", bench_document_typing},
    {"typing after a 10 MB paste, same step, at end", bench_typing_after_paste_end},
    {"typing after a 10 MB paste, same step, middle", bench_typing_after_paste_middle},
    {"text_detect_indent, command.c", bench_detect_indent},
    {"text_trailing_start, command.c (per line)", bench_trailing_start},
    {"text_tidy_changes, command.c (per line)", bench_tidy_changes},
    {"editorconfig_apply, typical file", bench_editorconfig},
    {"base64_encode 64 KiB (per byte)", bench_base64},
    {"encoding_encode UTF-16LE, mixed (per byte)", bench_encode_utf16},
    {"encoding_decode UTF-16LE, mixed (per byte)", bench_decode_utf16},
    {"text_is_utf8 4 MiB, mixed (per byte)", bench_text_is_utf8},
    {"matching bracket, 256 KB apart (per byte)", bench_matching_bracket},
    {"open bracket before, none, 256 KB (per byte)", bench_open_before},
    {"lsp_units_to_bytes, UTF-16, 200 cols", bench_units_to_bytes},
    {"str_find, 64 KB, near misses (per byte)", bench_str_find},
    {"str_ends_with, file names", bench_str_ends_with},
    {"editor_init (keymaps, document)", bench_editor_init},
    {"lua: create interpreter, close", bench_interp_create},
    {"plugins: start, one trivial file", bench_plugins_start},
    {"plugins: command, empty Lua fn", bench_plugin_command},
    {"config load, typical file", bench_config_load},
    {"health_probe (PATH walk)", bench_health_probe},
    {"lsp frame, 1 KB messages, per message", bench_lsp_frame},
    {"lsp position <-> offset, UTF-16, 200 cols", bench_lsp_position},
    {"soft wrap, 64 KB line, 80 cols (per row)", bench_wrap_rows},
    {"soft wrap, same, virtual text every 16 B (per row)", bench_wrap_rows_virtual},
    {"soft wrap, row of a position in a 10 MB line", bench_wrap_row_far},
    {"number find + add one", bench_number_add},
    {"layout place, 16 windows", bench_layout_place},
    {"comment toggle, 50 lines, both", bench_comment_toggle},
    {"line edit insert/move/delete", bench_line_edit},
    {"line history add + get", bench_line_history},
    {"text hash 16MiB (per byte)", bench_text_hash},
    {"history log encode+decode, 1000-cursor revision", bench_history_log_record},
    {"undo log flush, one typed character, on the main thread", bench_undo_flush_in_place},
    {"undo log flush, same, flushed by a job (main thread's part)", bench_undo_flush_job},
    {"reflow to 72 columns (per byte)", bench_reflow},
    {"take apart a :s command line", bench_substitute_parse},
    {"markdown_to_text, hover answer (per byte)", bench_markdown},
    {"markdown_parse, hover answer (per byte)", bench_markdown_parse},
    {"snippet_parse, completion snippet (per byte)", bench_snippet},
    {"line breaks LF -> CRLF (per byte)", bench_convert_line_breaks},
    {"autopair typed + closer", bench_autopair},
    {"motion word starts", bench_word_starts},
    {"motion next sub-word start (per part)", bench_subword_starts},
    {"date find + add one day", bench_date_add},
    {"jump label assign", bench_jump_labels},
    {"jump label assign matches", bench_jump_label_matches},
    {"diff 100000 lines, 100 hunks (per line)", bench_diff_lines},
    {"encode frame, 80x24, one line", bench_encode_frame},
    {"theme scope of a capture, 200 names", bench_theme_scope_for},
    {"view frame, 100000 selections", bench_view_many_selections},
    {"view frame, ordinary lines, 10 KB file", bench_view_ordinary_small},
    {"view frame, ordinary lines, 10 MB file", bench_view_ordinary_large},
    {"editor frame, ordinary lines, 10 KB file, j/k", bench_editor_ordinary_small},
    {"editor frame, ordinary lines, 10 MB file, j/k", bench_editor_ordinary_large},
    {"semantic tokens, full answer (per token)", bench_tokens_apply},
    {"semantic tokens, full answer on the main thread (per token)", bench_tokens_main_thread},
    {"view frame, 300000 semantic tokens", bench_tokens_frame},
    {"view frame, 120000 decorations", bench_decorations_frame},
    {"document typing, 120000 decorations (per key)", bench_decorations_typing},
    {"document typing, 120000 decorations, far ends by turns (per key)",
     bench_decorations_typing_far},
    {"view frame, 1 MB line, at end", bench_view_long_line_end},
    {"view frame, 1 MB line, at end, wrap", bench_view_long_line_end_wrap},
    {"view frame, 1 MB line, typing at end", bench_view_long_line_typing},
    {"view frame, 1 MB C line, at start", bench_view_long_line_colour},
    {"view frame, 1 MB C line, at end, wrap", bench_view_long_line_colour_wrap},
    {"j/k under soft wrap, 1 MB line (per move)", bench_view_long_line_move_wrap},
    {"column index lookup, 10 MB line", bench_column_index},
    {"editor frame, 10 MB line, typing at end", bench_editor_long_line_typing},
    {"editor frame, 10 MB line, typing at end, wrap", bench_editor_long_line_typing_wrap},
    {"editor frame, 10 MB line, scrolling in middle", bench_editor_long_line_scroll},
    {"editor frame, 10 MB line, scrolling in middle, wrap", bench_editor_long_line_scroll_wrap},
    {"diagnostics worst in row, 100000", bench_diagnostics_row},
    {"document uri, per buffer per frame", bench_document_uri},
    {"frame, 10 MB JSON on one line", bench_torture_json_line},
    {"frame, wide characters, 80000-column lines, wrap", bench_torture_wide_lines},
    {"frame, C 1000 blocks deep, parsed", bench_torture_nested},
    {"transaction, 100 MB, one edit", bench_transaction_one_edit},
    {"transaction, 100 MB, 10000 edits (apply)", bench_transaction_many_edits},
    {"undo, 100 MB, 10000 edits", bench_transaction_undo},
    {"100000 cursors, type + frame (per key)", bench_selections_typing},
    {"100000 cursors after i, type + frame (per key)", bench_selections_typing_kept},
    {"100 MB log, search typed, match far on, slowest key", bench_search_far},
    {"100 MB log, search typed backward, slowest key", bench_search_backward},
    {"100 MB log, search typed, a pattern, slowest key", bench_search_pattern},
    {"1 GB log, open until loaded (CELIX_BENCH_HUGE)", bench_huge_log},
    {"1 GB log, search typed, match far on, slowest key (CELIX_BENCH_HUGE)", bench_search_huge_far},
    {"1 GB log, search typed backward, slowest key (CELIX_BENCH_HUGE)",
     bench_search_huge_backward},
    {"1 GB log, search typed, a pattern, slowest key (CELIX_BENCH_HUGE)",
     bench_search_huge_pattern},
    {"editor frame, plugin panel (10k list)", bench_plugin_panel_frame},
    {"plugins_start (8 realistic plugins)", bench_plugins_realistic},
};

// With an argument, runs only the rows whose names contain it.
int main(int argc, char **argv) {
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
        double ns;
        if (argc > 1 && str_find(str_from_cstr(BENCHES[i].name), str_from_cstr(argv[1])) < 0) {
            continue;
        }
        ns = BENCHES[i].fn(&ctx);
        if (ns < 0) {
            printf("%-34s %14s\n", BENCHES[i].name, "FAILED");
            failed = 1;
        } else {
            printf("%-34s %14.2f\n", BENCHES[i].name, ns);
        }
    }
    return failed;
}
