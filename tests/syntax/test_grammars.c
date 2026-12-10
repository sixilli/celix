// Which of the grammars in the runtime directories work: each is loaded, its
// highlight query is looked over, and a short sample is parsed and coloured.
// What is wrong with the queries is printed, not failed on: it is a list to
// work through. A grammar that does not load, or a sample that lacks the
// colours it should have, fails.
//
// The grammars are the person's to have or not, so nothing here runs unless
// CELIX_TEST_GRAMMARS=1 is set. CELIX_TEST_GRAMMAR_DIR names one more
// runtime directory to look in (build/grammar-try, say).
#include <tree_sitter/api.h>

#include "core/str.h"
#include "editor/languages_file.h"
#include "platform/os.h"
#include "syntax/scope.h"
#include "syntax/syntax.h"

#include "test.h"

typedef struct GrammarSample {
    const char *name;
    Scope want[3]; // each must colour some byte of the sample; SCOPE_NONE: not asked
    const char *text;
    // Text objects: NULL where the language has no query. The function that
    // holds `fn_anchor` must start with `fn_head`; the parameter that holds
    // the first byte of `param` must be exactly `param`.
    const char *fn_anchor;
    const char *fn_head;
    const char *param;
} GrammarSample;

static const GrammarSample SAMPLES[] = {
    {"bash",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "#!/bin/bash\n# greet\nname=\"world\"\nif [ -n \"$name\" ]; then\n"
     "  echo \"hello $name\"\nfi\nfor i in 1 2 3; do\n  echo $i\ndone\n"
     "greet() { return 0; }\n",
     NULL, NULL, NULL},
    {"c",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "#include <stdio.h>\n\n/* entry */\nint main(void) {\n    // say hello\n"
     "    const char *s = \"hello\";\n    for (int i = 0; i < 3; i++) {\n"
     "        printf(\"%s\\n\", s);\n    }\n    return 0;\n}\n",
     "printf", "int main", "void"},
    {"cpp",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "#include <string>\n\n// a class\nclass Greeter {\npublic:\n"
     "    std::string name = \"world\";\n    virtual ~Greeter() = default;\n"
     "    auto greet() const -> std::string { return \"hi \" + name; }\n};\n"
     "namespace app { template <typename T> T id(T v) { return v; } }\n",
     "return v", "T id", "T v"},
    {"css",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "@import \"base.css\";\n/* page */\nbody {\n  color: #333;\n  margin: 0 auto;\n"
     "  font-family: \"Helvetica\", sans-serif;\n}\na:hover { color: red; }\n"
     ".card > p { padding: 4px; }\n@media (max-width: 600px) { body { margin: 0; } }\n",
     NULL, NULL, NULL},
    {"go",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "package main\n\nimport \"fmt\"\n\n// greet says hello\nfunc greet(name string) string {\n"
     "\treturn \"hello \" + name\n}\n\nfunc main() {\n\tfor i := 0; i < 3; i++ {\n"
     "\t\tfmt.Println(greet(\"world\"))\n\t}\n}\n",
     "return \"hello", "func greet", "name string"},
    {"html",
     {SCOPE_TAG, SCOPE_STRING, SCOPE_COMMENT},
     "<!DOCTYPE html>\n<html>\n<head><title>Hi</title></head>\n<!-- body follows -->\n"
     "<body class=\"main\">\n  <p id=\"a\">hello</p>\n  <a href=\"/x\">link</a>\n</body>\n"
     "</html>\n",
     NULL, NULL, NULL},
    {"java",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "package app;\n\n/** A greeter. */\npublic class Greeter {\n    // the name\n"
     "    private final String name = \"world\";\n    public String greet(String who) {\n"
     "        return \"hello \" + who;\n    }\n}\n",
     "return \"hello", "public String greet", "String who"},
    {"javascript",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "// greet\nconst name = \"world\";\nfunction greet(who) {\n  return `hello ${who}`;\n}\n"
     "class A { constructor() { this.x = 1; } }\nfor (let i = 0; i < 3; i++) {\n"
     "  console.log(greet(name));\n}\nexport default greet;\n",
     "return `hello", "function greet", "who"},
    {"json",
     {SCOPE_NONE, SCOPE_STRING, SCOPE_NONE},
     "{\n  \"name\": \"celix\",\n  \"version\": 1,\n  \"tags\": [\"a\", \"b\"],\n"
     "  \"nested\": {\"ok\": true, \"none\": null},\n  \"pi\": 3.14,\n  \"empty\": {},\n"
     "  \"list\": [1, 2, 3],\n  \"last\": \"x\"\n}\n",
     NULL, NULL, NULL},
    {"lua",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "-- greet\nlocal name = \"world\"\nlocal function greet(who)\n  return \"hello \" .. who\nend\n"
     "for i = 1, 3 do\n  print(greet(name))\nend\nif name then print('yes') end\n"
     "return { greet = greet }\n",
     "return \"hello", "local function greet", "who"},
    {"python",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "# greet\nimport os\n\ndef greet(name):\n    \"\"\"Say hello.\"\"\"\n"
     "    return \"hello \" + name\n\nclass A:\n    x = 1\n\nfor i in range(3):\n"
     "    print(greet('world'))\n",
     "return \"hello", "def greet", "name"},
    {"rust",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "// greet\nuse std::fmt;\n\nstruct Greeter {\n    name: String,\n}\n\nimpl Greeter {\n"
     "    fn greet(&self) -> String {\n        format!(\"hello {}\", self.name)\n    }\n}\n"
     "fn main() { let g = Greeter { name: \"world\".to_string() }; println!(\"{}\", g.greet()); }\n",
     "format!", "fn greet", "&self"},
    {"toml",
     {SCOPE_NONE, SCOPE_STRING, SCOPE_COMMENT},
     "# a file\ntitle = \"celix\"\nversion = 1\nenabled = true\n\n[owner]\nname = \"a\"\n"
     "tags = [\"x\", \"y\"]\n\n[[items]]\nid = 3\n",
     NULL, NULL, NULL},
    {"typescript",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "// greet\ninterface Named { name: string }\nconst name: string = \"world\";\n"
     "function greet(who: Named): string {\n  return `hello ${who.name}`;\n}\n"
     "class A implements Named { name = \"a\"; }\nfor (let i = 0; i < 3; i++) {\n"
     "  console.log(greet(new A()));\n}\nexport default greet;\n",
     "return `hello", "function greet", "who: Named"},
    {"zig",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "const std = @import(\"std\");\n\n// greet\nfn greet(name: []const u8) void {\n"
     "    std.debug.print(\"hello {s}\\n\", .{name});\n}\n\npub fn main() void {\n"
     "    var i: u32 = 0;\n    while (i < 3) : (i += 1) greet(\"world\");\n}\n",
     "std.debug.print", "fn greet", "name: []const u8"},
};

static bool predicate_is_supported(Str name) {
    if (str_starts_with(name, S("not-"))) name = (Str){name.ptr + 4, name.len - 4};
    return str_eq(name, S("eq?")) || str_eq(name, S("match?")) ||
           str_eq(name, S("lua-match?")) || str_eq(name, S("any-of?"));
}

// Prints what is amiss in a loaded language's highlight query: predicates
// nothing here understands (they count as true), and captures that no
// scope stands for (they paint nothing).
static void report_query(const Language *language) {
    const TSQuery *query = language->highlights;
    u32 pattern, id;

    if (!query) {
        fprintf(stderr, "  %s: no highlight query\n", language->name);
        return;
    }
    for (pattern = 0; pattern < language->pattern_count; pattern++) {
        u32 count = 0, i;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, pattern, &count);
        for (i = 0; i < count; i++) {
            u32 len = 0;
            const char *name;
            Str s;
            if (steps[i].type != TSQueryPredicateStepTypeString) continue;
            name = ts_query_string_value_for_id(query, steps[i].value_id, &len);
            s = (Str){(const u8 *)name, (isize)len};
            if (i == 0 || steps[i - 1].type == TSQueryPredicateStepTypeDone) {
                if (s.len > 0 && s.ptr[s.len - 1] == '?' && !predicate_is_supported(s)) {
                    fprintf(stderr, "  %s: unknown predicate #%.*s (pattern %u)\n", language->name,
                            (int)s.len, name, pattern);
                }
            }
        }
    }
    for (id = 0; id < language->capture_count; id++) {
        u32 len = 0;
        const char *name = ts_query_capture_name_for_id(query, id, &len);
        if (language->capture_scope[id] == SCOPE_NONE) {
            fprintf(stderr, "  %s: capture @%.*s has no scope\n", language->name, (int)len, name);
        }
    }
}

void test_grammars(void) {
    static Arena scratch, nodes;
    static RopePool pool;
    static Languages languages;
    LanguagesFileReport report = {0};
    Str value, extra;
    isize i, k, loaded = 0;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    if (os_env_get(&scratch, S("CELIX_TEST_GRAMMARS"), &value) != CX_OK || !str_eq(value, S("1"))) {
        arena_destroy(&scratch);
        return;
    }
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    languages_init(&languages);
    CHECK(languages_add_runtime_dir(&languages, S(TEST_RUNTIME_DIR)) == CX_OK);
    if (os_env_get(&scratch, S("CELIX_TEST_GRAMMAR_DIR"), &extra) == CX_OK) {
        CHECK(languages_add_runtime_dir(&languages, extra) == CX_OK);
    }
    CHECK(languages_file_load(&languages, &scratch, &report) == CX_OK && report.problems == 0);

    for (i = 0; i < languages.count; i++) {
        Language *language = &languages.items[i];
        const GrammarSample *sample = NULL;
        Syntax s;
        Rope text;
        Err err = {0};
        u8 *scopes = NULL;
        bool seen[SCOPE_COUNT] = {false};
        Status st;

        arena_reset(&scratch);
        st = language_load(&languages, language, &scratch, &err);
        if (st != CX_OK) {
            fprintf(stderr, "  %s: does not load: %s\n", language->name, err.msg);
            CHECK(false);
            continue;
        }
        if (language->state != LANGUAGE_READY) {
            fprintf(stderr, "  %s: library not in the runtime\n", language->name);
            continue;
        }
        loaded++;
        report_query(language);
        if (language->problems) {
            fprintf(stderr, "  %s: queries partly unusable: %s\n", language->name,
                    language->problems);
            CHECK(!strstr(language->problems, "textobjects.scm"));
        }
        for (k = 0; k < (isize)(sizeof SAMPLES / sizeof SAMPLES[0]); k++) {
            if (strcmp(SAMPLES[k].name, language->name) == 0) sample = &SAMPLES[k];
        }
        if (!sample) {
            fprintf(stderr, "  %s: no sample to parse\n", language->name);
            CHECK(false);
            continue;
        }
        CHECK(rope_from_str(&pool, str_from_cstr(sample->text), &text) == CX_OK);
        syntax_init(&s, language);
        CHECK(syntax_update(&s, &languages, &scratch, text, 120000, NULL, &err) == CX_OK);
        CHECK(syntax_highlight(&s, &scratch, text, 0, text.len, &scopes) == CX_OK);
        if (!scopes) {
            fprintf(stderr, "  %s: the sample was not coloured\n", language->name);
            CHECK(false);
        }
        for (k = 0; scopes && k < text.len; k++) seen[scopes[k]] = true;
        for (k = 0; scopes && k < 3; k++) {
            if (sample->want[k] == SCOPE_NONE) continue;
            if (!seen[sample->want[k]]) {
                fprintf(stderr, "  %s: no %s in the sample\n", language->name,
                        scope_name(sample->want[k]));
                CHECK(false);
            }
        }
        if (sample->fn_head) {
            const char *at = strstr(sample->text, sample->fn_anchor);
            const char *par = strstr(sample->text, sample->param);
            isize from = 0, to = 0, head_len = (isize)strlen(sample->fn_head);
            isize in_from = 0, in_to = 0;
            Str got = {0};

            CHECK(syntax_has_objects(&s) && at && par);
            if (at && syntax_has_objects(&s)) {
                isize pos = at - sample->text;
                bool found = syntax_object_around(&s, LANGUAGE_OBJECT_FUNCTION, false, pos, pos + 1,
                                                  &from, &to);
                CHECK(found && rope_slice(&scratch, text, from, to, &got) == CX_OK);
                if (!found || got.len < head_len || memcmp(got.ptr, sample->fn_head, (usize)head_len)) {
                    fprintf(stderr, "  %s: the function around \"%s\" is [%d, %d)\n", language->name,
                            sample->fn_anchor, (int)from, (int)to);
                    CHECK(false);
                }
                found = syntax_object_around(&s, LANGUAGE_OBJECT_FUNCTION, true, pos, pos + 1,
                                             &in_from, &in_to);
                CHECK(found && in_from >= from && in_to <= to && in_to > in_from);
            }
            if (par && syntax_has_objects(&s)) {
                isize pos = par - sample->text;
                isize len = (isize)strlen(sample->param);
                bool found = syntax_object_around(&s, LANGUAGE_OBJECT_PARAMETER, true, pos, pos + 1,
                                                  &from, &to);
                if (!found || to - from != len) {
                    fprintf(stderr, "  %s: the parameter at \"%s\" is [%d, %d)\n", language->name,
                            sample->param, (int)from, (int)to);
                    CHECK(false);
                } else {
                    fprintf(stderr, "  %s: function and parameter selected\n", language->name);
                }
            }
        }
        syntax_destroy(&s);
        rope_release(&text);
    }
    fprintf(stderr, "test_grammars: %d of %d languages have a library\n", (int)loaded,
            (int)languages.count);
    CHECK(loaded > 0);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    languages_destroy(&languages);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
