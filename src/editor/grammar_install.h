// Grammar install: getting a language's grammar from its source to where
// the editor loads it from.
//
// Two steps, either or both:
//
//   fetch   the source, with git, at the exact commit the list of
//           languages gives (languages_file.h), into
//           <runtime>/grammars/sources/<name>@<commit>
//   build   it, with whatever compiler is found, into
//           <runtime>/grammars/<name>@<commit>.<dll|so>, which is then
//           copied to <runtime>/grammars/<name>.<dll|so>, the file the
//           editor loads; and put the queries of its repository in
//           <runtime>/queries/<name>/: each of them unless one is there, or
//           another runtime directory has that file (celix comes with
//           queries for the languages on its list, and those are the ones
//           written for the commit built)
//
// Where a grammar comes from is the list of languages' word for it:
//
//   source and rev   a git repository and a commit of it; `path` is where in
//                    it the grammar is
//   path alone       a directory on this machine, built where it is
//   neither          nvim-treesitter's list of grammars: its grammar and its
//                    queries for that language, both at the commit its list
//                    pins (`lists_source`, below)
//
// A commit of a grammar has its own source directory and its own built
// library, so that two commits of one grammar can be installed side by side,
// and going back to one that was built is a copy, not a build. An install
// made before that (sources/<name> and grammars/<name>.<dll|so> only) is
// still found and used: its source directory stands for the commit it is at,
// and the library the editor loads is the one it was. Installing another
// commit replaces that library, and leaves its source where it is.
//
// A grammar with a part in C++ (src/scanner.cc) is built with a C++
// compiler, found as the C one is. Without one, the install ends with a
// message that says so; the editor is none the worse.
//
// Both steps run other programs, so both need an event loop and neither
// holds up the editor: the work goes on in the background and a function is
// called when it has ended, well or badly.
//
// git and a compiler are looked for on PATH when they are needed, the C
// compiler as $CC if that is set, then cl (Windows), cc, gcc, clang, zig;
// the C++ one as $CXX, then cl (Windows), c++, g++, clang++, zig. A grammar
// is code the editor will run: only what the list of languages names, at the
// commit it names, is ever fetched.
#ifndef CELIX_EDITOR_GRAMMAR_INSTALL_H
#define CELIX_EDITOR_GRAMMAR_INSTALL_H

#include "base/base.h"
#include "core/last_line.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "platform/process.h"
#include "syntax/language.h"

enum {
    GRAMMAR_FETCH = 1,
    GRAMMAR_BUILD = 2
};

// Called once when an install has ended. `st` is CX_OK if everything
// asked for was done; `message` says what was done, or what went wrong, in
// words for the user, and is good until the next install starts.
typedef void (*GrammarDoneFn)(void *user, Language *language, Status st, const char *message);

// One install at a time. Zero it before first use.
// The repositories an install may fetch, in the order they are.
enum {
    GRAMMAR_REPO_LISTS,   // nvim-treesitter, for a language that names no source
    GRAMMAR_REPO_GRAMMAR, // the grammar
    GRAMMAR_REPO_QUERIES, // the queries, if kept apart from the grammar
    GRAMMAR_REPO_COUNT
};

typedef struct GrammarRepo {
    Str url;
    Str rev;
    Str dir; // where it is fetched to
    bool wanted;
    bool done; // fetched by this install
} GrammarRepo;

typedef struct GrammarInstall {
    // Where nvim-treesitter is fetched from and the commit of it, for a
    // language that names no source; empty for celix's own choice. Set after
    // zeroing, before the first install: for a mirror, and for tests that
    // may not reach the network.
    Str lists_source;
    Str lists_rev;
    Loop *loop;
    const Languages *languages; // for the runtime directories
    Language *language;
    GrammarDoneFn done;
    void *user;
    int what;  // GRAMMAR_* bits
    int phase; // how far it has got
    bool running;
    bool fetched; // something was fetched, not found already there
    Process *process;
    const char *doing; // the program now running, for saying what failed
    Arena arena;       // the paths of this install; reserved when first needed
    Str runtime;       // where things are installed to
    Str sources;       // where sources are kept
    Str source_dir;    // <sources>/<name>@<commit>, or what an earlier install left
    Str grammar_dir;   // source_dir, or the directory inside it that `path` names
    Str library;       // the file the editor loads
    Str built;         // the file to build: `library`, or the one of this commit
    Str queries_dir;   // where the queries are read from, if not by the grammar
    GrammarRepo repos[GRAMMAR_REPO_COUNT];
    int repo_at;       // the one being fetched
    bool local;        // the grammar is a directory on this machine
    bool generate;     // its repository holds no parser.c: it is made by tree-sitter generate
    Str git;           // the git program, found when a fetch is begun
    // The last line the program now running has printed, which is what
    // there is to show if it fails.
    LastLine last_line;
    char message[400];
} GrammarInstall;

// Starts installing `language`, one of `languages`, which must outlive the
// install, under the runtime directory `runtime` (which is created if need
// be). `sources`, if not empty, is where grammar
// sources are kept, in place of <runtime>/grammars/sources. `what` is
// GRAMMAR_FETCH, GRAMMAR_BUILD or both.
//
// Everything that can go wrong is told to `done`, which may be called
// before this returns (nothing to fetch from, no compiler). The status
// returned is other than CX_OK only if an install is already running
// (CX_ERR_BUSY) or memory ran out, and `done` is then not called.
MUST_CHECK Status grammar_install_start(GrammarInstall *g, Loop *loop,
                                        const Languages *languages, Language *language,
                                        Str runtime, Str sources, int what, GrammarDoneFn done,
                                        void *user);

// The C compiler a build would use, as a full path in `a` (where what was
// tried on the way is left too): the one $CC names, else the first found
// on PATH of cl (Windows, and only where its own command prompt has set
// it up), cc, gcc, clang, zig. False if there is none.
bool grammar_install_find_compiler(Arena *a, Str *out);

// The C++ compiler a grammar with a C++ part would be built with: the one
// $CXX names, else the first found on PATH of cl (Windows, as above), c++,
// g++, clang++, zig. False if there is none.
bool grammar_install_find_cxx_compiler(Arena *a, Str *out);

// Ends an install that is running; `done` is not called. Safe when none is.
void grammar_install_stop(GrammarInstall *g);
// Stops, and frees its memory. Safe on a zeroed GrammarInstall.
void grammar_install_destroy(GrammarInstall *g);

#endif
