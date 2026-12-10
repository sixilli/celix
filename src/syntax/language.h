// Language: what the editor knows about a programming language, and the
// loading of the parts that are not built in.
//
// What is known of a language without loading anything is small: a name,
// the file types that go by it, and where its grammar can be got from.
// That is told to this module (languages_add) by whoever reads the list of
// languages. The rest comes from the runtime directories the first time a
// file of that language needs it, and not before:
//
//   <runtime>/grammars/<name>.<dll|so>         the tree-sitter grammar
//   <runtime>/queries/<name>/highlights.scm    what to colour, and as what
//   <runtime>/queries/<name>/textobjects.scm   what "a function" and the like are
//
// The runtime directories are searched in the order they were added, each
// file on its own: a user's directory can hold a replacement for one query
// file and nothing else. A language whose grammar is in none of them is
// simply not highlighted.
//
// A grammar is a shared library and runs with every right the editor has.
#ifndef CELIX_SYNTAX_LANGUAGE_H
#define CELIX_SYNTAX_LANGUAGE_H

#include "base/base.h"
#include "core/array.h"
#include "core/regex.h"
#include "mem/arena.h"
#include "mem/pool.h"
#include "platform/dylib.h"

// tree-sitter's; only syntax/ looks inside.
typedef struct TSLanguage TSLanguage;
typedef struct TSQuery TSQuery;

typedef enum LanguageState {
    LANGUAGE_UNLOADED, // nothing has needed it yet
    LANGUAGE_READY,
    LANGUAGE_MISSING, // no grammar for it in any runtime directory
    LANGUAGE_BROKEN   // there is one, and it or its queries cannot be used
} LanguageState;

// A condition a query puts on a match, beyond the shape of the tree:
// "(#match? @constant "^[A-Z]")". tree-sitter hands these over as written;
// checking them is the caller's work.
typedef enum LanguagePredicateKind {
    LANGUAGE_PREDICATE_EQ,     // the text of two captures is the same
    LANGUAGE_PREDICATE_ANY_OF, // a capture's text is one of some strings
    LANGUAGE_PREDICATE_MATCH,  // a capture's text matches a pattern
    LANGUAGE_PREDICATE_NEVER   // one the editor does not know, or cannot use: never holds
} LanguagePredicateKind;

typedef struct LanguagePredicate {
    LanguagePredicateKind kind;
    bool negated; // the "not-" forms
    u32 capture;  // the capture whose text is tested
    u32 other;    // EQ: the capture it is compared with
    Str *strings; // ANY_OF: views into the query, which owns them
    isize string_count;
    Regex regex; // MATCH
} LanguagePredicate;

typedef ARRAY_OF(LanguagePredicate) LanguagePredicates;

// The things a language's text-object query can pick out. Each has two
// forms: around, the whole of it, and inside, what it holds.
typedef enum LanguageObject {
    LANGUAGE_OBJECT_FUNCTION,
    LANGUAGE_OBJECT_CLASS, // a type with a body: struct, class, enum
    LANGUAGE_OBJECT_PARAMETER, // of a declaration, or an argument of a call
    LANGUAGE_OBJECT_COMMENT,
    LANGUAGE_OBJECT_TEST,
    LANGUAGE_OBJECT_COUNT
} LanguageObject;

// How a language is indented, where it says. `tab_width` is how many
// columns a tab is for it, 0 if it does not say. `unit_known`: `unit` is
// one level of indentation, 0 for a tab, else that many spaces.
typedef struct LanguageIndent {
    i32 tab_width;
    i32 unit;
    bool unit_known;
} LanguageIndent;

// The most seconds a language server may be given to answer.
#define LANGUAGE_SERVER_TIMEOUT_MAX_S 3600
// A yes or no that a language may leave unsaid, so that the setting of the
// editor decides.
typedef enum LanguageSwitch {
    LANGUAGE_SWITCH_UNSET,
    LANGUAGE_SWITCH_OFF,
    LANGUAGE_SWITCH_ON
} LanguageSwitch;

typedef struct Language {
    const char *name;       // "c": names its grammar and its query directory
    const char *file_types; // file name extensions, separated by spaces: "c h"
    // Where its grammar's source is to be had, for installing it; each ""
    // if that is not known. `path` is where in the repository the
    // grammar is, if not at its top. `inherits` names a language whose
    // queries this one's are added to (C++'s to C's).
    const char *source; // a git repository
    const char *rev;    // the commit of it to use
    const char *path;
    const char *inherits;
    // The language server to start for files of this language: the
    // program and its arguments. None if `server_count` is 0.
    Str *server;
    isize server_count;
    // What starts a comment that runs to the end of the line ("//"), and
    // what starts and ends one that is closed ("/*", "*/"); each empty if
    // the language has none or it is not known.
    Str comment_token;
    Str block_comment_start;
    Str block_comment_end;
    // Whole file names (not paths) and interpreters of "#!" lines that mark
    // a file as this language, each a list of words separated by spaces.
    Str file_names;
    Str shebangs;
    // What a language server is told the language is called; the name if
    // the language says nothing else.
    Str id;
    // What its language server is configured with: the text of a JSON
    // object, empty if nothing is said. This module does not read it.
    Str config;
    // How many seconds its language server has to answer, from 1 to
    // LANGUAGE_SERVER_TIMEOUT_MAX_S; 0 if the language does not say.
    i32 server_timeout_s;
    LanguageIndent indent;
    // Whether a save formats the document first, if the language says: the
    // editor's own setting decides otherwise.
    LanguageSwitch format_on_save;
    bool missing_noted; // see language_note_missing

    // Everything below is filled in by language_load.
    LanguageState state;
    // What loading left out of the queries and why, in a line for the
    // person to read; NULL if nothing. See language_note_problems.
    const char *problems;
    bool problems_noted;
    Dylib lib;
    const TSLanguage *grammar;
    TSQuery *highlights; // NULL if the language has no highlight query
    u8 *capture_scope;   // a Scope for each capture of the query
    LanguagePredicates *predicates; // for each pattern of the query
    u32 capture_count;
    u32 pattern_count;
    // NULL if the language has no text-object query. For each of its
    // captures, which object and form it marks: 0 for none, otherwise
    // 1 + 2 * object, plus 1 for the inside form.
    TSQuery *textobjects;
    u8 *object_capture;
    u32 object_capture_count;
} Language;

#define LANGUAGES_MAX 256
#define LANGUAGES_RUNTIME_DIRS_MAX 4

typedef struct Languages {
    Language *items; // in the arena, and never moved: documents point to them
    isize count;
    Str runtime_dirs[LANGUAGES_RUNTIME_DIRS_MAX];
    isize runtime_dir_count;
    Arena arena; // what loading keeps; reserved when first needed
    // Parses going on in the background (syntax.c). Their records live
    // here, not with the document, which may close before they finish.
    Pool parses;
    bool parses_ready;
    isize parses_running;
} Languages;

// No languages yet. Reserves nothing and loads nothing: cheap enough for
// startup.
void languages_init(Languages *l);

// What is said of a language, apart from its grammar. Everything but the
// name may be empty.
typedef struct LanguageInfo {
    Str name;
    Str file_types; // extensions separated by single spaces
    Str source;
    Str rev;
    Str path;
    Str inherits;
    const Str *server; // the language server's program and arguments; may be none
    isize server_count;
    Str comment_token;
    Str block_comment_start; // given with block_comment_end, or neither is
    Str block_comment_end;
    Str file_names; // whole names, separated by single spaces: "Makefile"
    Str shebangs;   // interpreters, separated by single spaces: "sh bash"
    Str id;         // empty for the name
    Str config;     // the language server's settings, as JSON; may be empty
    i32 server_timeout_s; // 0 for none said
    LanguageIndent indent;
    LanguageSwitch format_on_save;
} LanguageInfo;

// Makes a language known, or says something new of one that is: its name
// decides which. Everything is copied. CX_ERR_OVERFLOW past LANGUAGES_MAX.
MUST_CHECK Status languages_add(Languages *l, const LanguageInfo *info);

// True the first time it is asked of a language that turned out to have
// no grammar installed: for telling the user so once, not at every frame.
bool language_note_missing(Language *language);
// The first time it is asked of a language whose load left something out
// of its queries (`problems`), that text; NULL after, and when there is
// nothing: for telling the user once.
const char *language_note_problems(Language *language);
// Forgets that a language's grammar was missing or would not load, so
// that the next language_load looks again: for after one is installed.
void language_retry(Language *language);
// Unloads every grammar. Every syntax tree made with one must be gone
// first, and no parse may be running (`parses_running` is zero: a parse
// that has been abandoned still has to come to a stop). Safe on a zeroed
// Languages.
void languages_destroy(Languages *l);

// Adds a directory to look in, after those already added. The path is
// copied. CX_ERR_OVERFLOW if there are LANGUAGES_RUNTIME_DIRS_MAX already.
MUST_CHECK Status languages_add_runtime_dir(Languages *l, Str dir);

// The language of a file: by its whole name, else by its extension (the
// exact case first, then without regard to case, so that FOO.C is C unless
// a language lists "C" for itself), else by the interpreter named on the
// text's first line (`first_line`, without its line break; empty if there
// is none). The caller reads the line: this module reads no files. NULL if
// it is not one the editor knows. A version after an interpreter's name is
// not counted: "python3.11" is "python".
Language *languages_for_path(Languages *l, Str path, Str first_line);
// NULL if there is no language of that name.
Language *languages_by_name(Languages *l, Str name);

// Makes a language ready for use, the first time it is called for it;
// later calls do nothing. Look at `language->state` for the outcome:
// a language with no grammar installed is LANGUAGE_MISSING, and that is
// not an error. An error, with the reason in `err`, is returned once, by
// the call that finds the grammar unusable (or memory runs out); the
// language is then LANGUAGE_BROKEN for the rest of the session. A query
// that is wrong is not that: what compiles is kept (a pattern that does
// not is left out, a query that cannot be read at all is left off, a
// condition the editor does not know makes its pattern match nothing),
// the language is READY, and `problems` says what was left out. Uses
// `scratch` and leaves it as it found it.
//
// A language that `inherits` another has the other's query, and that
// one's, ahead of its own: all the way up.
MUST_CHECK Status language_load(Languages *l, Language *language, Arena *scratch, Err *err);

#endif
