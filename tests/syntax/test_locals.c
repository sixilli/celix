// Which definition a name stands for, and where else it is named, from a
// small locals query of the tests' own against the C grammar built with
// celix (the vendored queries are tried by tests/syntax/test_grammars.c).
#include "syntax/locals.h"

#include "core/str.h"
#include "syntax/scope.h"

#include "test.h"

// A runtime directory ahead of the real one, so that the real highlight
// query colours. Functions and blocks are scopes; a function's name belongs
// to the scope around it; "skip" is not a reference. The capture of
// enumerators is of a kind celix does not know, and is turned off; the
// pattern for #define puts its definition where celix does not know of, and
// is turned off.
#define LOCALS_RUNTIME "celix_test_locals"
static const char *const LOCALS_FILES[] = {
    LOCALS_RUNTIME "/",
    LOCALS_RUNTIME "/queries/",
    LOCALS_RUNTIME "/queries/c/",
    LOCALS_RUNTIME "/queries/c/locals.scm="
                   "[(function_definition) (compound_statement)] @local.scope\n"
                   "(parameter_declaration declarator: (identifier) @local.definition.parameter)\n"
                   "(init_declarator declarator: (identifier) @local.definition.var)\n"
                   "(declaration declarator: (identifier) @local.definition.var)\n"
                   "((function_declarator declarator: (identifier) @local.definition.function)\n"
                   " (#set! definition.function.scope \"parent\"))\n"
                   "(enumerator name: (identifier) @local.definition.associated)\n"
                   "((preproc_def name: (identifier) @local.definition.macro)\n"
                   " (#set! definition.macro.scope \"sideways\"))\n"
                   "((identifier) @local.reference (#not-eq? @local.reference \"skip\"))\n",
};

//                            0         1         2         3         4
//                            0123456789012345678901234567890123456789012345678
static const char SOURCE[] = "#define N 3\n"                          //   0..11
                             "enum { RED };\n"                        //  12..25
                             "int total;\n"                           //  26..36
                             "static int add(int a, int b) {\n"       //  37..67
                             "    int t = a + b;\n"                   //  68..86
                             "    {\n"                                //  87..92
                             "        int a = 2;\n"                   //  93..111
                             "        t = t + a + skip;\n"            // 112..137
                             "    }\n"                                // 138..143
                             "    return t + a + total + add(N, RED);\n"
                             "}\n"
                             "int other(int c) { return c + a; }\n";

typedef struct Ctx {
    Arena scratch;
    Arena nodes;
    RopePool pool;
    Languages languages;
    Language *c;
} Ctx;

// Where the `nth` (from 0) occurrence of `word` is in SOURCE.
static isize at(const char *word, int nth) {
    const char *p = strstr(SOURCE, word);
    while (p && nth-- > 0) p = strstr(p + 1, word);
    return p ? p - SOURCE : -1;
}

// True if the definition of the name at `pos` is known and starts at `want`;
// with `want` -1, true if it is not known.
static bool defined_at(Ctx *ctx, Syntax *s, Rope text, isize pos, isize want) {
    SyntaxSpan got = {0};
    bool found = true;
    if (locals_definition(s, &ctx->scratch, text, pos, &found, &got) != CX_OK) return false;
    if (found ? got.from != want : want >= 0) {
        fprintf(stderr, "  definition of the name at %d: %s %d, not %d\n", (int)pos,
                found ? "at" : "not known", (int)got.from, (int)want);
        return false;
    }
    return true;
}

static void test_locals_resolve(Ctx *ctx) {
    Syntax s;
    Rope text;
    Err err = {0};
    SyntaxSpan *spans = NULL;
    isize count = -1;
    u8 *scopes = NULL;
    ChangeSet cs;

    CHECK(rope_from_str(&ctx->pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 120000, NULL, &err) == CX_OK);
    CHECK(ctx->c->locals != NULL && ctx->c->problems == NULL);

    // A parameter; the block's own "a" inside the block; a name of the file,
    // and a function, whose name belongs to the file: from anywhere in it.
    CHECK(defined_at(ctx, &s, text, at("a + b", 0), at("a,", 0)));
    CHECK(defined_at(ctx, &s, text, at("a + skip", 0), at("a = 2", 0)));
    CHECK(defined_at(ctx, &s, text, at("a + total", 0), at("a,", 0)));
    CHECK(defined_at(ctx, &s, text, at("total +", 0), at("total;", 0)));
    CHECK(defined_at(ctx, &s, text, at("add(N", 0), at("add(int", 0)));
    CHECK(defined_at(ctx, &s, text, at("t + a +", 0), at("t = a", 0)));
    // On a definition, that definition.
    CHECK(defined_at(ctx, &s, text, at("b)", 0), at("b)", 0)));
    // Not known: the parameter of another function; a name whose pattern
    // is off, by its kind or where it puts it; one a condition turns away;
    // what is not a name.
    CHECK(defined_at(ctx, &s, text, at("a; }", 0), -1));
    CHECK(defined_at(ctx, &s, text, at("RED)", 0), -1));
    CHECK(defined_at(ctx, &s, text, at("N, RED", 0), -1));
    CHECK(defined_at(ctx, &s, text, at("skip", 0), -1));
    CHECK(defined_at(ctx, &s, text, at("{\n", 0), -1));

    // Everything that names the parameter "a", from a use of it or from it,
    // and not the block's "a".
    CHECK(locals_references(&s, &ctx->scratch, text, at("a + total", 0), &spans, &count) ==
          CX_OK);
    CHECK(count == 3 && spans && spans[0].from == at("a,", 0) && spans[1].from == at("a + b", 0) &&
          spans[2].from == at("a + total", 0) && spans[2].to == spans[2].from + 1);
    CHECK(locals_references(&s, &ctx->scratch, text, at("a,", 0), &spans, &count) == CX_OK &&
          count == 3);
    CHECK(locals_references(&s, &ctx->scratch, text, at("t = t", 0), &spans, &count) == CX_OK &&
          count == 4);
    CHECK(locals_references(&s, &ctx->scratch, text, at("a; }", 0), &spans, &count) == CX_OK &&
          count == 0 && spans == NULL);

    // A use of the parameter is drawn as one; the block's "a", a variable,
    // as a variable.
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, text.len, &scopes) == CX_OK && scopes);
    if (scopes) {
        CHECK(scopes[at("a + b", 0)] == SCOPE_VARIABLE_PARAMETER);
        CHECK(scopes[at("b;", 0)] == SCOPE_VARIABLE_PARAMETER);
        CHECK(scopes[at("a + total", 0)] == SCOPE_VARIABLE_PARAMETER);
        CHECK(scopes[at("a + skip", 0)] == SCOPE_VARIABLE);
        CHECK(scopes[at("c + a", 0)] == SCOPE_VARIABLE_PARAMETER);
        CHECK(scopes[at("a; }", 0)] == SCOPE_VARIABLE);
        CHECK(scopes[at("total +", 0)] == SCOPE_VARIABLE);
    }
    // Part of the text is drawn as that part of the whole.
    {
        u8 *part = NULL;
        isize from = at("    return", 0), to = at("}\nint other", 0);
        CHECK(syntax_highlight(&s, &ctx->scratch, text, from, to, &part) == CX_OK && part &&
              scopes && memcmp(part, scopes + from, (usize)(to - from)) == 0);
    }

    // A tree behind the text knows nothing.
    CHECK(changeset_identity(&ctx->scratch, text.len, &cs) == CX_OK);
    syntax_edit(&s, text, &cs);
    CHECK(defined_at(ctx, &s, text, at("a + b", 0), -1));
    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// In a file larger than LOCALS_REACH, what is within a function is known,
// and what depends on the whole file is not: a name of the file defined at
// its top, used at its end, and the uses of that name.
static void test_locals_reach(Ctx *ctx) {
    static const char TOP[] = "int total;\nint f(int p) { return p; }\n";
    static const char END[] = "int g(void) { return total; }\n";
    RopeBuilder builder;
    Syntax s;
    Rope text = {0};
    Err err = {0};
    SyntaxSpan *spans = NULL;
    isize count = -1, use = (isize)strlen("int total;\nint f(int p) { return "), last;
    u8 *scopes = NULL;
    Status st;
    int i;

    rope_builder_init(&builder, &ctx->pool);
    st = rope_builder_append(&builder, str_from_cstr(TOP));
    for (i = 0; st == CX_OK && i < 160000; i++) st = rope_builder_append(&builder, S("int x;\n"));
    if (st == CX_OK) st = rope_builder_append(&builder, str_from_cstr(END));
    CHECK(st == CX_OK && rope_builder_finish(&builder, &text) == CX_OK);
    CHECK(text.len > LOCALS_REACH);
    last = text.len - (isize)strlen("total; }\n");
    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 120000, NULL, &err) == CX_OK);
    CHECK(defined_at(ctx, &s, text, use, (isize)strlen("int total;\nint f(int ")));
    CHECK(locals_references(&s, &ctx->scratch, text, use, &spans, &count) == CX_OK && count == 2);
    CHECK(syntax_highlight(&s, &ctx->scratch, text, 0, 100, &scopes) == CX_OK && scopes &&
          scopes[use] == SCOPE_VARIABLE_PARAMETER);
    CHECK(defined_at(ctx, &s, text, last, -1));
    CHECK(locals_references(&s, &ctx->scratch, text, 4, &spans, &count) == CX_OK && count == 0);
    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

// Many scopes defining the same variable name: every reference resolves to
// its own scope's definition accurately, and references stay in sorted order.
static void test_locals_many_same_name(Ctx *ctx) {
    enum { FUNCS = 200 };
    static const char HEAD[] = "int x = 0;\n";
    static const char MID[] = "x = 1; return ";
    static const char END[] = "x; }\n";
    static const char TAIL[] = "int g(void) { return x; }\n";
    RopeBuilder builder;
    Syntax s;
    Rope text = {0};
    Err err = {0};
    isize def_pos[FUNCS] = {0}, use_pos[FUNCS] = {0}, global_def, global_use;
    SyntaxSpan *spans = NULL;
    LocalsUse *uses = NULL;
    isize count = -1, offset = 0, j;
    Status st;
    int i;

    rope_builder_init(&builder, &ctx->pool);
    global_def = (isize)strlen("int ");
    st = rope_builder_append(&builder, str_from_cstr(HEAD));
    offset = (isize)strlen(HEAD);
    for (i = 0; st == CX_OK && i < FUNCS; i++) {
        char line[64];
        int p1 = snprintf(line, sizeof line, "int f%d(void) { int ", i);
        isize mid_len = (isize)(sizeof MID - 1);
        isize end_len = (isize)(sizeof END - 1);
        isize len;
        CHECK(p1 > 0 && (usize)p1 + (usize)mid_len + (usize)end_len < sizeof line);
        if (p1 <= 0 || (usize)p1 + (usize)mid_len + (usize)end_len >= sizeof line) break;
        memcpy(line + p1, MID, (usize)mid_len);
        memcpy(line + p1 + mid_len, END, (usize)end_len);
        def_pos[i] = offset + (isize)p1;
        use_pos[i] = offset + (isize)p1 + mid_len;
        len = (isize)p1 + mid_len + end_len;
        st = rope_builder_append(&builder, (Str){(const u8 *)line, len});
        offset += len;
    }
    global_use = offset + (isize)strlen("int g(void) { return ");
    if (st == CX_OK) st = rope_builder_append(&builder, str_from_cstr(TAIL));
    CHECK(st == CX_OK && rope_builder_finish(&builder, &text) == CX_OK);
    CHECK(text.len < LOCALS_REACH);

    syntax_init(&s, ctx->c);
    CHECK(syntax_update(&s, &ctx->languages, &ctx->scratch, text, 120000, NULL, &err) == CX_OK);

    for (i = 0; i < FUNCS; i++) {
        CHECK(defined_at(ctx, &s, text, use_pos[i], def_pos[i]));
        if (i == 0 || i == FUNCS / 2 || i == FUNCS - 1) {
            CHECK(locals_references(&s, &ctx->scratch, text, use_pos[i], &spans, &count) == CX_OK);
            CHECK(count == 2 && spans && spans[0].from == def_pos[i] &&
                  spans[1].from == use_pos[i]);
        }
        arena_reset(&ctx->scratch);
    }
    CHECK(defined_at(ctx, &s, text, global_use, global_def));
    CHECK(locals_references(&s, &ctx->scratch, text, global_use, &spans, &count) == CX_OK);
    CHECK(count == 2 && spans && spans[0].from == global_def && spans[1].from == global_use);

    CHECK(locals_uses(&s, &ctx->scratch, text, 0, text.len, &uses, &count) == CX_OK);
    CHECK(count == FUNCS + 1 && uses != NULL);
    for (j = 0; uses && j < count; j++) {
        CHECK(uses[j].kind == LANGUAGE_LOCAL_VAR);
    }

    syntax_destroy(&s);
    rope_release(&text);
    arena_reset(&ctx->scratch);
}

void test_locals(void) {
    static Ctx ctx;
    Err err = {0};

    CHECK(arena_init(&ctx.scratch, MB(256)) == CX_OK);
    CHECK(arena_init(&ctx.nodes, MB(256)) == CX_OK);
    rope_pool_init(&ctx.pool, &ctx.nodes);
    CHECK(test_make_tree(&ctx.scratch, LOCALS_FILES, ARRAY_COUNT(LOCALS_FILES)));
    languages_init(&ctx.languages);
    CHECK(test_languages_add(&ctx.languages));
    CHECK(languages_add_runtime_dir(&ctx.languages, S(LOCALS_RUNTIME)) == CX_OK);
    CHECK(languages_add_runtime_dir(&ctx.languages, S(TEST_RUNTIME_DIR)) == CX_OK);
    ctx.c = languages_by_name(&ctx.languages, S("c"));
    CHECK(language_load(&ctx.languages, ctx.c, &ctx.scratch, &err) == CX_OK);
    CHECK(ctx.c->state == LANGUAGE_READY);
    if (ctx.c->state == LANGUAGE_READY) {
        test_locals_resolve(&ctx);
        test_locals_reach(&ctx);
        test_locals_many_same_name(&ctx);
    } else {
        fprintf(stderr, "  the C grammar did not load: %s\n", err.msg);
    }
    CHECK(rope_pool_live_nodes(&ctx.pool) == 0);
    CHECK(test_remove_tree(&ctx.scratch, LOCALS_FILES, ARRAY_COUNT(LOCALS_FILES)));
    languages_destroy(&ctx.languages);
    rope_pool_destroy(&ctx.pool);
    arena_destroy(&ctx.nodes);
    arena_destroy(&ctx.scratch);
}
