#include "editor/grammar_install.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

// A query file larger than this is not copied.
#define QUERY_MAX_BYTES MB(4)

enum {
    PHASE_PREPARE,  // directories; is the source there already?
    PHASE_FETCH,    // git fetch
    PHASE_CHECKOUT, // git checkout
    PHASE_COMPILE,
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
        const char *why = last_line_text(&g->last_line);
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

// --- Fetching ---------------------------------------------------------------------

// Makes a directory that may be there already.
static Status ensure_dir(GrammarInstall *g, Str path) {
    Status st = dir_create(&g->arena, path);
    return st == CX_ERR_EXISTS ? CX_OK : st;
}

// True if the source directory already holds the commit wanted. A
// checkout of a commit by itself leaves that commit's name, and nothing
// else, in .git/HEAD.
static bool already_fetched(GrammarInstall *g) {
    ArenaMark mark = arena_mark(&g->arena);
    Str path, head, rev = {(const u8 *)g->language->rev, (isize)strlen(g->language->rev)};
    bool same = false;
    if (path_join(&g->arena, g->source_dir, S(".git/HEAD"), &path) == CX_OK &&
        file_exists(&g->arena, path) &&
        file_read_all(&g->arena, path, (isize)KB(4), &head, NULL) == CX_OK) {
        while (head.len > 0 && head.ptr[head.len - 1] <= ' ') head.len--;
        same = rev.len > 0 && str_eq(head, rev);
    }
    arena_rewind(mark);
    return same;
}

// The first of the steps that fetch. Returns false if the install ended
// here (it failed, or a program was started and the rest follows it).
static bool prepare(GrammarInstall *g) {
    const Language *language = g->language;
    Str git_dir, args[3];
    Status st;

    if (!(g->what & GRAMMAR_FETCH)) {
        g->phase = PHASE_COMPILE;
        return true;
    }
    if (!language->source[0] || !language->rev[0]) {
        finish(g, CX_ERR_NOT_FOUND, "%s: languages.toml does not say where its grammar comes from",
               language->name);
        return false;
    }
    st = ensure_dir(g, g->source_dir);
    if (st != CX_OK) {
        finish(g, st, "%s: cannot make a directory for its source: %s", language->name,
               status_name(st));
        return false;
    }
    if (already_fetched(g)) {
        g->phase = PHASE_COMPILE;
        return true;
    }
    g->fetched = true;
    if (os_find_program(&g->arena, S("git" CX_EXE_SUFFIX), &g->git) != CX_OK) {
        finish(g, CX_ERR_NOT_FOUND, "%s: fetching a grammar needs git, which is not installed",
               language->name);
        return false;
    }
    if (path_join(&g->arena, g->source_dir, S(".git"), &git_dir) != CX_OK) {
        finish(g, CX_ERR_OOM, "%s: out of memory", language->name);
        return false;
    }
    if (dir_exists(&g->arena, git_dir)) {
        g->phase = PHASE_FETCH;
        return true;
    }
    args[0] = g->git;
    args[1] = S("init");
    args[2] = S("--quiet");
    run(g, "git init", args, 3, g->source_dir, PHASE_FETCH);
    return false;
}

static void fetch(GrammarInstall *g, bool checkout) {
    Str args[6];
    args[0] = g->git;
    if (checkout) {
        args[1] = S("checkout");
        args[2] = S("--quiet");
        args[3] = S("--force");
        args[4] = S("FETCH_HEAD");
        run(g, "git checkout", args, 5, g->source_dir, PHASE_COMPILE);
        return;
    }
    // That one commit and nothing of its history.
    args[1] = S("fetch");
    args[2] = S("--quiet");
    args[3] = S("--depth=1");
    args[4] = str_from_cstr(g->language->source);
    args[5] = str_from_cstr(g->language->rev);
    run(g, "git fetch", args, 6, g->source_dir, PHASE_CHECKOUT);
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

// The compiler to use: $CC if it is set, else the first found of those
// the system usually has.
bool grammar_install_find_compiler(Arena *a, Str *out) {
    static const Str CANDIDATES[] = {
#if CX_BACKSLASH_IS_SEP
        S_INIT("cl" CX_EXE_SUFFIX),
#endif
        S_INIT("cc" CX_EXE_SUFFIX),  S_INIT("gcc" CX_EXE_SUFFIX),
        S_INIT("clang" CX_EXE_SUFFIX), S_INIT("zig" CX_EXE_SUFFIX),
    };
    Str named;
    usize i;
    *out = (Str){0};
    if (os_env_get(a, S("CC"), &named) == CX_OK) {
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
    for (i = 0; i < ARRAY_COUNT(CANDIDATES); i++) {
        // Microsoft's compiler can be on PATH and still be unable to
        // link: it finds its libraries through LIB, which only its own
        // command prompt sets. Without that, it is passed over.
        if (compiler_kind(CANDIDATES[i]) == COMPILER_CL &&
            os_env_get(a, S("LIB"), &named) != CX_OK) {
            continue;
        }
        if (os_find_program(a, CANDIDATES[i], out) == CX_OK) return true;
    }
    return false;
}

static void compile(GrammarInstall *g) {
    const Language *language = g->language;
    Str parser = {0}, scanner = {0}, scanner_cc = {0}, compiler, out_arg = {0}, args[16];
    Str grammars = {0};
    CompilerKind kind;
    bool has_scanner;
    isize n = 0;
    Status st;

    if (!(g->what & GRAMMAR_BUILD)) {
        g->phase = PHASE_DONE;
        advance(g);
        return;
    }
    st = path_join(&g->arena, g->grammar_dir, S("src/parser.c"), &parser);
    if (st == CX_OK) st = path_join(&g->arena, g->grammar_dir, S("src/scanner.c"), &scanner);
    if (st == CX_OK) st = path_join(&g->arena, g->grammar_dir, S("src/scanner.cc"), &scanner_cc);
    if (st == CX_OK) st = path_join(&g->arena, g->runtime, S("grammars"), &grammars);
    if (st == CX_OK) st = ensure_dir(g, grammars);
    if (st != CX_OK) {
        finish(g, st, "%s: cannot get ready to build: %s", language->name, status_name(st));
        return;
    }
    if (!file_exists(&g->arena, parser)) {
        finish(g, CX_ERR_NOT_FOUND, "%s: its source is not there to build: fetch it first",
               language->name);
        return;
    }
    if (file_exists(&g->arena, scanner_cc)) {
        finish(g, CX_ERR_UNSUPPORTED, "%s: part of this grammar is C++, which celix does not build",
               language->name);
        return;
    }
    if (!grammar_install_find_compiler(&g->arena, &compiler)) {
        finish(g, CX_ERR_NOT_FOUND,
               "%s: building a grammar needs a C compiler, and none was found "
               "(cc, gcc, clang, zig, or one named in CC): see docs/INSTALL.md",
               language->name);
        return;
    }
    has_scanner = file_exists(&g->arena, scanner);

    // Run in the grammar's directory, so that the files are named the
    // same way whatever the compiler makes of path separators.
    args[n++] = compiler;
    kind = compiler_kind(compiler);
    if (kind == COMPILER_CL) {
        st = str_concat(&g->arena, S("/Fe:"), g->library, &out_arg);
        args[n++] = S("/nologo");
        args[n++] = S("/LD"); // a library to be loaded
        args[n++] = S("/O2");
        args[n++] = S("/utf-8");
        args[n++] = S("/Isrc");
        args[n++] = S("src/parser.c");
        if (has_scanner) args[n++] = S("src/scanner.c");
        args[n++] = out_arg;
        // Nothing links against a grammar: no import library beside it.
        args[n++] = S("/link");
        args[n++] = S("/NOIMPLIB");
        args[n++] = S("/NOEXP");
    } else {
        // "zig cc" takes what any cc takes.
        if (kind == COMPILER_ZIG) args[n++] = S("cc");
        args[n++] = S("-shared");
        if (!CX_BACKSLASH_IS_SEP) args[n++] = S("-fPIC");
        args[n++] = S("-O2");
        args[n++] = S("-Isrc");
        args[n++] = S("src/parser.c");
        if (has_scanner) args[n++] = S("src/scanner.c");
        args[n++] = S("-o");
        args[n++] = g->library;
    }
    if (st != CX_OK) {
        finish(g, st, "%s: out of memory", language->name);
        return;
    }
    run(g, "the compiler", args, n, g->grammar_dir, PHASE_QUERIES);
}

// Writes a query file of the language into `dir`, with a copy of what was
// written beside it (`name`.installed). A file that is there is replaced
// only if it is still exactly that copy: one the user has put in place or
// changed is theirs, and so is one that no earlier install left a copy of.
static Status put_query(GrammarInstall *g, Str dir, Str name, Str text, Err *err) {
    ArenaMark mark = arena_mark(&g->arena);
    Str to, copy = {0}, copy_name = {0}, have = {0}, kept = {0};
    Status st;
    int i;

    st = path_join(&g->arena, dir, name, &to);
    if (st == CX_OK) st = str_concat(&g->arena, name, S(".installed"), &copy_name);
    if (st == CX_OK) st = path_join(&g->arena, dir, copy_name, &copy);
    if (st != CX_OK) goto done;
    if (file_exists(&g->arena, to)) {
        if (!file_exists(&g->arena, copy)) goto done;
        st = file_read_all(&g->arena, to, QUERY_MAX_BYTES, &have, err);
        if (st == CX_OK) st = file_read_all(&g->arena, copy, QUERY_MAX_BYTES, &kept, err);
        if (st != CX_OK || !str_eq(have, kept) || str_eq(have, text)) goto done;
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

// Puts the query files of the grammar's repository where the editor looks:
// every "*.scm" in its queries directory, which is beside the grammar or,
// for a repository of several grammars, at its top. The "highlights-*.scm"
// files (a grammar's JSX or parameter queries) are added to the end of
// highlights.scm, in the order of their names, since that is the one the
// editor reads. See put_query for what is replaced.
static void copy_queries(GrammarInstall *g) {
    const Language *language = g->language;
    Str name = {(const u8 *)language->name, (isize)strlen(language->name)};
    Str from = {0}, queries = {0}, dir = {0}, highlights = {0};
    DirList list = {0};
    Err err = {0};
    Status st;
    isize i, j, wanted = 0;
    int pass;

    g->phase = PHASE_DONE;
    st = path_join(&g->arena, g->runtime, S("queries"), &queries);
    if (st == CX_OK) st = path_join(&g->arena, queries, name, &dir);
    if (st == CX_OK) st = path_join(&g->arena, g->grammar_dir, S("queries"), &from);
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
            if (extra && highlights.len == 0) {
                highlights = text;
            } else if (extra) {
                Str parts[3] = {highlights, S("\n"), text};
                st = str_join(&g->arena, parts, 3, S(""), &highlights);
            } else if (str_eq(entry, S("highlights.scm"))) {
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
        case PHASE_PREPARE:
            if (!prepare(g)) return;
            break;
        case PHASE_FETCH: fetch(g, false); return;
        case PHASE_CHECKOUT: fetch(g, true); return;
        case PHASE_COMPILE: compile(g); return;
        case PHASE_QUERIES: copy_queries(g); return;
        default:
            if ((g->what & GRAMMAR_BUILD) != 0) {
                finish(g, CX_OK, "%s: %s", g->language->name,
                       (g->what & GRAMMAR_FETCH) && g->fetched ? "fetched and built" : "built");
            } else {
                finish(g, CX_OK, "%s: %s", g->language->name,
                       g->fetched ? "fetched" : "already fetched");
            }
            return;
        }
    }
}

Status grammar_install_start(GrammarInstall *g, Loop *loop, Language *language, Str runtime,
                             Str sources, int what, GrammarDoneFn done, void *user) {
    Str name = {(const u8 *)language->name, (isize)strlen(language->name)};
    Str grammars, file;
    Status st;

    if (g->running) return CX_ERR_BUSY;
    if (!g->arena.base) TRY(arena_init(&g->arena, MB(64)));
    arena_reset(&g->arena);
    g->loop = loop;
    g->language = language;
    g->done = done;
    g->user = user;
    g->what = what;
    g->phase = PHASE_PREPARE;
    g->fetched = false;
    g->process = NULL;
    g->message[0] = 0;

    // Full paths: the programs run in other directories than this one.
    TRY(os_full_path(&g->arena, runtime, &g->runtime));
    TRY(path_join(&g->arena, g->runtime, S("grammars"), &grammars));
    if (sources.len == 0) {
        TRY(path_join(&g->arena, grammars, S("sources"), &sources));
    } else {
        TRY(os_full_path(&g->arena, sources, &sources));
    }
    TRY(path_join(&g->arena, sources, name, &g->source_dir));
    g->grammar_dir = g->source_dir;
    if (language->path[0]) {
        Str inside = {(const u8 *)language->path, (isize)strlen(language->path)};
        TRY(path_join(&g->arena, g->source_dir, inside, &g->grammar_dir));
    }
    TRY(str_concat(&g->arena, name, S(CX_DYLIB_SUFFIX), &file));
    TRY(path_join(&g->arena, grammars, file, &g->library));

    // The directories everything goes under. Their parents are the
    // caller's to have made, but for the two levels that are ours.
    g->running = true;
    st = ensure_dir(g, g->runtime);
    if (st == CX_OK) st = ensure_dir(g, grammars);
    if (st == CX_OK && (what & GRAMMAR_FETCH)) st = ensure_dir(g, sources);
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
