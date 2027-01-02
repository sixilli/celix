// The syntax tree of a document: parsing, keeping up with edits, and what
// the highlight query makes of it. Uses the C grammar built with celix.
#include "syntax/syntax.h"

#include "core/str.h"
#include "core/text.h"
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

// A runtime directory ahead of the real one, whose injection query puts C
// in the strings of some calls: c("..."); joined("...", "..."), whose
// strings are one text; C("...") and rust("..."), which name the language
// themselves; and moved("..."), whose pattern says what celix does not do.
#define LAYER_RUNTIME "celix_test_layers"
static const char *const LAYER_FILES[] = {
    LAYER_RUNTIME "/",
    LAYER_RUNTIME "/queries/",
    LAYER_RUNTIME "/queries/c/",
    LAYER_RUNTIME "/queries/c/injections.scm="
                  "((call_expression function: (identifier) @_f\n"
                  "   arguments: (argument_list (string_literal (string_content) @injection.content)))\n"
                  " (#eq? @_f \"c\") (#set! injection.language \"c\"))\n"
                  "((call_expression function: (identifier) @_f\n"
                  "   arguments: (argument_list (string_literal (string_content) @injection.content)))\n"
                  " (#eq? @_f \"joined\") (#set! injection.language \"c\") (#set! injection.combined))\n"
                  "((call_expression function: (identifier) @injection.language\n"
                  "   arguments: (argument_list (string_literal (string_content) @injection.content)))\n"
                  " (#any-of? @injection.language \"C\" \"rust\"))\n"
                  "((call_expression function: (identifier) @_f\n"
                  "   arguments: (argument_list (string_literal (string_content) @injection.content)))\n"
                  " (#eq? @_f \"moved\") (#set! injection.language \"c\")\n"
                  " (#offset! @injection.content 0 1 0 0))\n",
    // An indent query: blocks go a level deeper, and a brace-less if's
    // statement; a call's arguments line up after "("; a comment is left to
    // the line before; a #define starts at column 0. The pattern for
    // initialisers sets what celix does not do, and is turned off.
    LAYER_RUNTIME "/queries/c/indents.scm="
                  "(compound_statement) @indent.begin\n"
                  "(compound_statement \"}\" @indent.end)\n"
                  "\"}\" @indent.branch\n"
                  "(expression_statement (_) @indent.begin \";\" @indent.end)\n"
                  "((if_statement consequence: (_) @_c) @indent.begin\n"
                  " (#not-kind-eq? @_c \"compound_statement\"))\n"
                  "((argument_list) @indent.align (#set! indent.open_delimiter \"(\")\n"
                  " (#set! indent.close_delimiter \")\"))\n"
                  "((initializer_list) @indent.begin (#set! indent.avoid_last_matching_next 1))\n"
                  "(comment) @indent.auto\n"
                  "\"#define\" @indent.zero\n",
};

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
    CHECK(word_is(scopes, SOURCE, "int", SCOPE_TYPE_BUILTIN));
    CHECK(word_is(scopes, SOURCE, "Thing", SCOPE_TYPE));
    CHECK(word_is(scopes, SOURCE, "\"celix\"", SCOPE_STRING));
    CHECK(word_is(scopes, SOURCE, "42", SCOPE_NUMBER));
    CHECK(word_is(scopes, SOURCE, "'x'", SCOPE_STRING)); // "character", as the C query has it
    CHECK(word_is(scopes, SOURCE, "->", SCOPE_OPERATOR));
    CHECK(word_is(scopes, SOURCE, "size", SCOPE_PROPERTY));
    CHECK(word_is(scopes, SOURCE, "done", SCOPE_LABEL));
    CHECK(word_is(scopes, SOURCE, " ", SCOPE_NONE));
    CHECK(word_is(scopes, SOURCE, "{", SCOPE_PUNCTUATION));
    // Every identifier is a variable by the query's first pattern; later
    // patterns for the same node win over it.
    CHECK(word_is(scopes, SOURCE, "name", SCOPE_VARIABLE));
    CHECK(word_is(scopes, SOURCE, "total", SCOPE_FUNCTION));
    CHECK(word_is(scopes, SOURCE, "printf", SCOPE_FUNCTION));
    // And the one with a condition: all capitals is a constant.
    CHECK(word_is(scopes, SOURCE, "LIMIT", SCOPE_CONSTANT));
    CHECK(word_is(scopes, SOURCE, "count", SCOPE_VARIABLE_PARAMETER));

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
    CHECK(word_is(scopes, SOURCE, "int", SCOPE_TYPE_BUILTIN));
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

// Pairs from the tree: a string's bracket is no partner of one in code, an
// operator is no bracket, a comment's own brackets pair with each other; and
// without a tree, every bracket is counted.
static void test_syntax_pairs(Ctx *ctx) {
    static const char SOURCE[] = "void f(void) { g(a, \")\", b < 2, /* (c) */ d); }\n";
    isize call = (isize)(strstr(SOURCE, "g(") - SOURCE) + 1;
    isize end = (isize)(strstr(SOURCE, "d);") - SOURCE) + 1;
    isize less = (isize)(strstr(SOURCE, "<") - SOURCE);
    isize c = (isize)(strstr(SOURCE, "c)") - SOURCE);
    isize quoted = (isize)(strstr(SOURCE, ")\"") - SOURCE);
    isize a = 0, b = 0;
    Syntax s, plain;
    Rope text;

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    syntax_init(&plain, NULL);
    CHECK(scopes_of(ctx, &s, text) != NULL);

    CHECK(syntax_pair(&s, text, less + 2, less + 3, 0, 0, &a, &b) && a == call && b == end);
    CHECK(syntax_pair(&s, text, less, less, '(', ')', &a, &b) && a == call && b == end);
    CHECK(syntax_matching_bracket(&s, text, call, 0, text.len, &a) && a == end);
    CHECK(syntax_matching_bracket(&s, text, end, 0, text.len, &a) && a == call);
    CHECK(!syntax_matching_bracket(&s, text, less, 0, text.len, &a) && a == less);
    CHECK(!syntax_matching_bracket(&s, text, quoted, 0, text.len, &a) && a == quoted);
    CHECK(syntax_pair(&s, text, c, c + 1, 0, 0, &a, &b) && a == c - 1 && b == c + 1);
    CHECK(!syntax_pair(&s, text, 0, 1, '[', ']', &a, &b) && a == 0 && b == 0);

    CHECK(syntax_matching_bracket(&plain, text, call, 0, text.len, &a) && a == quoted);

    syntax_destroy(&plain);
    syntax_destroy(&s);
    rope_release(&text);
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

// A text big enough that its first parse goes to the background, by a
// quarter and no more: these tests parse it and colour all of it some
// thirty times, which under ThreadSanitizer was most of the unit tests'
// time. Every line has names of its own: thousands of definitions of one
// name make colouring the whole text quadratic (each use is looked for
// among all of them), and that is not what these tests are about.
static Rope big_text(Ctx *ctx) {
    RopeBuilder builder;
    Rope text;
    Status st = CX_OK;
    char line[128];
    isize bytes = 0;
    int i;
    rope_builder_init(&builder, &ctx->pool);
    for (i = 0; bytes < (isize)(SYNTAX_BACKGROUND_BYTES + SYNTAX_BACKGROUND_BYTES / 4) && st == CX_OK;
         i++) {
        snprintf(line, sizeof line,
                 "static int f%05d(int a%05d) { return a%05d * 2 + g(a%05d, \"text\"); }\n", i, i, i,
                 i);
        st = rope_builder_append(&builder, str_from_cstr(line));
        bytes += (isize)strlen(line);
    }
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
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
    CHECK(syntax_is_parsing(&s) && !syntax_is_current(&s) && s.tree == NULL && !s.gave_up);
    CHECK(ctx->languages.parses_running == 1 && job_live_count(loop) == 1);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, 100, &scopes) == CX_OK && scopes == NULL);
    // Asking again while it runs starts nothing more.
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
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
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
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
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
    CHECK(syntax_is_parsing(&s));
    syntax_destroy(&s);
    CHECK(ctx->languages.parses_running == 1); // still coming to a stop
    CHECK(loop_run(loop) == CX_OK);
    CHECK(ctx->languages.parses_running == 0 && wakes == 0 && job_live_count(loop) == 0);

    // Text replaced while its parse runs: that parse is dropped and the
    // next update begins another, of the new text.
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
    syntax_reset(&s);
    CHECK(!syntax_is_parsing(&s));
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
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
                      scopes != NULL && scopes[0] == SCOPE_TYPE_BUILTIN);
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

// Every capture stands for 7.
static u8 scope_seven(const void *ctx, Str capture) {
    (void)ctx;
    (void)capture;
    return 7;
}

// The same range asked for twice runs the query once; an edit, another
// range, or new meanings for the captures, runs it again.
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
    // New meanings for the captures: worked out for the language loaded,
    // and not taken from what was kept.
    languages_set_scopes(&ctx->languages, scope_seven, NULL);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &again) == CX_OK && again &&
          s.highlight_runs == 4 && again[0] == 7 && again[3] == 0); // "int", then a space
    languages_set_scopes(&ctx->languages, NULL, NULL);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &again) == CX_OK && again &&
          s.highlight_runs == 5 && again[0] == SCOPE_TYPE_BUILTIN);

    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// Where lines start by the indent query of LAYER_FILES: lines that are there,
// an empty line after one, and a line broken in the middle. Not with a tree
// that is behind the text.
static void test_syntax_indent(Ctx *ctx) {
    static const char SOURCE[] = "void f(int a) {\n"
                                 "    g(a,\n"
                                 "      b);\n"
                                 "    if (a)\n"
                                 "        h();\n"
                                 "    int t[] = {\n"
                                 "    1};\n"
                                 "    /* note\n"
                                 "       more */\n"
                                 "    #define Y 2\n"
                                 "}\n";
    // `line` holds the place: the line that starts there, or with `empty`
    // an empty line put after the line that holds it. With `split`, the
    // line is broken just before `line`.
    static const struct {
        const char *line;
        bool empty;
        bool split;
        i32 column;
    } CASES[] = {
        {"g(a", false, false, 4},          {"b);", false, false, 6},
        {"h();", false, false, 8},         {"1};", false, false, 4},
        {"more", false, false, SYNTAX_INDENT_NONE},
        {"#define", false, false, 0},      {"}\n", false, false, 0},
        {"{\n", true, false, 4},           {"a,", true, false, 6},
        {"h();", true, false, 4},          {"}\n", true, false, 0},
        {"a,", false, true, 8},
    };
    Syntax s;
    Rope text;
    Err err = {0};
    ChangeSet cs;
    SyntaxIndent got = {0};
    usize i;

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(ctx->c->indents != NULL);
    for (i = 0; i < ARRAY_COUNT(CASES); i++) {
        isize at = (isize)(strstr(SOURCE, CASES[i].line) - SOURCE), split = at, content = at;
        if (CASES[i].empty) {
            split = text_line_end(text, at);
            content = -1;
        } else if (!CASES[i].split) {
            split = text_line_start(text, at);
        }
        CHECK(syntax_indent(&s, &ctx->scratch, text, split, content, 4, (TextColumns){8, false}, &got) == CX_OK);
        if (got.column != CASES[i].column) {
            fprintf(stderr, "  indent case %d (\"%s\"): column %d\n", (int)i, CASES[i].line,
                    (int)got.column);
        }
        CHECK(got.column == CASES[i].column);
    }
    // An aligned line moves with the line its "(" is on.
    i = (usize)(strstr(SOURCE, "b);") - SOURCE);
    CHECK(syntax_indent(&s, &ctx->scratch, text, text_line_start(text, (isize)i), (isize)i, 4,
                        (TextColumns){8, false}, &got) == CX_OK);
    CHECK(got.anchor == strstr(SOURCE, "(a,") - SOURCE);
    CHECK(changeset_identity(&ctx->scratch, text.len, &cs) == CX_OK);
    syntax_edit(&s, text, &cs);
    CHECK(syntax_indent(&s, &ctx->scratch, text, 0, -1, 4, (TextColumns){8, false}, &got) == CX_OK &&
          got.column == SYNTAX_INDENT_NONE);

    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// Text in another language is coloured by its own grammar, over the
// colours of the text around it, and is kept so through edits.
static void test_syntax_layers(Ctx *ctx) {
    static const char SOURCE[] = "void f(void) {\n"
                                 "    c(\"int a = 1;\");\n"
                                 "    joined(\"T \", \"y;\");\n"
                                 "    C(\"int e;\");\n"
                                 "    rust(\"int b;\");\n"
                                 "    moved(\"int g;\");\n"
                                 "}\n";
    Syntax s;
    Rope text, next;
    TextEdit edits[2] = {{0, 0, S_INIT("int z;\n")}, {0, 0, S_INIT("2")}};
    u8 *scopes;
    int e;

#define AT(word) (strstr(SOURCE, word) - SOURCE)
    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes != NULL && s.layer_count == 3);
    if (scopes) {
        CHECK(scopes[AT("\"int a")] == SCOPE_STRING && scopes[AT("int a")] == SCOPE_TYPE_BUILTIN);
        CHECK(scopes[AT("1;")] == SCOPE_NUMBER);
        CHECK(scopes[AT("T ")] == SCOPE_TYPE); // "T y;" is a declaration
        CHECK(scopes[AT("int e")] == SCOPE_TYPE_BUILTIN);
        CHECK(scopes[AT("int b")] == SCOPE_STRING); // no grammar for Rust
        CHECK(scopes[AT("int g")] == SCOPE_STRING);
    }
#undef AT
    // A line before them all, and a change inside one.
    edits[1].from = edits[1].to = (isize)(strstr(SOURCE, "1;") - SOURCE) + edits[0].text.len;
    for (e = 0; e < 2; e++) {
        ChangeSet cs;
        CHECK(changeset_from_edits(&ctx->scratch, text.len, &edits[e], 1, &cs) == CX_OK);
        CHECK(changeset_apply(&cs, text, &next) == CX_OK);
        syntax_edit(&s, text, &cs);
        rope_release(&text);
        text = next;
        CHECK(same_as_fresh(ctx, &s, text) && s.layer_count == 3);
    }
    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// A layer that does not fit the time given goes to the worker, while the
// text around it, which does, is coloured at once; and with no worker it
// is left out until the next change.
static void test_syntax_layers_background(Ctx *ctx) {
    Arena loop_arena;
    Loop *loop = NULL;
    Err err = {0};
    SyntaxBackground background;
    Syntax s;
    Rope text = {0}, next = {0};
    TextEdit edit = {0, 0, S_INIT("int z;\n")};
    ChangeSet cs;
    u8 *scopes = NULL;
    int wakes = 0, i;
    isize inside = (isize)strlen("void f(void) { c(\"");

    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (!loop) return;
    background = (SyntaxBackground){loop, count_wake, &wakes};
    // Parse the outer tree first so the zero-budget update below parses the
    // outer edit on the caller's thread and hands the large layer to the worker.
    {
        static const char STMT[] = "int a; ";
        isize stmt_len = (isize)(sizeof(STMT) - 1);
        isize body_len = 2000 * stmt_len;
        u8 *body = arena_push(&ctx->scratch, (usize)body_len, 1);
        TextEdit fill;
        CHECK(body != NULL);
        for (i = 0; body && i < 2000; i++) memcpy(body + i * stmt_len, STMT, (usize)stmt_len);
        CHECK(rope_from_str(&ctx->pool, S("void f(void) { c(\"\"); }\n"), &text) == CX_OK);
        syntax_init(&s, ctx->c);
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, &background,
                            &err) == CX_OK);
        CHECK(syntax_is_current(&s) && !syntax_is_parsing(&s) && s.layer_count == 0);
        fill = (TextEdit){inside, inside, {body, body ? body_len : 0}};
        CHECK(changeset_from_edits(&ctx->scratch, text.len, &fill, 1, &cs) == CX_OK);
        CHECK(changeset_apply(&cs, text, &next) == CX_OK);
        syntax_edit(&s, text, &cs);
        rope_release(&text);
        text = next;
    }

    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, &background, &err) == CX_OK);
    CHECK(syntax_is_current(&s) && syntax_is_parsing(&s) && s.layer_count == 1);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &scopes) == CX_OK && scopes &&
          scopes[inside] == SCOPE_STRING);
    // Edits made meanwhile reach the layer's tree when it comes.
    CHECK(changeset_from_edits(&ctx->scratch, text.len, &edit, 1, &cs) == CX_OK);
    CHECK(changeset_apply(&cs, text, &next) == CX_OK);
    syntax_edit(&s, text, &cs);
    rope_release(&text);
    text = next;
    inside += edit.text.len;
    CHECK(loop_run(loop) == CX_OK && wakes == 1 && !syntax_is_parsing(&s));
    CHECK(s.layer_count == 1 && s.layers[0].tree != NULL);
    CHECK(same_as_fresh(ctx, &s, text));
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes && scopes[inside] == SCOPE_TYPE_BUILTIN);
    syntax_destroy(&s);

    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 0, NULL, &err) == CX_OK);
    CHECK(syntax_is_current(&s) && !syntax_is_parsing(&s) && s.layer_count == 0);
    syntax_destroy(&s);

    rope_release(&text);
    arena_reset(&ctx->scratch);
    loop_destroy(loop);
    arena_destroy(&loop_arena);
}

static u8 rainbow_theme(const void *ctx, Str name) {
    Scope scope;
    (void)ctx;
    if (str_eq(name, S("rainbow.1"))) return 101;
    if (str_eq(name, S("rainbow.2"))) return 102;
    scope = scope_from_name(name);
    return (u8)scope;
}

// Brackets by depth: the theme's rainbow.N where it has them, else colours of
// its own; not inside strings or comments; the range drawn does not matter;
// and a change of the setting is not answered from the cache.
static void test_syntax_rainbow(Ctx *ctx) {
    static const char SOURCE[] = "int f(void) { return ((1)); } // (\n"
                                 "char *s = \"(\"; int g[2] = {[0] = 1};\n";
    static const char BROKEN[] = "((( int ) ] { (\n";
    const char *at = strstr(SOURCE, "((1))");
    Syntax s;
    Rope text;
    u8 *scopes = NULL, *part = NULL;
    isize paren = at - SOURCE, comment = (isize)(strstr(SOURCE, "// (") - SOURCE) + 3;
    isize string = (isize)(strstr(SOURCE, "\"(\"") - SOURCE) + 1;
    isize brace = (isize)(strstr(SOURCE, "{ return") - SOURCE);
    isize list = (isize)(strstr(SOURCE, "{[0]") - SOURCE);

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes && scopes[paren] == SCOPE_PUNCTUATION);

    s.rainbow = true;
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes && scopes[(isize)(strstr(SOURCE, "(void") - SOURCE)] == SCOPE_KEYWORD);
    CHECK(scopes && scopes[brace] == SCOPE_KEYWORD && scopes[paren] == SCOPE_STRING);
    CHECK(scopes && scopes[paren + 1] == SCOPE_FUNCTION && scopes[paren + 3] == SCOPE_FUNCTION);
    CHECK(scopes && scopes[paren + 4] == SCOPE_STRING);
    CHECK(scopes && scopes[comment] == SCOPE_COMMENT && scopes[string] == SCOPE_STRING);
    CHECK(scopes && scopes[list] == SCOPE_KEYWORD && scopes[list + 1] == SCOPE_STRING);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, paren + 1, paren + 3, &part) == CX_OK && part &&
          part[0] == SCOPE_FUNCTION && part[1] == SCOPE_NUMBER);

    languages_set_scopes(&ctx->languages, rainbow_theme, NULL);
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes && scopes[paren] == 102 && scopes[paren + 1] == 101 && scopes[brace] == 101);
    languages_set_scopes(&ctx->languages, NULL, NULL);

    s.rainbow = false;
    scopes = scopes_of(ctx, &s, text);
    CHECK(scopes && scopes[paren] == SCOPE_PUNCTUATION);
    syntax_destroy(&s);
    rope_release(&text);

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(BROKEN), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    s.rainbow = true;
    CHECK(scopes_of(ctx, &s, text) != NULL);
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

// Helper: verify that the first line starting at `line_start` in `text`
// highlights its "static", "int", and "\"text\"" tokens accurately.
static bool check_window_line(Ctx *ctx, Syntax *s, Rope text, isize line_start) {
    isize line_end = text_next_line_start(text, line_start);
    Str line = {0};
    u8 *scopes = NULL;
    if (rope_copy_str(&ctx->scratch, text, line_start, line_end, &line) != CX_OK) return false;
    if (syntax_highlight(s, &ctx->scratch, text, line_start, line_end, &scopes) != CX_OK) {
        return false;
    }
    if (!scopes) return false;
    {
        u8 *buf = arena_push(&ctx->scratch, (usize)line.len + 1, 1);
        if (!buf) return false;
        memcpy(buf, line.ptr, (usize)line.len);
        buf[line.len] = '\0';
        return word_is(scopes, (const char *)buf, "static", SCOPE_KEYWORD) &&
               word_is(scopes, (const char *)buf, "int", SCOPE_TYPE_BUILTIN) &&
               word_is(scopes, (const char *)buf, "\"text\"", SCOPE_STRING);
    }
}

// Windowed parsing: focuses on regions around viewports/cursor with
// hysteresis, supports multiple disjoint focus spans, shifts across edits,
// falls back outside the window, runs in the background with lazy language
// loading, and transitions cleanly back to full-document parsing.
static void test_syntax_windowed(Ctx *ctx) {
    RopeBuilder builder;
    Rope text = {0};
    Syntax s;
    Err err = {0};
    Status st = CX_OK;
    char line[128];
    isize bytes = 0;
    u8 *scopes = NULL;
    u64 gen;
    int i;

    rope_builder_init(&builder, &ctx->pool);
    for (i = 0; bytes < (isize)(MB(3) + KB(128)) && st == CX_OK; i++) {
        snprintf(line, sizeof line,
                 "static int f%05d(int a%05d) { return a%05d * 2 + g(a%05d, \"text\"); }\n", i, i,
                 i, i);
        st = rope_builder_append(&builder, str_from_cstr(line));
        bytes += (isize)strlen(line);
    }
    CHECK(st == CX_OK && rope_builder_finish(&builder, &text) == CX_OK);
    CHECK(text.len > (isize)MB(3));

    // 1. Focus near the start: windowed == true, window highlights, far outside is NULL.
    syntax_init(&s, ctx->c);
    {
        SyntaxSpan span = {0, 100};
        syntax_focus(&s, &span, 1);
    }
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(s.windowed && s.win_count == 1 && syntax_is_current(&s));
    CHECK(s.win_spans[0].from == 0 && s.win_spans[0].to >= SYNTAX_WINDOW_MARGIN);
    CHECK(check_window_line(ctx, &s, text, 0));
    CHECK(syntax_highlight(&s, &ctx->scratch, text, text.len - 200, text.len, &scopes) == CX_OK);
    CHECK(scopes == NULL);
    {
        SyntaxNodeInfo info = {0};
        SyntaxIndent ind = {0};
        isize a = 0, b = 0;
        CHECK(!syntax_node_at(&s, text.len - 100, text.len - 95, true, &info));
        CHECK(!syntax_step(&s, SYNTAX_PARENT, text.len - 100, text.len - 95, &a, &b));
        CHECK(syntax_indent(&s, &ctx->scratch, text, text_line_start(text, text.len - 100),
                            text_line_start(text, text.len - 100), 4, (TextColumns){8, false},
                            &ind) == CX_OK &&
              ind.column == SYNTAX_INDENT_NONE);
    }

    // 2. Hysteresis: small scroll within SYNTAX_WINDOW_KEEP_MARGIN does not re-parse;
    // large jump to middle and end shifts the window and highlights accurately.
    gen = s.generation;
    {
        isize inside_pos = s.win_spans[0].to - SYNTAX_WINDOW_KEEP_MARGIN - 200;
        SyntaxSpan small_scroll = {inside_pos, inside_pos + 40};
        syntax_focus(&s, &small_scroll, 1);
    }
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(s.generation == gen && s.windowed && syntax_is_current(&s));

    {
        isize mid = text_line_start(text, text.len / 2);
        SyntaxSpan mid_span = {mid, mid + 50};
        syntax_focus(&s, &mid_span, 1);
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) ==
              CX_OK);
        CHECK(s.generation != gen && s.windowed && s.win_count == 1 && syntax_is_current(&s));
        CHECK(s.win_spans[0].from > 0 && s.win_spans[0].to < text.len);
        CHECK(check_window_line(ctx, &s, text, mid));
        CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, 100, &scopes) == CX_OK &&
              scopes == NULL);
    }

    {
        isize end_line = text_line_start(text, text.len - 100);
        SyntaxSpan end_span = {end_line, text.len};
        gen = s.generation;
        syntax_focus(&s, &end_span, 1);
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) ==
              CX_OK);
        CHECK(s.generation != gen && s.windowed && syntax_is_current(&s));
        CHECK(s.win_spans[s.win_count - 1].to == text.len);
        CHECK(check_window_line(ctx, &s, text, end_line));
    }

    // 3. Dual focus spans: both ends highlight simultaneously; middle gap does not.
    {
        SyntaxSpan dual[2] = {{0, 100}, {text.len - 1000, text.len - 900}};
        isize tail_line = text_line_start(text, text.len - 1000);
        isize mid = text.len / 2;
        SyntaxCapture *caps = NULL;
        isize cap_count = -1;
        syntax_focus(&s, dual, 2);
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) ==
              CX_OK);
        CHECK(s.windowed && s.win_count == 2 && syntax_is_current(&s));
        CHECK(check_window_line(ctx, &s, text, 0));
        CHECK(check_window_line(ctx, &s, text, tail_line));
        CHECK(syntax_highlight(&s, &ctx->scratch, text, mid, mid + 100, &scopes) == CX_OK &&
              scopes == NULL);
        CHECK(syntax_query_range(&s, &ctx->scratch, &ctx->scratch, text, S("(identifier) @id"),
                                 mid, mid + 100, &caps, &cap_count, &err) == CX_OK &&
              cap_count == 0);
    }

    // 4. Incremental syntax_edit before the window and inside the window;
    // 5. syntax_pair / syntax_matching_bracket outside the window fall back to char counting.
    {
        isize win_pos = text_line_start(text, (isize)MB(2));
        SyntaxSpan focus_2m = {win_pos, win_pos + 40};
        TextEdit lead_edit = {0, 0, S_INIT("void z(void) { h(\")\"); }\n")};
        ChangeSet cs = {0};
        Rope next = {0};
        isize open_brace = -1, close_brace = -1, open_h = -1, quoted_close = -1, match = -1;
        Str head = {0};

        syntax_focus(&s, &focus_2m, 1);
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) ==
              CX_OK);
        CHECK(s.windowed && s.win_count == 1 && s.win_spans[0].from > 0);

        // Edit at byte 0 (before the 2 MiB window): shifts win_spans and keeps highlights accurate.
        CHECK(changeset_from_edits(&ctx->scratch, text.len, &lead_edit, 1, &cs) == CX_OK);
        CHECK(changeset_apply(&cs, text, &next) == CX_OK);
        syntax_edit(&s, text, &cs);
        rope_release(&text);
        text = next;
        win_pos += lead_edit.text.len;
        focus_2m = (SyntaxSpan){win_pos, win_pos + 40};
        syntax_focus(&s, &focus_2m, 1);
        CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) ==
              CX_OK);
        CHECK(syntax_is_current(&s));

        // Verify highlights at the shifted window match a fresh parse.
        {
            Syntax fresh;
            isize line_end = text_next_line_start(text, win_pos);
            u8 *a_scopes = NULL, *b_scopes = NULL;
            syntax_init(&fresh, ctx->c);
            syntax_focus(&fresh, &focus_2m, 1);
            CHECK(syntax_update(&fresh, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL,
                                &err) == CX_OK);
            CHECK(syntax_highlight(&s, &ctx->scratch, text, win_pos, line_end, &a_scopes) == CX_OK);
            CHECK(syntax_highlight(&fresh, &ctx->scratch, text, win_pos, line_end, &b_scopes) ==
                  CX_OK);
            CHECK(a_scopes && b_scopes &&
                  memcmp(a_scopes, b_scopes, (usize)(line_end - win_pos)) == 0);
            syntax_destroy(&fresh);
        }

        // Edit inside the window: insert a local declaration at `win_pos`.
        {
            TextEdit inner_edit = {win_pos, win_pos, S_INIT("int added_var = 789;\n")};
            Syntax fresh;
            isize check_end = win_pos + inner_edit.text.len + 60;
            u8 *a_scopes = NULL, *b_scopes = NULL;
            CHECK(changeset_from_edits(&ctx->scratch, text.len, &inner_edit, 1, &cs) == CX_OK);
            CHECK(changeset_apply(&cs, text, &next) == CX_OK);
            syntax_edit(&s, text, &cs);
            rope_release(&text);
            text = next;
            CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL,
                                &err) == CX_OK);
            CHECK(syntax_is_current(&s));

            syntax_init(&fresh, ctx->c);
            syntax_focus(&fresh, &focus_2m, 1);
            CHECK(syntax_update(&fresh, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL,
                                &err) == CX_OK);
            CHECK(syntax_highlight(&s, &ctx->scratch, text, win_pos, check_end, &a_scopes) ==
                  CX_OK);
            CHECK(syntax_highlight(&fresh, &ctx->scratch, text, win_pos, check_end, &b_scopes) ==
                  CX_OK);
            CHECK(a_scopes && b_scopes &&
                  memcmp(a_scopes, b_scopes, (usize)(check_end - win_pos)) == 0);
            syntax_destroy(&fresh);
        }

        // Outside the window (at byte 0): character-counting fallback pairs `h(` with
        // the `)` inside `")"` (which a syntax tree would skip as a string literal).
        CHECK(rope_copy_str(&ctx->scratch, text, 0, 200, &head) == CX_OK);
        for (i = 0; i < head.len; i++) {
            if (head.ptr[i] == '{' && open_brace < 0) open_brace = i;
            if (head.ptr[i] == '}' && close_brace < 0) close_brace = i;
            if (i + 1 < head.len && head.ptr[i] == 'h' && head.ptr[i + 1] == '(' && open_h < 0) {
                open_h = i + 1;
            }
            if (i + 1 < head.len && head.ptr[i] == ')' && head.ptr[i + 1] == '"' &&
                quoted_close < 0) {
                quoted_close = i;
            }
        }
        CHECK(open_brace > 0 && close_brace > open_brace && open_h > 0 && quoted_close > open_h);
        CHECK(syntax_matching_bracket(&s, text, open_brace, 0, 200, &match) &&
              match == close_brace);
        CHECK(syntax_matching_bracket(&s, text, open_h, 0, 200, &match) && match == quoted_close);
        {
            isize pa = 0, pb = 0;
            CHECK(syntax_pair(&s, text, open_h + 1, open_h + 2, '(', ')', &pa, &pb) &&
                  pa == open_h && pb == quoted_close);
        }
    }

    // 6. Background windowed parse (budget_ms = 0 with Loop) and language_load_soon path,
    // plus foreground windowed parse on >= 4 MiB rope when budget_ms > 0.
    {
        Arena loop_arena;
        Loop *loop = NULL;
        Languages bg_langs;
        Language *c_bg;
        SyntaxBackground background;
        Syntax s_bg;
        int wakes = 0;

        CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
        CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
        if (loop) {
            background = (SyntaxBackground){loop, count_wake, &wakes};
            languages_init(&bg_langs);
            CHECK(test_languages_add(&bg_langs));
            CHECK(languages_add_runtime_dir(&bg_langs, S(LAYER_RUNTIME)) == CX_OK);
            CHECK(languages_add_runtime_dir(&bg_langs, S(TEST_RUNTIME_DIR)) == CX_OK);
            c_bg = languages_by_name(&bg_langs, S("c"));
            CHECK(c_bg != NULL && c_bg->state == LANGUAGE_UNLOADED);

            syntax_init(&s_bg, c_bg);
            {
                SyntaxSpan span = {0, 100};
                syntax_focus(&s_bg, &span, 1);
            }
            CHECK(syntax_update(&s_bg, &bg_langs, &ctx->scratch, text, 0, &background, &err) ==
                  CX_OK);
            CHECK(c_bg->state == LANGUAGE_LOADING && bg_langs.loads_running == 1);
            CHECK(loop_run(loop) == CX_OK);
            CHECK(wakes == 1 && c_bg->state == LANGUAGE_READY && bg_langs.loads_running == 0);

            CHECK(syntax_update(&s_bg, &bg_langs, &ctx->scratch, text, 0, &background, &err) ==
                  CX_OK);
            CHECK(syntax_is_parsing(&s_bg) && s_bg.windowed && !syntax_is_current(&s_bg));
            CHECK(loop_run(loop) == CX_OK);
            CHECK(wakes == 2 && !syntax_is_parsing(&s_bg) && syntax_is_current(&s_bg));
            CHECK(check_window_line(ctx, &s_bg, text, text_line_start(text, 40)));
            CHECK(syntax_highlight(&s_bg, &ctx->scratch, text, text.len - 200, text.len, &scopes) ==
                      CX_OK &&
                  scopes == NULL);

            // Foreground windowed parse on a >= 4 MiB rope completes synchronously when budget > 0.
            {
                Rope big4 = {0};
                Rope extra = {0};
                Syntax s_fg;
                SyntaxSpan span = {0, 100};
                CHECK(rope_slice(text, 0, (isize)MB(1) + (isize)KB(128), &extra) == CX_OK);
                CHECK(rope_concat(text, extra, &big4) == CX_OK);
                rope_release(&extra);
                CHECK(big4.len >= (isize)MB(4));
                syntax_init(&s_fg, c_bg);
                syntax_focus(&s_fg, &span, 1);
                CHECK(syntax_update(&s_fg, &bg_langs, &ctx->scratch, big4, BUDGET_MS, &background,
                                    &err) == CX_OK);
                CHECK(!syntax_is_parsing(&s_fg) && syntax_is_current(&s_fg) && s_fg.windowed);
                syntax_destroy(&s_fg);
                rope_release(&big4);
            }

            syntax_destroy(&s_bg);
            languages_destroy(&bg_langs);
        }
        loop_destroy(loop);
        arena_destroy(&loop_arena);
    }

    // 7. Clearing focus transitions cleanly back to full-document tree.
    syntax_focus(&s, NULL, 0);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, BUDGET_MS, NULL, &err) == CX_OK);
    CHECK(!s.windowed && s.win_count == 0 && syntax_is_current(&s));
    CHECK(check_window_line(ctx, &s, text, text_line_start(text, 40)));
    CHECK(check_window_line(ctx, &s, text, text_line_start(text, text.len - 100)));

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
    CHECK(test_make_tree(&ctx.scratch, LAYER_FILES, ARRAY_COUNT(LAYER_FILES)));
    languages_init(&ctx.languages);
    CHECK(test_languages_add(&ctx.languages));
    CHECK(languages_add_runtime_dir(&ctx.languages, S(LAYER_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&ctx.languages, S(TEST_RUNTIME_DIR)) == CX_OK);
    ctx.c = languages_by_name(&ctx.languages, S("c"));
    CHECK(language_load(&ctx.languages, ctx.c, &ctx.scratch, &err) == CX_OK);
    CHECK(ctx.c->state == LANGUAGE_READY);
    if (ctx.c->state == LANGUAGE_READY) {
        test_syntax_highlights(&ctx);
        test_syntax_broken_source(&ctx);
        test_syntax_pairs(&ctx);
        test_syntax_rainbow(&ctx);
        test_syntax_without_a_grammar(&ctx);
        test_syntax_edits(&ctx);
        test_syntax_highlight_cache(&ctx);
        test_syntax_layers(&ctx);
        test_syntax_indent(&ctx);
        test_syntax_budget(&ctx);
        test_syntax_background(&ctx);
        test_syntax_layers_background(&ctx);
        test_syntax_windowed(&ctx);
    } else {
        fprintf(stderr, "  the C grammar did not load: %s\n", err.msg);
    }
    CHECK(rope_pool_live_nodes(&ctx.pool) == 0);
    CHECK(test_remove_tree(&ctx.scratch, LAYER_FILES, ARRAY_COUNT(LAYER_FILES)));

    languages_destroy(&ctx.languages);
    rope_pool_destroy(&ctx.pool);
    arena_destroy(&ctx.nodes);
    arena_destroy(&ctx.scratch);
}
