// Grammar install: getting a language's grammar from its source to where
// the editor loads it from.
//
// Two steps, either or both:
//
//   fetch   the source, with git, at the exact commit the list of
//           languages gives (languages_file.h), into
//           <runtime>/grammars/sources/<name>
//   build   it, with whatever C compiler is found, into
//           <runtime>/grammars/<name>.<dll|so>, and put its highlight
//           query in <runtime>/queries/<name>/ unless one is there
//
// Both run other programs, so both need an event loop and neither holds up
// the editor: the work goes on in the background and a function is called
// when it has ended, well or badly.
//
// git and a C compiler are looked for on PATH when they are needed, the
// compiler as $CC if that is set, then cl (Windows), cc, gcc, clang, zig.
// A grammar is code the editor will run: only what the list of languages
// names, at the commit it names, is ever fetched.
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
typedef struct GrammarInstall {
    Loop *loop;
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
    Str source_dir;    // <sources>/<name>
    Str grammar_dir;   // source_dir, or the directory inside it that `path` names
    Str library;       // the file to build
    Str git;           // the git program, found when a fetch is begun
    // The last line the program now running has printed, which is what
    // there is to show if it fails.
    LastLine last_line;
    char message[400];
} GrammarInstall;

// Starts installing `language` under the runtime directory `runtime`
// (which is created if need be). `sources`, if not empty, is where grammar
// sources are kept, in place of <runtime>/grammars/sources. `what` is
// GRAMMAR_FETCH, GRAMMAR_BUILD or both.
//
// Everything that can go wrong is told to `done`, which may be called
// before this returns (nothing to fetch from, no compiler). The status
// returned is other than CX_OK only if an install is already running
// (CX_ERR_BUSY) or memory ran out, and `done` is then not called.
MUST_CHECK Status grammar_install_start(GrammarInstall *g, Loop *loop, Language *language,
                                        Str runtime, Str sources, int what, GrammarDoneFn done,
                                        void *user);

// The C compiler a build would use, as a full path in `a` (where what was
// tried on the way is left too): the one $CC names, else the first found
// on PATH of cl (Windows, and only where its own command prompt has set
// it up), cc, gcc, clang, zig. False if there is none.
bool grammar_install_find_compiler(Arena *a, Str *out);

// Ends an install that is running; `done` is not called. Safe when none is.
void grammar_install_stop(GrammarInstall *g);
// Stops, and frees its memory. Safe on a zeroed GrammarInstall.
void grammar_install_destroy(GrammarInstall *g);

#endif
