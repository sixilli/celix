#include "core/editorconfig.h"

#include "core/str.h"

#include "test.h"

static bool matches(const char *pattern, const char *path) {
    return editorconfig_match(str_from_cstr(pattern), str_from_cstr(path));
}

static void test_editorconfig_glob(void) {
    // A pattern with no slash matches the name at any depth; '*' stays in a step.
    CHECK(matches("*.c", "a.c") && matches("*.c", "src/core/a.c") && !matches("*.c", "a.h"));
    CHECK(matches("*", "x") && matches("*", "a/b") && !matches("*.c", "a.c.orig"));
    CHECK(matches("a?c", "abc") && !matches("a?c", "ac") && !matches("a?c", "a/c"));
    CHECK(matches("Makefile", "build/Makefile") && !matches("Makefile", "Makefile.in"));

    // With a slash it is anchored at the directory of the file; '**' crosses steps.
    CHECK(matches("src/*.c", "src/a.c") && !matches("src/*.c", "x/src/a.c") &&
          !matches("src/*.c", "src/sub/a.c"));
    CHECK(matches("/a.c", "a.c") && !matches("/a.c", "d/a.c"));
    CHECK(matches("src/**.c", "src/sub/deep/a.c") && matches("**/test/*.c", "a/test/x.c"));
    CHECK(matches("a/**/z", "a/z") && matches("a/**/z", "a/b/c/z") && !matches("a/**/z", "b/z"));
    CHECK(matches("**", "a/b/c"));

    // Character classes.
    CHECK(matches("[abc].x", "b.x") && !matches("[abc].x", "d.x") && matches("[a-c].x", "c.x"));
    CHECK(matches("[!abc].x", "d.x") && !matches("[!abc].x", "a.x") && !matches("[a-c].x", "/.x"));
    CHECK(matches("[", "[") && matches("a[b", "a[b"));

    // Braces: choices, nesting, numbers, and the single choice that is literal.
    CHECK(matches("*.{c,h}", "a.h") && matches("*.{c,h}", "a.c") && !matches("*.{c,h}", "a.o"));
    CHECK(matches("{a,b{1,2}}.x", "b2.x") && matches("{a,b{1,2}}.x", "a.x") &&
          !matches("{a,b{1,2}}.x", "b3.x"));
    CHECK(matches("f{1..12}.t", "f7.t") && matches("f{1..12}.t", "f12.t") &&
          !matches("f{1..12}.t", "f13.t") && !matches("f{1..12}.t", "f0.t") &&
          matches("n{-3..3}", "n-2") && !matches("n{-3..3}", "n-4") &&
          matches("f{1..12}3", "f123"));
    CHECK(matches("{x}", "{x}") && !matches("{x}", "x") && matches("a{", "a{"));
    CHECK(matches("{*.c,Makefile}", "dir/Makefile") && matches("{*.c,Makefile}", "q.c"));

    // An escape makes the character itself.
    CHECK(matches("a\\*b", "a*b") && !matches("a\\*b", "axb") && matches("a\\{b,c}", "a{b,c}"));
}

static EditorconfigProps read_props(const char *text, const char *path) {
    EditorconfigProps props = {0};
    EditorconfigReport report = editorconfig_apply(str_from_cstr(text), str_from_cstr(path), &props);
    CHECK(report.problems == 0);
    editorconfig_settle(&props);
    return props;
}

static void test_editorconfig_properties(void) {
    EditorconfigProps p;
    EditorconfigReport report;
    EditorconfigProps raw = {0};

    p = read_props("root = true\n[*]\nindent_style = tab\nend_of_line = crlf\ncharset = utf-8-bom\n"
                   "insert_final_newline = true\ntrim_trailing_whitespace = FALSE\ntab_width = 8\n",
                   "a.c");
    CHECK(p.indent_style == EDITORCONFIG_STYLE_TAB && p.end_of_line == EDITORCONFIG_EOL_CRLF &&
          p.charset == EDITORCONFIG_CHARSET_UTF8_BOM &&
          p.insert_final_newline == EDITORCONFIG_FLAG_TRUE &&
          p.trim_trailing_whitespace == EDITORCONFIG_FLAG_FALSE && p.tab_width == 8);
    CHECK(p.indent_size == 8); // tab indentation with no size takes the tab width

    // Sections that do not match say nothing; the later of two that do wins.
    p = read_props("[*.py]\nindent_size = 4\n[*]\nindent_style = space\nindent_size = 2\n"
                   "[a.*]\nindent_size = 3\n",
                   "dir/a.c");
    CHECK(p.indent_style == EDITORCONFIG_STYLE_SPACE && p.indent_size == 3 && p.tab_width == 3);
    p = read_props("# note\n; note\n\n[*]\nINDENT_SIZE = tab\ntab_width = 4\ncharset = latin1\n",
                   "x");
    CHECK(p.indent_size == 4 && p.charset == EDITORCONFIG_CHARSET_OTHER);

    // "unset" takes back what was asked before it.
    p = read_props("[*]\nindent_style = tab\n[*.c]\nindent_style = unset\nend_of_line = unset\n",
                   "a.c");
    CHECK(p.indent_style == EDITORCONFIG_STYLE_NONE && p.end_of_line == EDITORCONFIG_EOL_NONE);

    // The farther file first, then the nearer: the nearer wins.
    CHECK(editorconfig_apply(S("[*]\nindent_size = 8\nend_of_line = lf\n"), S("a"), &raw)
              .problems == 0);
    CHECK(editorconfig_apply(S("[*]\nindent_size = 2\n"), S("a"), &raw).problems == 0);
    editorconfig_settle(&raw);
    CHECK(raw.indent_size == 2 && raw.end_of_line == EDITORCONFIG_EOL_LF);

    CHECK(editorconfig_is_root(S("# top\nroot = TRUE\n[*]\n")));
    CHECK(!editorconfig_is_root(S("[*]\nroot = true\n")) &&
          !editorconfig_is_root(S("root = false\n")) && !editorconfig_is_root(S("")));

    // What is not understood is counted, with the first line, and the rest is read.
    raw = (EditorconfigProps){0};
    report = editorconfig_apply(S("[*]\r\nindent_size = wide\r\nnonsense\r\n[bad\r\n"
                                  "tab_width = 3\r\nunknown_key = x\r\n"),
                                S("a"), &raw);
    CHECK(report.problems == 3 && report.first_problem_line == 2 && raw.indent_size == 0);
    raw = (EditorconfigProps){0};
    CHECK(editorconfig_apply(S("[*]\r\ntab_width = 3\r\n"), S("a"), &raw).problems == 0 &&
          raw.tab_width == 3);
}

void test_editorconfig(void) {
    test_editorconfig_glob();
    test_editorconfig_properties();
}
