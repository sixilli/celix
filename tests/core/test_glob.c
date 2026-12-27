#include "core/glob.h"

#include "core/str.h"

#include "test.h"

static bool m(const char *pattern, const char *text) {
    return glob_match(str_from_cstr(pattern),
                      str_from_cstr(text));
}

void test_glob(void) {
    // Plain text matches itself, all of it.
    CHECK(m("abc", "abc") && !m("abc", "abcd") && !m("abc", "ab") && !m("abc", "Abc"));
    CHECK(m("", "") && !m("", "a") && !m("a", ""));

    // "?" and "*" stay inside one path component.
    CHECK(m("a?c", "abc") && !m("a?c", "ac") && !m("a?c", "a/c"));
    CHECK(m("*.c", "main.c") && m("*.c", ".c") && !m("*.c", "main.h") && !m("*.c", "src/main.c"));
    CHECK(m("*", "anything") && m("*", "") && !m("*", "a/b"));
    CHECK(m("a*b*c", "aXXbYYc") && m("a*b*c", "abc") && !m("a*b*c", "aXXbYY"));
    CHECK(m("src/*.c", "src/main.c") && !m("src/*.c", "src/core/rope.c"));
    CHECK(m("*a", "aaa") && m("a*a", "aa") && !m("a*a", "a"));
    // "?" is one character, not one byte.
    CHECK(m("?", "\xC3\xA9") && m("a?b", "a\xE6\x97\xA5" "b") && !m("??", "\xC3\xA9"));

    // "**" crosses directories.
    CHECK(m("**/x.c", "x.c") && m("**/x.c", "a/x.c") && m("**/x.c", "a/b/c/x.c"));
    CHECK(!m("**/x.c", "a/yx.c"));
    CHECK(m("a/**", "a/b") && m("a/**", "a/b/c/d") && !m("a/**", "a") && !m("a/**", "b/a/c"));
    CHECK(m("a/**/b", "a/b") && m("a/**/b", "a/x/b") && m("a/**/b", "a/x/y/b"));
    CHECK(!m("a/**/b", "a/xb") && !m("a/**/b", "ab"));
    CHECK(m("**", "") && m("**", "a/b/c") && m("**/*.o", "build/x/y.o"));

    // Classes.
    CHECK(m("[abc]", "b") && !m("[abc]", "d") && !m("[abc]", "ab"));
    CHECK(m("[a-c]x", "bx") && !m("[a-c]x", "dx") && m("[a-cx-z]", "y"));
    CHECK(m("[!a-c]", "d") && !m("[!a-c]", "b") && m("[^a]", "b") && !m("[^a]", "a"));
    CHECK(m("[]]", "]") && m("[!]]", "a") && !m("[!]]", "]"));
    CHECK(m("[a-]", "-") && m("[a-]", "a") && m("*.[ch]", "x.h") && !m("*.[ch]", "x.o"));
    CHECK(!m("[a/]", "/") && !m("[!a]", "/")); // never a separator
    CHECK(m("[\xC3\xA0-\xC3\xA9]", "\xC3\xA5")); // ranges of characters, not bytes
    // An unclosed bracket is just a bracket.
    CHECK(m("a[b", "a[b") && !m("a[b", "ab"));

    // Escapes.
    CHECK(m("\\*", "*") && !m("\\*", "a") && m("a\\?", "a?") && !m("a\\?", "ab"));
    CHECK(m("\\[a]", "[a]") && m("[\\]]", "]") && m("\\\\", "\\"));

    // A pattern that would take for ever to work through gives up instead.
    CHECK(!m("*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b",
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));

    // Pattern detection.
    CHECK(!glob_is_pattern(S("main.go")) && !glob_is_pattern(S("src/editor/command.c")));
    CHECK(!glob_is_pattern(S("foo[bar")) && !glob_is_pattern(S("foo{bar}")) &&
          !glob_is_pattern(S("foo{a,b")));
    CHECK(!glob_is_pattern(S("\\*.go")) && !glob_is_pattern(S("a\\?b")) &&
          !glob_is_pattern(S("\\[a]")) && !glob_is_pattern(S("\\{a,b}")));
    CHECK(glob_is_pattern(S("*.go")) && glob_is_pattern(S("file?.go")) &&
          glob_is_pattern(S("*.[ch]")) && glob_is_pattern(S("*.{go,mod}")) &&
          glob_is_pattern(S("src/{core,editor}/*.c")));

    // Path globs: base-name, root-anchored, sub-path, deep `**`, braces, smart-case, and hits.
    {
        i32 score = 99;
        bool hits[64];

        CHECK(glob_match_path(S("*.go"), S("main.go"), &score, NULL) && score == 0);
        CHECK(glob_match_path(S("*.go"), S("cmd/server/main.go"), &score, NULL) && score == 0);
        CHECK(!glob_match_path(S("*.go"), S("go.mod"), &score, NULL));
        CHECK(!glob_match_path(S("*.go"), S("cmd/server/main.gob"), &score, NULL));
        CHECK(!glob_match_path(S("*.go"), S("src/go/README.md"), &score, NULL));

        // Leading `/` anchors to the root of the path.
        CHECK(glob_match_path(S("/*.go"), S("main.go"), &score, NULL) && score == 0);
        CHECK(!glob_match_path(S("/*.go"), S("cmd/main.go"), &score, NULL));
        CHECK(glob_match_path(S("/http/*.go"), S("http/a.go"), &score, NULL) && score == 0);
        CHECK(!glob_match_path(S("/http/*.go"), S("pkg/http/a.go"), &score, NULL));

        // A slash elsewhere matches from the start (score 0) or after any `/` (score -1).
        CHECK(glob_match_path(S("http/*.go"), S("http/a.go"), &score, NULL) && score == 0);
        CHECK(glob_match_path(S("http/*.go"), S("pkg/http/a.go"), &score, NULL) && score == -1);
        CHECK(!glob_match_path(S("http/*.go"), S("pkg/http/v2/a.go"), &score, NULL));
        CHECK(glob_match_path(S("internal/**/*.go"), S("internal/a.go"), &score, NULL) &&
              score == 0);
        CHECK(glob_match_path(S("internal/**/*.go"), S("internal/http/v2/a.go"), &score, NULL) &&
              score == 0);
        CHECK(glob_match_path(S("internal/**/*.go"), S("pkg/internal/http/a.go"), &score, NULL) &&
              score == -1);

        // Brace alternations (including nested and comma-less literals).
        CHECK(glob_match_path(S("*.{go,mod}"), S("cmd/main.go"), &score, NULL));
        CHECK(glob_match_path(S("*.{go,mod}"), S("go.mod"), &score, NULL));
        CHECK(!glob_match_path(S("*.{go,mod}"), S("README.md"), &score, NULL));
        CHECK(glob_match_path(S("{cmd,pkg}/*.go"), S("cmd/a.go"), &score, NULL) && score == 0);
        CHECK(glob_match_path(S("{cmd,pkg}/*.go"), S("pkg/b.go"), &score, NULL) && score == 0);
        CHECK(!glob_match_path(S("{cmd,pkg}/*.go"), S("src/c.go"), &score, NULL));
        CHECK(glob_match_path(S("*.{a,{b,c}}"), S("x.c"), &score, NULL));
        CHECK(glob_match_path(S("*{one}.txt"), S("x{one}.txt"), &score, NULL));
        CHECK(!glob_match_path(S("*{one}.txt"), S("xone.txt"), &score, NULL));

        // Smart case: lowercase folds ASCII case; any uppercase requires exact case.
        CHECK(glob_match_path(S("*.go"), S("cmd/MAIN.GO"), &score, NULL));
        CHECK(glob_match_path(S("*.[ch]"), S("src/FOO.C"), &score, NULL));
        CHECK(!glob_match_path(S("*.GO"), S("cmd/main.go"), &score, NULL));
        CHECK(glob_match_path(S("*Make*"), S("CMakeLists.txt"), &score, NULL));
        CHECK(!glob_match_path(S("*Make*"), S("automake.sh"), &score, NULL));

        // Hits mark only non-`*` matched bytes and preserve existing true entries.
        memset(hits, 0, sizeof hits);
        hits[0] = true; // e.g. from an earlier fuzzy term
        CHECK(glob_match_path(S("*.go"), S("cmd/server/main.go"), NULL, hits));
        CHECK(hits[0] && !hits[1] && !hits[11] && !hits[14]);
        CHECK(hits[15] && hits[16] && hits[17]); // ".go"

        memset(hits, 0, sizeof hits);
        CHECK(glob_match_path(S("{src,cmd}/*.{h,go}"), S("cmd/main.go"), NULL, hits));
        CHECK(hits[0] && hits[1] && hits[2] && hits[3]);     // "cmd/"
        CHECK(!hits[4] && !hits[5] && !hits[6] && !hits[7]); // "main"
        CHECK(hits[8] && hits[9] && hits[10]);               // ".go"
    }
}
