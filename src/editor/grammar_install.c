#include "editor/grammar_install.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/nvim_parsers.h"
#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

// A query file larger than this is not copied.
#define QUERY_MAX_BYTES MB(4)
// A built grammar larger than this is not made the one the editor loads.
#define LIBRARY_MAX_BYTES MB(48)
// nvim-treesitter's list of grammars, larger than this, is not read.
#define LISTS_MAX_BYTES MB(4)
// Where nvim-treesitter is had from, and the commit of it the queries
// vendored under third_party/nvim-treesitter come from (third_party/README.md).
#define LISTS_SOURCE "https://github.com/nvim-treesitter/nvim-treesitter"
#define LISTS_REV "a7250f678e38943f12cd72c6d962ad564626c0aa"
// How much of a commit's name is in a file name.
#define REV_TAG_LEN 12

enum {
    PHASE_SYNC,    // each repository: is it there already?
    PHASE_FETCH,   // git fetch
    PHASE_CHECKOUT, // git checkout
    PHASE_COMPILE,
    PHASE_ACTIVATE, // the library built becomes the one loaded
    PHASE_QUERIES,
    PHASE_DONE
};

static void advance(GrammarInstall *g);

// --- Ending -----------------------------------------------------------------------

static void finish(GrammarInstall *g, Status st, const char *fmt, ...) PRINTF_LIKE(3, 4);

static void finish(GrammarInstall *g, Status st, const char *fmt, ...) {
    GrammarDoneFn done = g->done;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->message, sizeof g->message, fmt, ap);
    va_end(ap);
    g->running = false;
    g->process = NULL;
    if (done) done(g->user, g->language, st, g->message);
}

// --- Running programs -------------------------------------------------------------

// Keeps the last line of what the program prints.
static void on_output(void *user, Str bytes) {
    GrammarInstall *g = user;
    last_line_feed(&g->last_line, bytes);
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    GrammarInstall *g = user;
    g->process = NULL;
    if (killed || exit_code != 0) {
        const char *why = last_line_diagnostic(&g->last_line);
        finish(g, CX_ERR_IO, "%s: %s failed: %s", g->language->name, g->doing,
               why[0] ? why : "it did not say why");
        return;
    }
    advance(g);
}

// Runs a program in `cwd`; when it ends well, the install goes on from
// `next`. If it cannot be started the install ends.
static void run(GrammarInstall *g, const char *doing, const Str *args, isize count, Str cwd,
                 int next) {
    ProcessOptions options = {0};
    Err err = {0};
    Status st;

    g->doing = doing;
    g->last_line = (LastLine){0};
    g->phase = next;
    options.args = args;
    options.arg_count = count;
    options.cwd = cwd;
    options.on_stdout = on_output;
    options.on_stderr = on_output;
    options.on_exit = on_exit;
    options.user = g;
    st = process_spawn(g->loop, &g->arena, &options, &g->process, &err);
    if (st != CX_OK) {
        finish(g, st, "%s: %s", g->language->name, err.msg[0] ? err.msg : status_name(st));
    }
}

// --- Where things are -------------------------------------------------------------

// Makes a directory that may be there already.
static Status ensure_dir(GrammarInstall *g, Str path) {
    Status st = dir_create(&g->arena, path);
    return st == CX_ERR_EXISTS ? CX_OK : st;
}

// <dir>/<prefix>@<tag><suffix>, where the tag is the first REV_TAG_LEN
// characters of `rev` with any that a file name would mind turned into '_':
// the name of what belongs to one commit of a grammar.
static Status versioned_path(GrammarInstall *g, Str dir, Str prefix, Str rev, Str suffix,
                             Str *out) {
    u8 *tag = arena_push(&g->arena, REV_TAG_LEN, 1);
    isize i, len = rev.len < REV_TAG_LEN ? rev.len : REV_TAG_LEN;
    Str parts[4], name;
    *out = (Str){0};
    if (!tag) return CX_ERR_OOM;
    for (i = 0; i < len; i++) {
        u8 c = rev.ptr[i];
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                     c == '-' || c == '_' || c == '.';
        tag[i] = plain ? c : '_';
    }
    parts[0] = prefix;
    parts[1] = S("@");
    parts[2] = (Str){tag, len};
    parts[3] = suffix;
    TRY(str_join(&g->arena, parts, 4, S(""), &name));
    return path_join(&g->arena, dir, name, out);
}

// True if the directory `dir` holds the commit `rev`. A checkout of a
// commit by itself leaves that commit's name, and nothing else, in
// .git/HEAD.
static bool already_fetched(GrammarInstall *g, Str dir, Str rev) {
    ArenaMark mark = arena_mark(&g->arena);
    Str path, head;
    bool same = false;
    if (path_join(&g->arena, dir, S(".git/HEAD"), &path) == CX_OK &&
        file_exists(&g->arena, path) &&
        file_read_all(&g->arena, path, (isize)KB(4), &head, NULL) == CX_OK) {
        while (head.len > 0 && head.ptr[head.len - 1] <= ' ') head.len--;
        same = rev.len > 0 && str_eq(head, rev);
    }
    arena_rewind(mark);
    return same;
}

// Says that the grammar is the one at `url`, commit `rev`, in the directory
// `location` of it (empty for its top). It is kept in a directory and a
// library of its own, so that another commit of it does not replace this
// one; an earlier install's directory without a commit in its name is that
// commit's, if it is at it.
static Status set_grammar(GrammarInstall *g, Str url, Str rev, Str location) {
    Str name = str_from_cstr(g->language->name), legacy;
    GrammarRepo *repo = &g->repos[GRAMMAR_REPO_GRAMMAR];

    repo->url = url;
    repo->rev = rev;
    repo->wanted = true;
    TRY(path_join(&g->arena, g->sources, name, &legacy));
    TRY(versioned_path(g, g->sources, name, rev, S(""), &repo->dir));
    if (!dir_exists(&g->arena, repo->dir) && already_fetched(g, legacy, rev)) repo->dir = legacy;
    g->source_dir = repo->dir;
    g->grammar_dir = repo->dir;
    if (location.len > 0) TRY(path_join(&g->arena, repo->dir, location, &g->grammar_dir));
    g->built = g->library;
    if (rev.len > 0) {
        TRY(versioned_path(g, path_dir(g->library), name, rev, S(CX_DYLIB_SUFFIX), &g->built));
    }
    return CX_OK;
}

// --- Fetching ---------------------------------------------------------------------

// Reads nvim-treesitter's list of grammars, which has been fetched, for what
// it says of this language: where its grammar is, at what commit, and the
// queries that go with it. Returns false if the install ended here.
static bool resolve(GrammarInstall *g) {
    Str name = str_from_cstr(g->language->name), file = {0}, text = {0};
    const GrammarRepo *lists = &g->repos[GRAMMAR_REPO_LISTS];
    NvimParser parser;
    Err err = {0};
    Status st = path_join(&g->arena, lists->dir, S("lua/nvim-treesitter/parsers.lua"), &file);

    if (st == CX_OK) st = file_read_all(&g->arena, file, LISTS_MAX_BYTES, &text, &err);
    if (st == CX_ERR_NOT_FOUND && !(g->what & GRAMMAR_FETCH)) {
        finish(g, st, "%s: its source is not there to build: fetch it first", g->language->name);
        return false;
    }
    if (st != CX_OK) {
        finish(g, st, "%s: cannot read nvim-treesitter's list of grammars: %s", g->language->name,
               err.msg[0] ? err.msg : status_name(st));
        return false;
    }
    if (!nvim_parsers_find(text, name, &parser)) {
        finish(g, CX_ERR_NOT_FOUND,
               "%s: languages.toml gives no source for it, and nvim-treesitter has no grammar of "
               "that name",
               g->language->name);
        return false;
    }
    st = set_grammar(g, parser.url, parser.revision, parser.location);
    if (st == CX_OK && g->queries_dir.len == 0) {
        st = path_join(&g->arena, lists->dir, S("runtime/queries"), &file);
        if (st == CX_OK) st = path_join(&g->arena, file, name, &g->queries_dir);
    }
    if (st != CX_OK) {
        finish(g, st, "%s: out of memory", g->language->name);
        return false;
    }
    g->generate = parser.generate;
    return true;
}

// Brings each repository that is wanted to the commit wanted, with git, one
// after another, and reads nvim-treesitter's list when it is there. Returns
// false if the install ended here or a program was started and the rest
// follows it.
static bool sync(GrammarInstall *g) {
    Str args[3], git_dir;
    Status st;

    while (g->repo_at < GRAMMAR_REPO_COUNT) {
        GrammarRepo *repo = &g->repos[g->repo_at];
        if (repo->wanted && (g->what & GRAMMAR_FETCH) && !repo->done &&
            !already_fetched(g, repo->dir, repo->rev)) {
            if (repo->url.len == 0 || repo->rev.len == 0) {
                finish(g, CX_ERR_NOT_FOUND,
                       "%s: languages.toml does not say where its grammar comes from",
                       g->language->name);
                return false;
            }
            st = ensure_dir(g, repo->dir);
            if (st != CX_OK) {
                finish(g, st, "%s: cannot make a directory for its source: %s",
                       g->language->name, status_name(st));
                return false;
            }
            g->fetched = true;
            if (g->git.len == 0 &&
                os_find_program(&g->arena, S("git" CX_EXE_SUFFIX), &g->git) != CX_OK) {
                finish(g, CX_ERR_NOT_FOUND,
                       "%s: fetching a grammar needs git, which is not installed",
                       g->language->name);
                return false;
            }
            if (path_join(&g->arena, repo->dir, S(".git"), &git_dir) != CX_OK) {
                finish(g, CX_ERR_OOM, "%s: out of memory", g->language->name);
                return false;
            }
            if (dir_exists(&g->arena, git_dir)) {
                g->phase = PHASE_FETCH;
                return true;
            }
            args[0] = g->git;
            args[1] = S("init");
            args[2] = S("--quiet");
            run(g, "git init", args, 3, repo->dir, PHASE_FETCH);
            return false;
        }
        g->repo_at++;
        if (repo->wanted && g->repo_at - 1 == GRAMMAR_REPO_LISTS && !resolve(g)) return false;
    }
    g->phase = PHASE_COMPILE;
    return true;
}

static void fetch(GrammarInstall *g, bool checkout) {
    GrammarRepo *repo = &g->repos[g->repo_at];
    Str args[7];
    args[0] = g->git;
    if (checkout) {
        // Some grammars (such as Kotlin) have test paths past Windows's
        // 260-character limit; core.longpaths is ignored elsewhere.
        args[1] = S("-c");
        args[2] = S("core.longpaths=true");
        args[3] = S("checkout");
        args[4] = S("--quiet");
        args[5] = S("--force");
        args[6] = S("FETCH_HEAD");
        repo->done = true;
        run(g, "git checkout", args, 7, repo->dir, PHASE_SYNC);
        return;
    }
    // That one commit and nothing of its history.
    args[1] = S("fetch");
    args[2] = S("--quiet");
    args[3] = S("--depth=1");
    args[4] = repo->url;
    args[5] = repo->rev;
    run(g, "git fetch", args, 6, repo->dir, PHASE_CHECKOUT);
}

// --- Building ---------------------------------------------------------------------

typedef enum CompilerKind {
    COMPILER_CC,  // gcc, clang and whatever else takes their arguments
    COMPILER_ZIG, // "zig cc", which does
    COMPILER_CL   // Microsoft's
} CompilerKind;

static CompilerKind compiler_kind(Str program) {
    Str base = path_base(program);
    // Without ".exe", and whatever the case: "CL.EXE" is cl.
    if (base.len > 4 && base.ptr[base.len - 4] == '.') base.len -= 4;
    if (str_eq_ascii_case(base, S("cl"))) return COMPILER_CL;
    if (str_eq_ascii_case(base, S("zig"))) return COMPILER_ZIG;
    return COMPILER_CC;
}

// The compiler to use: the one the environment variable `env` names if it
// is set, else the first found of `candidates`.
static bool find_compiler(Arena *a, Str env, const Str *candidates, usize count, Str *out) {
    Str named;
    usize i;
    *out = (Str){0};
    if (os_env_get(a, env, &named) == CX_OK) {
        // A path as it stands; a bare name is looked for like the others.
        if (file_exists(a, named)) {
            *out = named;
            return true;
        }
        if (os_find_program(a, named, out) == CX_OK) return true;
        if (str_concat(a, named, S(CX_EXE_SUFFIX), &named) == CX_OK &&
            os_find_program(a, named, out) == CX_OK) {
            return true;
        }
    }
    for (i = 0; i < count; i++) {
        // Microsoft's compiler can be on PATH and still be unable to
        // link: it finds its libraries through LIB, which only its own
        // command prompt sets. Without that, it is passed over.
        if (compiler_kind(candidates[i]) == COMPILER_CL &&
            os_env_get(a, S("LIB"), &named) != CX_OK) {
            continue;
        }
        if (os_find_program(a, candidates[i], out) == CX_OK) return true;
    }
    return false;
}

bool grammar_install_find_compiler(Arena *a, Str *out) {
    static const Str CANDIDATES[] = {
#if CX_BACKSLASH_IS_SEP
        S_INIT("cl" CX_EXE_SUFFIX),
#endif
        S_INIT("cc" CX_EXE_SUFFIX),  S_INIT("gcc" CX_EXE_SUFFIX),
        S_INIT("clang" CX_EXE_SUFFIX), S_INIT("zig" CX_EXE_SUFFIX),
    };
    return find_compiler(a, S("CC"), CANDIDATES, ARRAY_COUNT(CANDIDATES), out);
}

bool grammar_install_find_cxx_compiler(Arena *a, Str *out) {
    static const Str CANDIDATES[] = {
#if CX_BACKSLASH_IS_SEP
        S_INIT("cl" CX_EXE_SUFFIX),
#endif
        S_INIT("c++" CX_EXE_SUFFIX),   S_INIT("g++" CX_EXE_SUFFIX),
        S_INIT("clang++" CX_EXE_SUFFIX), S_INIT("zig" CX_EXE_SUFFIX),
    };
    return find_compiler(a, S("CXX"), CANDIDATES, ARRAY_COUNT(CANDIDATES), out);
}

// Builds the grammar into `built`, or finds that it is built already, or
// that it cannot be. Returns true if the install is to go on with the next
// phase; false if it ended, or the compiler was started and the rest
// follows it.
static bool compile(GrammarInstall *g) {
    const Language *language = g->language;
    Str parser = {0}, scanner = {0}, scanner_cc = {0}, compiler, out_arg = {0}, args[20];
    CompilerKind kind;
    bool has_scanner, has_cxx;
    isize n = 0;
    Status st;

    if (!(g->what & GRAMMAR_BUILD)) {
        g->phase = PHASE_DONE;
        return true;
    }
    // A commit built before is not built again.
    g->phase = PHASE_ACTIVATE;
    if (!str_eq(g->built, g->library) && file_exists(&g->arena, g->built)) return true;

    st = path_join(&g->arena, g->grammar_dir, S("src/parser.c"), &parser);
    if (st == CX_OK) st = path_join(&g->arena, g->grammar_dir, S("src/scanner.c"), &scanner);
    if (st == CX_OK) st = path_join(&g->arena, g->grammar_dir, S("src/scanner.cc"), &scanner_cc);
    if (st != CX_OK) {
        finish(g, st, "%s: cannot get ready to build: %s", language->name, status_name(st));
        return false;
    }
    if (!file_exists(&g->arena, parser)) {
        if (g->generate) {
            finish(g, CX_ERR_UNSUPPORTED,
                   "%s: its repository holds no parser.c: it is made with tree-sitter generate, "
                   "which celix does not run",
                   language->name);
        } else {
            finish(g, CX_ERR_NOT_FOUND, "%s: its source is not there to build: fetch it first",
                   language->name);
        }
        return false;
    }
    has_cxx = file_exists(&g->arena, scanner_cc);
    has_scanner = file_exists(&g->arena, scanner);
    if (has_cxx ? !grammar_install_find_cxx_compiler(&g->arena, &compiler)
                : !grammar_install_find_compiler(&g->arena, &compiler)) {
        if (has_cxx) {
            finish(g, CX_ERR_NOT_FOUND,
                   "%s: part of this grammar is C++, and no C++ compiler was found "
                   "(c++, g++, clang++, zig, or one named in CXX): celix --health says more",
                   language->name);
        } else {
            finish(g, CX_ERR_NOT_FOUND,
                   "%s: building a grammar needs a C compiler, and none was found "
                   "(cc, gcc, clang, zig, or one named in CC): celix --health says more",
                   language->name);
        }
        return false;
    }

    // Run in the grammar's directory, so that the files are named the
    // same way whatever the compiler makes of path separators.
    args[n++] = compiler;
    kind = compiler_kind(compiler);
    if (kind == COMPILER_CL) {
        st = str_concat(&g->arena, S("/Fe:"), g->built, &out_arg);
        args[n++] = S("/nologo");
        args[n++] = S("/LD"); // a library to be loaded
        args[n++] = S("/O2");
        // MSVC defaults to legacy C; grammars such as Kotlin use C11 (_Static_assert).
        args[n++] = S("/std:c11");
        args[n++] = S("/utf-8");
        if (has_cxx) args[n++] = S("/EHsc");
        args[n++] = S("/Isrc");
        args[n++] = has_cxx ? S("/Tcsrc/parser.c") : S("src/parser.c");
        if (has_scanner) args[n++] = has_cxx ? S("/Tcsrc/scanner.c") : S("src/scanner.c");
        if (has_cxx) args[n++] = S("/Tpsrc/scanner.cc");
        args[n++] = out_arg;
        // Nothing links against a grammar: no import library beside it.
        args[n++] = S("/link");
        args[n++] = S("/NOIMPLIB");
        args[n++] = S("/NOEXP");
    } else {
        // "zig cc" takes what any cc takes.
        if (kind == COMPILER_ZIG) args[n++] = has_cxx ? S("c++") : S("cc");
        args[n++] = S("-shared");
        if (!CX_BACKSLASH_IS_SEP) args[n++] = S("-fPIC");
        args[n++] = S("-O2");
        args[n++] = S("-Isrc");
        if (has_cxx) {
            args[n++] = S("-x");
            args[n++] = S("c");
        }
        args[n++] = S("src/parser.c");
        if (has_scanner) args[n++] = S("src/scanner.c");
        if (has_cxx) {
            args[n++] = S("-x");
            args[n++] = S("c++");
            args[n++] = S("src/scanner.cc");
        }
        args[n++] = S("-o");
        args[n++] = g->built;
    }
    if (st != CX_OK) {
        finish(g, st, "%s: out of memory", language->name);
        return false;
    }
    run(g, has_cxx ? "the C++ compiler" : "the compiler", args, n, g->grammar_dir, PHASE_ACTIVATE);
    return false;
}

// Makes the library built the one the editor loads, if it is not that
// already: a copy put in place in one step, so that an editor with the
// earlier one loaded, or about to load it, never sees part of a file.
// Returns false if the install ended here.
static bool activate(GrammarInstall *g) {
    ArenaMark mark;
    Str bytes, temp = {0};
    File file = {0};
    Err err = {0};
    Status st;

    g->phase = PHASE_QUERIES;
    if (str_eq(g->built, g->library)) return true;
    mark = arena_mark(&g->arena);
    st = file_read_all(&g->arena, g->built, LIBRARY_MAX_BYTES, &bytes, &err);
    if (st == CX_OK) st = str_concat(&g->arena, g->library, S(".new"), &temp);
    if (st == CX_OK) st = file_open(&g->arena, temp, FILE_CREATE, &file, &err);
    if (st == CX_OK) {
        st = file_write(&file, bytes);
        file_close(&file);
        if (st == CX_OK) st = file_replace(&g->arena, temp, g->library, &err);
        if (st != CX_OK) {
            Status ignored = file_remove(&g->arena, temp); // what is left of a failed copy
            (void)ignored;
        }
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        finish(g, st, "%s: built, but it could not be put where the editor loads it from: %s",
               g->language->name, err.msg[0] ? err.msg : status_name(st));
        return false;
    }
    return true;
}

// Writes a query file of the language into `dir`, with a copy of what was
// written beside it (`name`.installed). A file that is there is replaced
// only if it is still exactly that copy: one the user has put in place or
// changed is theirs, and so is one that no earlier install left a copy of.
//
// Nothing is written if another runtime directory has the file: that one
// would be hidden by this. One that an earlier install wrote here, and
// that is still as it was written, is taken away for the same reason.
static Status put_query(GrammarInstall *g, Str dir, Str name, Str text, Err *err) {
    ArenaMark mark = arena_mark(&g->arena);
    Str to, copy = {0}, copy_name = {0}, have = {0}, kept = {0};
    bool elsewhere = false;
    Status st;
    isize d;
    int i;

    st = path_join(&g->arena, dir, name, &to);
    if (st == CX_OK) st = str_concat(&g->arena, name, S(".installed"), &copy_name);
    if (st == CX_OK) st = path_join(&g->arena, dir, copy_name, &copy);
    for (d = 0; st == CX_OK && d < g->languages->runtime_dir_count && !elsewhere; d++) {
        Str other;
        st = path_join(&g->arena, g->languages->runtime_dirs[d], S("queries"), &other);
        if (st == CX_OK) st = path_join(&g->arena, other, str_from_cstr(g->language->name), &other);
        if (st == CX_OK) st = path_join(&g->arena, other, name, &other);
        elsewhere = st == CX_OK && file_exists(&g->arena, other) &&
                    !file_same(&g->arena, other, to);
    }
    if (st != CX_OK) goto done;
    if (file_exists(&g->arena, to)) {
        if (!file_exists(&g->arena, copy)) goto done;
        st = file_read_all(&g->arena, to, QUERY_MAX_BYTES, &have, err);
        if (st == CX_OK) st = file_read_all(&g->arena, copy, QUERY_MAX_BYTES, &kept, err);
        if (st != CX_OK || !str_eq(have, kept)) goto done;
        if (elsewhere) {
            st = file_remove(&g->arena, to);
            if (st == CX_OK) st = file_remove(&g->arena, copy);
            if (st != CX_OK) {
                st = ERR(err, st, "cannot take away '%.*s': %s", (int)to.len, (const char *)to.ptr,
                         status_name(st));
            }
            goto done;
        }
        if (str_eq(have, text)) goto done;
    } else if (elsewhere) {
        goto done;
    }
    for (i = 0; i < 2 && st == CX_OK; i++) {
        File file = {0};
        st = file_open(&g->arena, i == 0 ? to : copy, FILE_CREATE, &file, err);
        if (st == CX_OK) {
            st = file_write(&file, text);
            file_close(&file);
        }
    }
done:
    arena_rewind(mark);
    return st;
}

// Puts the query files of the language where the editor looks: every
// "*.scm" in the directory the queries are read from, which is the one
// `queries = ...` or nvim-treesitter gave, else a queries directory beside
// the grammar or, for a repository of several grammars, at its top. The
// "highlights-*.scm" files (a grammar's JSX or parameter queries) are added
// to the end of highlights.scm, in the order of their names, since that is
// the one the editor reads. See put_query for what is replaced, and what is
// not written.
static void copy_queries(GrammarInstall *g) {
    const Language *language = g->language;
    Str name = {(const u8 *)language->name, (isize)strlen(language->name)};
    Str from = g->queries_dir, queries = {0}, dir = {0}, highlights = {0};
    DirList list = {0};
    Err err = {0};
    Status st;
    isize i, j, wanted = 0;
    int pass;

    g->phase = PHASE_DONE;
    st = path_join(&g->arena, g->runtime, S("queries"), &queries);
    if (st == CX_OK) st = path_join(&g->arena, queries, name, &dir);
    if (st == CX_OK && (from.len == 0 || !dir_exists(&g->arena, from))) {
        st = path_join(&g->arena, g->grammar_dir, S("queries"), &from);
    }
    if (st == CX_OK && !dir_exists(&g->arena, from)) {
        st = path_join(&g->arena, g->source_dir, S("queries"), &from);
    }
    if (st == CX_OK && dir_exists(&g->arena, from)) st = dir_read(&g->arena, from, &list, &err);
    for (i = 0; st == CX_OK && i < list.len; i++) {
        wanted += !list.items[i].is_dir && str_eq(path_extension(list.items[i].name), S("scm"));
    }
    if (st == CX_OK && wanted > 0) {
        st = ensure_dir(g, queries);
        if (st == CX_OK) st = ensure_dir(g, dir);
    }
    for (i = 1; st == CX_OK && i < list.len; i++) {
        DirEntry entry = list.items[i];
        for (j = i; j > 0 && str_compare(list.items[j - 1].name, entry.name) > 0; j--) {
            list.items[j] = list.items[j - 1];
        }
        list.items[j] = entry;
    }
    for (pass = 0; st == CX_OK && wanted > 0 && pass < 2; pass++) {
        for (i = 0; st == CX_OK && i < list.len; i++) {
            Str entry = list.items[i].name, path = {0}, text = {0};
            bool extra = str_starts_with(entry, S("highlights-"));
            if (list.items[i].is_dir || !str_eq(path_extension(entry), S("scm"))) continue;
            if (extra != (pass == 1)) continue;
            st = path_join(&g->arena, from, entry, &path);
            if (st == CX_OK) st = file_read_all(&g->arena, path, QUERY_MAX_BYTES, &text, &err);
            if (st != CX_OK) break;
            if (extra && highlights.len > 0) {
                Str parts[3] = {highlights, S("\n"), text};
                st = str_join(&g->arena, parts, 3, S(""), &highlights);
            } else if (extra || str_eq(entry, S("highlights.scm"))) {
                highlights = text;
            } else {
                st = put_query(g, dir, entry, text, &err);
            }
        }
    }
    if (st == CX_OK && highlights.len > 0) {
        st = put_query(g, dir, S("highlights.scm"), highlights, &err);
    }
    if (st != CX_OK) {
        finish(g, st, "%s: built, but its queries could not be put in place: %s", language->name,
               err.msg[0] ? err.msg : status_name(st));
        return;
    }
    advance(g);
}

// --- The steps in order -----------------------------------------------------------

static void advance(GrammarInstall *g) {
    for (;;) {
        switch (g->phase) {
        case PHASE_SYNC:
            if (!sync(g)) return;
            break;
        case PHASE_FETCH: fetch(g, false); return;
        case PHASE_CHECKOUT: fetch(g, true); return;
        case PHASE_COMPILE:
            if (!compile(g)) return;
            break;
        case PHASE_ACTIVATE:
            if (!activate(g)) return;
            break;
        case PHASE_QUERIES: copy_queries(g); return;
        default:
            if ((g->what & GRAMMAR_BUILD) != 0) {
                finish(g, CX_OK, "%s: %s", g->language->name,
                       (g->what & GRAMMAR_FETCH) && g->fetched ? "fetched and built" : "built");
            } else {
                finish(g, CX_OK, "%s: %s", g->language->name,
                       g->local ? "it is built where it is: nothing to fetch"
                       : g->fetched ? "fetched"
                                    : "already fetched");
            }
            return;
        }
    }
}

Status grammar_install_start(GrammarInstall *g, Loop *loop, const Languages *languages,
                             Language *language, Str runtime, Str sources, int what,
                             GrammarDoneFn done, void *user) {
    Str name = {(const u8 *)language->name, (isize)strlen(language->name)};
    Str grammars, file, legacy;
    Status st;

    if (g->running) return CX_ERR_BUSY;
    if (!g->arena.base) TRY(arena_init(&g->arena, MB(64)));
    arena_reset(&g->arena);
    memset(g->repos, 0, sizeof g->repos);
    g->loop = loop;
    g->languages = languages;
    g->language = language;
    g->done = done;
    g->user = user;
    g->what = what;
    g->phase = PHASE_SYNC;
    g->fetched = false;
    g->local = false;
    g->generate = false;
    g->repo_at = 0;
    g->git = (Str){0};
    g->queries_dir = (Str){0};
    g->process = NULL;
    g->message[0] = 0;

    // Full paths: the programs run in other directories than this one.
    TRY(os_full_path(&g->arena, runtime, &g->runtime));
    TRY(path_join(&g->arena, g->runtime, S("grammars"), &grammars));
    if (sources.len == 0) {
        TRY(path_join(&g->arena, grammars, S("sources"), &g->sources));
    } else {
        TRY(os_full_path(&g->arena, sources, &g->sources));
    }
    TRY(str_concat(&g->arena, name, S(CX_DYLIB_SUFFIX), &file));
    TRY(path_join(&g->arena, grammars, file, &g->library));
    g->built = g->library;

    // The queries, if they are kept apart from the grammar.
    if (language->queries_source[0]) {
        Str prefix, qpath = str_from_cstr(language->queries_path);
        GrammarRepo *repo = &g->repos[GRAMMAR_REPO_QUERIES];
        TRY(str_concat(&g->arena, name, S(".queries"), &prefix));
        repo->url = str_from_cstr(language->queries_source);
        repo->rev = str_from_cstr(language->queries_rev);
        repo->wanted = true;
        TRY(versioned_path(g, g->sources, prefix, repo->rev, S(""), &repo->dir));
        TRY(path_join(&g->arena, repo->dir, qpath.len > 0 ? qpath : S("queries"),
                      &g->queries_dir));
    }

    // The grammar: from the repository the list names; or a directory of
    // this machine; or an earlier install's source; or, for a language with
    // none of those, from nvim-treesitter's list.
    TRY(path_join(&g->arena, g->sources, name, &legacy));
    if (language->source[0]) {
        TRY(set_grammar(g, str_from_cstr(language->source), str_from_cstr(language->rev),
                        str_from_cstr(language->path)));
    } else if (language->path[0]) {
        Str local = str_from_cstr(language->path);
        if (!path_is_absolute(local)) {
            finish(g, CX_ERR_INVALID_ARG,
                   "%s: languages.toml gives a path with no source, which must be a full path",
                   language->name);
            return CX_OK;
        }
        g->local = true;
        g->source_dir = local;
        g->grammar_dir = local;
    } else if (dir_exists(&g->arena, legacy)) {
        g->source_dir = legacy;
        g->grammar_dir = legacy;
    } else {
        GrammarRepo *lists = &g->repos[GRAMMAR_REPO_LISTS];
        lists->url = g->lists_source.len > 0 ? g->lists_source : S(LISTS_SOURCE);
        lists->rev = g->lists_rev.len > 0 ? g->lists_rev : S(LISTS_REV);
        lists->wanted = true;
        TRY(versioned_path(g, g->sources, S("nvim-treesitter"), lists->rev, S(""), &lists->dir));
    }

    // The directories everything goes under. Their parents are the
    // caller's to have made, but for the two levels that are ours.
    g->running = true;
    st = ensure_dir(g, g->runtime);
    if (st == CX_OK) st = ensure_dir(g, grammars);
    if (st == CX_OK && (what & GRAMMAR_FETCH)) st = ensure_dir(g, g->sources);
    if (st != CX_OK) {
        finish(g, st, "%s: cannot make the directory to install into: %s", language->name,
               status_name(st));
        return CX_OK;
    }
    advance(g);
    return CX_OK;
}

void grammar_install_stop(GrammarInstall *g) {
    if (g->process) process_abandon(g->process);
    g->process = NULL;
    g->running = false;
}

void grammar_install_destroy(GrammarInstall *g) {
    grammar_install_stop(g);
    if (g->arena.base) arena_destroy(&g->arena);
    *g = (GrammarInstall){0};
}
