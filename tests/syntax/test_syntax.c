// The syntax tree of a document: parsing, keeping up with edits, and what
// the highlight query makes of it. Uses the C grammar built with celix.
#include "syntax/syntax.h"

#include "core/str.h"
#include "platform/job.h"
#include "syntax/scope.h"

#include "test.h"

typedef struct Ctx {
    Arena scratch;
    Arena nodes;
    RopePool pool;
    Languages languages;
    Language *c;
} Ctx;

// Far more than is ever needed, so that a slow machine or a sanitizer's
// overhead does not turn into a failure.
#define BUDGET_MS 120000

// The scopes of the whole of `text`, in ctx->scratch. NULL on failure.
static u8 *scopes_of(Ctx *ctx, Syntax *s, Rope text) {
    u8 *scopes = NULL;
    Err err = {0};
    if (syntax_update(s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) != CX_OK) return NULL;
    if (syntax_highlight(s, &ctx->scratch, text, 0, text.len, &scopes) != CX_OK) return NULL;
    return scopes;
}

// True if the first occurrence of `word` in `source` has `scope` on every
// byte, and the bytes either side of it do not share in it by accident.
static bool word_is(const u8 *scopes, const char *source, const char *word, Scope scope) {
    const char *at = strstr(source, word);
    usize i, len = strlen(word);
    if (!scopes || !at) return false;
    for (i = 0; i < len; i++) {
        if (scopes[(usize)(at - source) + i] != scope) {
            fprintf(stderr, "  '%s' byte %d is scope %d (%s), wanted %s\n", word, (int)i,
                    (int)scopes[(usize)(at - source) + i],
                    scope_name((Scope)scopes[(usize)(at - source) + i]), scope_name(scope));
            return false;
        }
    }
    return true;
}

static void test_syntax_highlights(Ctx *ctx) {
    static const char SOURCE[] = "#include <stdio.h>\n"
                                 "// a remark\n"
                                 "static int total(Thing *thing, int count) {\n"
                                 "    const char *name = \"celix\";\n"
                                 "    if (count > LIMIT) return thing->size + 42;\n"
                                 "    printf(name);\n"
                                 "    goto done;\n"
                                 "done:\n"
                                 "    return 'x';\n"
                                 "}\n";
    Syntax s;
    Rope text;
    u8 *scopes, *part = NULL;
    isize from, to, i;
    bool same = true;

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    CHECK(!syntax_is_current(&s));
    // Before the first update there is nothing to say, and that is fine.
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &part) == CX_OK && part == NULL);

    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes != NULL && syntax_is_current(&s));
    CHECK(word_is(scopes, SOURCE, "#include", SCOPE_KEYWORD));
    CHECK(word_is(scopes, SOURCE, "<stdio.h>", SCOPE_STRING));
    CHECK(word_is(scopes, SOURCE, "// a remark", SCOPE_COMMENT));
    CHECK(word_is(scopes, SOURCE, "static", SCOPE_KEYWORD));
    CHECK(word_is(scopes, SOURCE, "int", SCOPE_TYPE));
    CHECK(word_is(scopes, SOURCE, "Thing", SCOPE_TYPE));
    CHECK(word_is(scopes, SOURCE, "\"celix\"", SCOPE_STRING));
    CHECK(word_is(scopes, SOURCE, "42", SCOPE_NUMBER));
    CHECK(word_is(scopes, SOURCE, "'x'", SCOPE_NUMBER)); // as the C query has it
    CHECK(word_is(scopes, SOURCE, "->", SCOPE_OPERATOR));
    CHECK(word_is(scopes, SOURCE, "size", SCOPE_PROPERTY));
    CHECK(word_is(scopes, SOURCE, "done", SCOPE_LABEL));
    CHECK(word_is(scopes, SOURCE, " ", SCOPE_NONE));
    CHECK(word_is(scopes, SOURCE, "{", SCOPE_NONE));
    // Every identifier is a variable by the query's first pattern; later
    // patterns for the same node win over it.
    CHECK(word_is(scopes, SOURCE, "name", SCOPE_VARIABLE));
    CHECK(word_is(scopes, SOURCE, "total", SCOPE_FUNCTION));
    CHECK(word_is(scopes, SOURCE, "printf", SCOPE_FUNCTION));
    // And the one with a condition: all capitals is a constant.
    CHECK(word_is(scopes, SOURCE, "LIMIT", SCOPE_CONSTANT));
    CHECK(word_is(scopes, SOURCE, "count", SCOPE_VARIABLE));

    // Part of the text gives the same answer as that part of the whole,
    // wherever it is cut: through a token, at the ends, nothing at all.
    for (from = 0; scopes && from <= text.len && same; from += 7) {
        for (to = from; to <= text.len && same; to += 11) {
            CHECK(syntax_highlight(&s, &ctx->scratch, text, from, to, &part) == CX_OK);
            if (to == from) {
                same = part == NULL;
                continue;
            }
            for (i = 0; part && i < to - from; i++) same = same && part[i] == scopes[from + i];
            same = same && part != NULL;
        }
    }
    CHECK(same);

    // Walking the tree, at its edges. (The editor's tests walk it in
    // earnest: tests/editor/test_tree_select.c.)
    {
        const char *call = strstr(SOURCE, "printf(name)");
        isize at = call - SOURCE, a = 0, b = 0, count = -1;
        SyntaxSpan *spans = NULL;
        ChangeSet cs = {0};
        // "printf" to the call it is the name of; the call's parts.
        CHECK(syntax_step(&s, SYNTAX_PARENT, at, at + 6, &a, &b) && a == at && b == at + 12);
        CHECK(syntax_nodes(&s, &ctx->scratch, SYNTAX_CHILDREN, at, at + 12, &spans, &count) == CX_OK);
        CHECK(count == 2 && spans[0].from == at && spans[0].to == at + 6);
        CHECK(spans[1].from == at + 6 && spans[1].to == at + 12); // (name)
        CHECK(syntax_nodes(&s, &ctx->scratch, SYNTAX_SIBLINGS, at, at + 6, &spans, &count) == CX_OK);
        CHECK(count == 2 && spans[1].to == at + 12);
        // Nothing above the whole file; nothing inside a name; no sense
        // in a range that ends before it starts. The range comes back
        // as it went in.
        CHECK(!syntax_step(&s, SYNTAX_PARENT, 0, text.len, &a, &b) && a == 0 && b == text.len);
        CHECK(!syntax_step(&s, SYNTAX_FIRST_CHILD, at, at + 6, &a, &b) && a == at && b == at + 6);
        CHECK(!syntax_step(&s, SYNTAX_PARENT, 9, 4, &a, &b) && a == 9 && b == 4);
        CHECK(!syntax_step(&s, SYNTAX_PREV_SIBLING, 0, text.len, &a, &b));
        CHECK(syntax_nodes(&s, &ctx->scratch, SYNTAX_CHILDREN, at, at + 6, &spans, &count) == CX_OK);
        CHECK(count == 0 && spans == NULL);
        // A tree that has been told of a change, and not yet parsed
        // again, answers nothing: its nodes are of another text.
        CHECK(changeset_identity(&ctx->scratch, text.len, &cs) == CX_OK);
        syntax_edit(&s, text, &cs);
        CHECK(!syntax_step(&s, SYNTAX_PARENT, at, at + 6, &a, &b));
        CHECK(syntax_nodes(&s, &ctx->scratch, SYNTAX_SIBLINGS, at, at + 6, &spans, &count) == CX_OK);
        CHECK(count == 0);
        CHECK(scopes_of(ctx, &s, text) != NULL); // up to date again
    }

    // Asking again without a change does no work and changes nothing.
    {
        const TSTree *tree = s.tree;
        Err err = {0};
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, NULL, &err) == CX_OK);
        CHECK(s.tree == tree && syntax_is_current(&s));
    }
    syntax_destroy(&s);
    syntax_destroy(&s); // harmless twice
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// Text that parses with errors is still highlighted where it can be.
static void test_syntax_broken_source(Ctx *ctx) {
    static const char SOURCE[] = "int main( {{{ return 1; \"unfinished\n";
    Syntax s;
    Rope text;
    u8 *scopes;

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes != NULL);
    CHECK(word_is(scopes, SOURCE, "int", SCOPE_TYPE));
    CHECK(word_is(scopes, SOURCE, "return", SCOPE_KEYWORD));
    syntax_destroy(&s);
    rope_release(&text);

    // An empty document has a tree and nothing in it.
    text = rope_empty(&ctx->pool);
    syntax_init(&s, ctx->c);
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes == NULL && syntax_is_current(&s));
    syntax_destroy(&s);
    arena_reset(&ctx->scratch);
}

// Languages that cannot be used leave the document as plain text.
static void test_syntax_without_a_grammar(Ctx *ctx) {
    Syntax s;
    Rope text;
    Err err = {0};
    u8 *scopes = NULL;
    ChangeSet cs = {0};

    CHECK(rope_from_str(&ctx->pool, S("fn main() {}\n"), &text) == CX_OK);
    CHECK(changeset_identity(&ctx->scratch, text.len, &cs) == CX_OK);

    syntax_init(&s, NULL); // no language at all
    syntax_edit(&s, text, &cs);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(!syntax_is_current(&s) && s.parser == NULL);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &scopes) == CX_OK && !scopes);
    syntax_reset(&s);
    syntax_destroy(&s);

    syntax_init(&s, languages_by_name(&ctx->languages, S("rust"))); // known, not installed
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(!syntax_is_current(&s) && s.parser == NULL && s.language->state == LANGUAGE_MISSING);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &scopes) == CX_OK && !scopes);
    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// A random edit of `text`: a few replacements, with line breaks, braces
// and quotes among what goes in, so that the structure really changes.
static Status random_edit(Arena *a, u64 *seed, isize doc_len, ChangeSet *out) {
    static const char *const PIECES[] = {
        "x",  "\n", " ",       "{",   "}",     ";",        "\"",   "int ", "/* c */",
        "42", "(",  ")",       "foo", "LIMIT", "return 0;", "\n\n", "//",   "if (a) { b(); }\n",
    };
    TextEdit edits[4];
    isize count = 1 + (isize)(test_rand(seed) % 3), i, at = 0;
    for (i = 0; i < count; i++) {
        isize room = doc_len - at;
        isize from = at + (room > 0 ? (isize)(test_rand(seed) % (u64)(room + 1)) : 0);
        isize span = doc_len - from;
        isize len = span > 0 ? (isize)(test_rand(seed) % (u64)(span < 12 ? span + 1 : 12)) : 0;
        const char *piece = PIECES[test_rand(seed) % ARRAY_COUNT(PIECES)];
        if (test_rand(seed) % 3 == 0) len = 0;     // a pure insertion
        if (test_rand(seed) % 4 == 0) piece = ""; // a pure deletion
        edits[i] = (TextEdit){from, from + len, {(const u8 *)piece, (isize)strlen(piece)}};
        at = from + len;
    }
    return changeset_from_edits(a, doc_len, edits, count, out);
}

// The heart of it: a tree that has been told about a run of edits and
// parsed again must colour the text exactly as a tree parsed from nothing.
static void test_syntax_edits(Ctx *ctx) {
    static const char START[] = "#include <stdio.h>\n"
                                "\n"
                                "struct Thing { int size; char *name; };\n"
                                "\n"
                                "static int total(struct Thing *thing, int count) {\n"
                                "    int sum = 0;\n"
                                "    for (int i = 0; i < count; i++) {\n"
                                "        sum += thing[i].size; /* add */\n"
                                "    }\n"
                                "    return sum > LIMIT ? LIMIT : sum;\n"
                                "}\n";
    Syntax kept;
    Rope text;
    u64 seed = 2026;
    int round, mismatches = 0, failures = 0;

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(START), &text) == CX_OK);
    syntax_init(&kept, ctx->c);
    CHECK(scopes_of(ctx, &kept, text) != NULL);

    for (round = 0; round < 300 && failures == 0; round++) {
        Syntax fresh;
        ChangeSet cs;
        Rope next;
        u8 *a, *b;
        // Sometimes several edits go by before the tree is looked at.
        int edits = 1 + (int)(test_rand(&seed) % 3), e;

        arena_reset(&ctx->scratch);
        for (e = 0; e < edits && failures == 0; e++) {
            if (random_edit(&ctx->scratch, &seed, text.len, &cs) != CX_OK ||
                changeset_apply(&cs, text, &next) != CX_OK) {
                failures++;
                break;
            }
            syntax_edit(&kept, text, &cs);
            CHECK(!syntax_is_current(&kept));
            rope_release(&text);
            text = next;
        }
        if (failures) break;

        syntax_init(&fresh, ctx->c);
        a = scopes_of(ctx, &kept, text);
        b = scopes_of(ctx, &fresh, text);
        if (text.len > 0 && (!a || !b)) failures++;
        if (a && b && memcmp(a, b, (usize)text.len) != 0) mismatches++;
        syntax_destroy(&fresh);
    }
    CHECK(failures == 0);
    CHECK(mismatches == 0);
    if (mismatches) fprintf(stderr, "  %d of %d rounds differed\n", mismatches, round);

    // Text replaced wholesale: the old tree must not be reused.
    rope_release(&text);
    CHECK(rope_from_str(&ctx->pool, S("// only a comment now\n"), &text) == CX_OK);
    syntax_reset(&kept);
    CHECK(!syntax_is_current(&kept));
    CHECK(word_is(scopes_of(ctx, &kept, text), "// only a comment now\n", "// only a comment now",
                  SCOPE_COMMENT));

    syntax_destroy(&kept);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

static void count_wake(void *user) {
    int *wakes = user;
    (*wakes)++;
}

// A text big enough that its first parse goes to the background.
static Rope big_text(Ctx *ctx) {
    static const char LINE[] = "static int f(int a) { return a * 2 + g(a, \"text\"); }\n";
    RopeBuilder builder;
    Rope text;
    Status st = CX_OK;
    int i;
    rope_builder_init(&builder, &ctx->pool);
    for (i = 0; i < 12000 && st == CX_OK; i++) st = rope_builder_append(&builder, str_from_cstr(LINE));
    CHECK(st == CX_OK);
    CHECK(rope_builder_finish(&builder, &text) == CX_OK);
    CHECK(text.len >= (isize)SYNTAX_BACKGROUND_BYTES);
    return text;
}

// True if `s`, brought up to date, colours `text` as a tree parsed from
// nothing on this thread does.
static bool same_as_fresh(Ctx *ctx, Syntax *s, Rope text) {
    Syntax fresh;
    u8 *a, *b;
    bool same;
    arena_reset(&ctx->scratch);
    syntax_init(&fresh, ctx->c);
    a = scopes_of(ctx, s, text);
    b = scopes_of(ctx, &fresh, text);
    same = a && b && memcmp(a, b, (usize)text.len) == 0;
    syntax_destroy(&fresh);
    return same;
}

// With an event loop, a large first parse happens on another thread.
static void test_syntax_background(Ctx *ctx) {
    Arena loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    SyntaxBackground background;
    Syntax s;
    Rope text;
    u8 *scopes = NULL;
    u64 seed = 77;
    int wakes = 0, e;

    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    background = (SyntaxBackground){loop, count_wake, &wakes};
    text = big_text(ctx);

    // The update returns at once, with no tree; the tree comes later.
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    CHECK(syntax_is_parsing(&s) && !syntax_is_current(&s) && s.tree == NULL && !s.gave_up);
    CHECK(ctx->languages.parses_running == 1 && job_live_count(loop) == 1);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, 100, &scopes) == CX_OK && scopes == NULL);
    // Asking again while it runs starts nothing more.
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    CHECK(ctx->languages.parses_running == 1 && wakes == 0);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(wakes == 1 && !syntax_is_parsing(&s) && syntax_is_current(&s));
    CHECK(ctx->languages.parses_running == 0);
    CHECK(same_as_fresh(ctx, &s, text));
    syntax_destroy(&s);

    // Edits made while the parse runs are not lost: the tree that arrives
    // is of the old text, hears of them, and one more update settles it.
    syntax_init(&s, ctx->c);
    wakes = 0;
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    CHECK(syntax_is_parsing(&s));
    for (e = 0; e < 6; e++) {
        ChangeSet cs;
        Rope next;
        arena_reset(&ctx->scratch);
        CHECK(random_edit(&ctx->scratch, &seed, text.len, &cs) == CX_OK);
        CHECK(changeset_apply(&cs, text, &next) == CX_OK);
        syntax_edit(&s, text, &cs);
        rope_release(&text);
        text = next;
    }
    CHECK(syntax_is_parsing(&s) && s.edit_count >= 6);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(wakes == 1 && !syntax_is_parsing(&s) && s.tree != NULL && !syntax_is_current(&s));
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, &background, &err) ==
          CX_OK);
    CHECK(syntax_is_current(&s) && !syntax_is_parsing(&s)); // that one was small: done here
    CHECK(same_as_fresh(ctx, &s, text));
    // And it goes on being edited as any tree is.
    for (e = 0; e < 6; e++) {
        ChangeSet cs;
        Rope next;
        arena_reset(&ctx->scratch);
        CHECK(random_edit(&ctx->scratch, &seed, text.len, &cs) == CX_OK);
        CHECK(changeset_apply(&cs, text, &next) == CX_OK);
        syntax_edit(&s, text, &cs);
        rope_release(&text);
        text = next;
        CHECK(same_as_fresh(ctx, &s, text));
    }
    syntax_destroy(&s);

    // A document closed while its parse runs: the parse is told to stop,
    // comes to an end, and nobody is woken.
    syntax_init(&s, ctx->c);
    wakes = 0;
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    CHECK(syntax_is_parsing(&s));
    syntax_destroy(&s);
    CHECK(ctx->languages.parses_running == 1); // still coming to a stop
    CHECK(loop_run(loop) == CX_OK);
    CHECK(ctx->languages.parses_running == 0 && wakes == 0 && job_live_count(loop) == 0);

    // Text replaced while its parse runs: that parse is dropped and the
    // next update begins another, of the new text.
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    syntax_reset(&s);
    CHECK(!syntax_is_parsing(&s));
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    CHECK(syntax_is_parsing(&s) && ctx->languages.parses_running == 2);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(wakes == 1 && syntax_is_current(&s) && ctx->languages.parses_running == 0);
    CHECK(same_as_fresh(ctx, &s, text));
    syntax_destroy(&s);
    rope_release(&text);

    // A small text is parsed on the spot, loop or no loop; and one that
    // turns out too slow for the time given goes to the background rather
    // than being given up on.
    CHECK(rope_from_str(&ctx->pool, S("int x = 1;\n"), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 50, &background, &err) == CX_OK);
    CHECK(syntax_is_current(&s) && !syntax_is_parsing(&s) && job_live_count(loop) == 0);
    syntax_destroy(&s);
    rope_release(&text);
    {
        RopeBuilder builder;
        Status st = CX_OK;
        int i;
        rope_builder_init(&builder, &ctx->pool);
        for (i = 0; i < 4000 && st == CX_OK; i++) {
            st = rope_builder_append(&builder, S("int f(int a) { return a + 1; }\n"));
        }
        CHECK(st == CX_OK && rope_builder_finish(&builder, &text) == CX_OK);
        CHECK(text.len < (isize)SYNTAX_BACKGROUND_BYTES);
        syntax_init(&s, ctx->c);
        wakes = 0;
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) ==
              CX_OK);
        CHECK(syntax_is_parsing(&s) && !s.gave_up);
        CHECK(loop_run(loop) == CX_OK && wakes == 1 && syntax_is_current(&s));
        CHECK(same_as_fresh(ctx, &s, text));
        // The same when there is a tree to start from: the tree goes with
        // the parse, which only has to look at what changed, and edits
        // made meanwhile are taken in as before.
        for (i = 0; i < 3; i++) {
            ChangeSet cs;
            Rope next;
            wakes = 0;
            for (e = 0; e < 2; e++) {
                arena_reset(&ctx->scratch);
                CHECK(random_edit(&ctx->scratch, &seed, text.len, &cs) == CX_OK);
                CHECK(changeset_apply(&cs, text, &next) == CX_OK);
                syntax_edit(&s, text, &cs);
                rope_release(&text);
                text = next;
                if (e == 1) break;
                CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background,
                                    &err) == CX_OK);
                CHECK(syntax_is_parsing(&s) && s.tree != NULL && !s.gave_up);
                CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, 30, &scopes) == CX_OK &&
                      scopes != NULL && scopes[0] == SCOPE_TYPE);
            }
            CHECK(loop_run(loop) == CX_OK && wakes == 1 && s.tree != NULL);
            CHECK(!syntax_is_current(&s)); // the second edit is still to be parsed
            CHECK(same_as_fresh(ctx, &s, text));
        }
        syntax_destroy(&s);
        rope_release(&text);
    }

    arena_reset(&ctx->scratch);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
}

// The same range asked for twice runs the query once; an edit, or another
// range, runs it again.
static void test_syntax_highlight_cache(Ctx *ctx) {
    Syntax s;
    Rope text;
    ChangeSet cs;
    u8 *first = NULL, *again = NULL, *part = NULL;

    CHECK(rope_from_str(&ctx->pool, S("int x = 1; // note\n"), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    first = scopes_of(ctx, &s, text);
    CHECK(first != NULL && s.highlight_runs == 1);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &again) == CX_OK && again &&
          first && again != first && memcmp(first, again, (usize)text.len) == 0 &&
          s.highlight_runs == 1);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 4, text.len, &part) == CX_OK && part &&
          s.highlight_runs == 2);
    CHECK(changeset_identity(&ctx->scratch, text.len, &cs) == CX_OK);
    syntax_edit(&s, text, &cs);
    first = scopes_of(ctx, &s, text);
    CHECK(first != NULL && s.highlight_runs == 3);

    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// A parse that overruns its budget is abandoned for good.
static void test_syntax_budget(Ctx *ctx) {
    static const char LINE[] = "static int f(int a) { return a * 2 + g(a, \"text\"); }\n";
    RopeBuilder builder;
    Syntax s;
    Rope text;
    Err err = {0};
    u8 *scopes = NULL;
    ChangeSet cs = {0};
    Status st = CX_OK;
    int i;

    rope_builder_init(&builder, &ctx->pool);
    for (i = 0; i < 40000 && st == CX_OK; i++) st = rope_builder_append(&builder, str_from_cstr(LINE));
    CHECK(st == CX_OK);
    CHECK(rope_builder_finish(&builder, &text) == CX_OK && text.len > (isize)MB(2));

    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, NULL, &err) == CX_ERR_BUSY);
    CHECK(s.gave_up && !syntax_is_current(&s) && strstr(err.msg, "Too slow") != NULL);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, 100, &scopes) == CX_OK && scopes == NULL);
    // Later edits and updates are quiet no-ops.
    CHECK(changeset_identity(&ctx->scratch, text.len, &cs) == CX_OK);
    syntax_edit(&s, text, &cs);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(!syntax_is_current(&s));
    // Unless the text is replaced: then it is tried again, and given the
    // time, it gets there.
    syntax_reset(&s);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(syntax_is_current(&s));
    CHECK(syntax_highlight(&s, &ctx->scratch, text, text.len - 60, text.len, &scopes) == CX_OK);
    CHECK(scopes != NULL && scopes[8] == SCOPE_KEYWORD); // "static" of the last line

    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

void test_syntax(void) {
    static Ctx ctx;
    Err err = {0};

    CHECK(arena_init(&ctx.scratch, MB(256)) == CX_OK);
    CHECK(arena_init(&ctx.nodes, MB(256)) == CX_OK);
    rope_pool_init(&ctx.pool, &ctx.nodes);
    languages_init(&ctx.languages);
    CHECK(test_languages_add(&ctx.languages));
    CHECK(languages_add_runtime_dir(&ctx.languages, S(TEST_RUNTIME_DIR)) == CX_OK);
    ctx.c = languages_by_name(&ctx.languages, S("c"));
    CHECK(language_load(&ctx.languages, ctx.c, &ctx.scratch, &err) == CX_OK);
    CHECK(ctx.c->state == LANGUAGE_READY);
    if (ctx.c->state == LANGUAGE_READY) {
        test_syntax_highlights(&ctx);
        test_syntax_broken_source(&ctx);
        test_syntax_without_a_grammar(&ctx);
        test_syntax_edits(&ctx);
        test_syntax_highlight_cache(&ctx);
        test_syntax_budget(&ctx);
        test_syntax_background(&ctx);
    } else {
        fprintf(stderr, "  the C grammar did not load: %s\n", err.msg);
    }
    CHECK(rope_pool_live_nodes(&ctx.pool) == 0);

    languages_destroy(&ctx.languages);
    rope_pool_destroy(&ctx.pool);
    arena_destroy(&ctx.nodes);
    arena_destroy(&ctx.scratch);
}
