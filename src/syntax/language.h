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
//   <runtime>/queries/<name>/injections.scm    where text in another language is
//   <runtime>/queries/<name>/indents.scm       how deep a line is indented
//   <runtime>/queries/<name>/locals.scm        where names are defined and used
//
// A query file may begin with comment lines that name other directories of
// queries whose file of the same name goes ahead of it:
//
//   ; inherits: ecma,jsx
//
// Those need not be languages (nothing is written in "ecma"), and a name
// in brackets, "(jsx)", counts only in the file of the language being
// loaded, not in one that is itself added to another.
//
// The runtime directories are searched in the order they were added, each
// file on its own: a user's directory can hold a replacement for one query
// file and nothing else. A language whose grammar is in none of them is
// simply not highlighted.
//
// A grammar is a shared library and runs with every right the editor has.
//
// Compiling the queries takes from a few to some tens of milliseconds. Where
// there is an event loop it is done on a worker (language_load_soon), so that
// the first file of a language is shown at once and coloured when the
// language is ready. The worker reads nothing of the Languages: it is handed
// copies of the language's name, the runtime directories and the names of
// the languages known, and fills a Language of its own, with an arena of its
// own, which the main thread takes over whole when it is done. Nobody else
// has the grammar until then, so no TSLanguage is used on two threads at
// once; were it, that would be safe: a grammar compiled to native code is
// constant data, and ts_query_new only reads it (ts_language_copy counts
// references only for WebAssembly grammars, and atomically).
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

typedef struct Loop Loop;

typedef enum LanguageState {
    LANGUAGE_UNLOADED, // nothing has needed it yet
    LANGUAGE_READY,
    LANGUAGE_MISSING, // no grammar for it in any runtime directory
    LANGUAGE_BROKEN,  // there is one, and it or its queries cannot be used
    LANGUAGE_LOADING  // being loaded on a worker (language_load_soon)
} LanguageState;

// A condition a query puts on a match, beyond the shape of the tree:
// "(#match? @constant "^[A-Z]")". tree-sitter hands these over as written;
// checking them is the caller's work.
typedef enum LanguagePredicateKind {
    LANGUAGE_PREDICATE_EQ,           // the text of two captures is the same
    LANGUAGE_PREDICATE_ANY_OF,       // a capture's text is one of some strings
    LANGUAGE_PREDICATE_CONTAINS,     // a capture's text has one of some strings in it
    LANGUAGE_PREDICATE_MATCH,        // a capture's text matches a pattern
    LANGUAGE_PREDICATE_HAS_PARENT,   // the node above a capture's is of one of some kinds
    LANGUAGE_PREDICATE_HAS_ANCESTOR, // some node above a capture's is
    LANGUAGE_PREDICATE_KIND_EQ,      // a capture's node is of one of some kinds
    LANGUAGE_PREDICATE_NEVER // one the editor does not know, or cannot use: never holds
} LanguagePredicateKind;

typedef struct LanguagePredicate {
    LanguagePredicateKind kind;
    bool negated; // the "not-" forms
    u32 capture;  // the capture that is tested
    u32 other;    // EQ: the capture it is compared with
    // ANY_OF, CONTAINS: texts; HAS_PARENT, HAS_ANCESTOR, KIND_EQ: kinds of node.
    // Views into the query, which owns them.
    Str *strings;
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
    LANGUAGE_OBJECT_ENTRY,  // of a list-like construct: an element, a pair, a field
    LANGUAGE_OBJECT_MARKUP, // an XML, HTML or JSX element
    LANGUAGE_OBJECT_COUNT
} LanguageObject;

// What a pattern of an injection query says of the text it captures as
// @injection.content, which is in another language: nvim-treesitter's
// conventions.
typedef struct LanguageInjection {
    // The language, as the pattern names it ("#set! injection.language
    // "c""), a view into the query; empty if the pattern captures the text
    // that names it as @injection.language (a fence's "```c").
    Str language;
    bool combined;         // the pattern's matches in one tree are one text
    bool include_children; // the nodes inside the content are part of it
} LanguageInjection;

// What a capture of an indent query marks, by nvim-treesitter's conventions
// (see syntax_indent for what each does).
typedef enum LanguageIndentCapture {
    LANGUAGE_INDENT_NONE,   // a capture of the pattern's own ("@_body")
    LANGUAGE_INDENT_BEGIN,  // "indent.begin": what is inside goes a level deeper
    LANGUAGE_INDENT_END,    // "indent.end": a line ending in it closes what it is in
    LANGUAGE_INDENT_BRANCH, // "indent.branch": a line starting with it goes a level back
    LANGUAGE_INDENT_DEDENT, // "indent.dedent": what is inside after its first line goes back
    LANGUAGE_INDENT_ALIGN,  // "indent.align": lines line up after its opening delimiter
    LANGUAGE_INDENT_AUTO,   // "indent.auto": inside it, the line before decides
    LANGUAGE_INDENT_IGNORE, // "indent.ignore": inside it, lines are left as they are
    LANGUAGE_INDENT_ZERO    // "indent.zero": a line starting with it starts at column 0
} LanguageIndentCapture;

// What a pattern of an indent query sets for itself ("#set! indent.immediate
// 1"). The delimiters are views into the query, empty if not said.
typedef struct LanguageIndentPattern {
    bool immediate; // an indent.begin counts for the line after it even if it ends there
    Str open_delimiter;
    Str close_delimiter;
} LanguageIndentPattern;

// What a capture of a locals query marks, by nvim-treesitter's conventions
// (see syntax/locals.h for what is made of them). The definitions come last,
// from LANGUAGE_LOCAL_DEFINITION, and are of the kind their name says:
// "local.definition.parameter" is LANGUAGE_LOCAL_PARAMETER. Any other
// capture of the query, "local.definition.associated" among them, is
// turned off when the query is loaded.
typedef enum LanguageLocal {
    LANGUAGE_LOCAL_NONE,       // a capture of the pattern's own ("@_name"), or turned off
    LANGUAGE_LOCAL_SCOPE,      // "local.scope": what is defined inside is not seen outside
    LANGUAGE_LOCAL_REFERENCE,  // "local.reference": a use of a name
    LANGUAGE_LOCAL_DEFINITION, // "local.definition": of no kind said (a label)
    LANGUAGE_LOCAL_VAR,
    LANGUAGE_LOCAL_PARAMETER,
    LANGUAGE_LOCAL_FUNCTION,
    LANGUAGE_LOCAL_METHOD,
    LANGUAGE_LOCAL_MACRO,
    LANGUAGE_LOCAL_TYPE,
    LANGUAGE_LOCAL_FIELD,
    LANGUAGE_LOCAL_CONSTANT,
    LANGUAGE_LOCAL_ENUM,
    LANGUAGE_LOCAL_NAMESPACE,
    LANGUAGE_LOCAL_IMPORT,
    LANGUAGE_LOCAL_COUNT
} LanguageLocal;

// The most colours rainbow brackets cycle through.
#define LANGUAGE_RAINBOW_MAX 16

// Where a pattern of a locals query puts the definitions it captures, by
// kind: bit `1 << kind` of `parent` is "#set! definition.<kind>.scope
// parent", the scope around the one the definition is in; of `global`,
// "global", the whole file. Otherwise ("local", or nothing said) it is the
// scope the definition is in.
typedef struct LanguageLocalPattern {
    u16 parent;
    u16 global;
} LanguageLocalPattern;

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

// A program to run, and its arguments: the program first.
typedef struct LanguageCommand {
    const Str *args;
    isize count;
} LanguageCommand;

// The most language servers one language may name.
#define LANGUAGE_SERVERS_NAMED_MAX 4

typedef struct Language {
    const char *name;       // "c": names its grammar and its query directory
    const char *file_types; // file name extensions, separated by spaces: "c h"
    // Where its grammar's source is to be had, for installing it; each ""
    // if that is not known. `path` is where in the repository the
    // grammar is, if not at its top; with no `source`, an absolute path to
    // a grammar kept on this machine, which is built where it is.
    const char *source; // a git repository
    const char *rev;    // the commit of it to use
    const char *path;
    // Where its queries are to be had if not in the grammar's repository:
    // a git repository, a commit of it, and the directory in it that holds
    // the "*.scm" files; each "" if not said.
    const char *queries_source;
    const char *queries_rev;
    const char *queries_path;
    // The language servers to start for files of this language, at most
    // LANGUAGE_SERVERS_NAMED_MAX, in the order their questions go to them.
    LanguageCommand *servers;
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
    // Likewise whether a save adds a missing final line break, and takes the
    // spaces and tabs off the ends of lines.
    LanguageSwitch insert_final_newline;
    LanguageSwitch trim_trailing_whitespace;
    // The pairs typed together, each an opener and its closer one after
    // another (core/autopair), if the language says; empty with
    // `auto_pairs_set` is a language that has none.
    Str auto_pairs;
    bool auto_pairs_set;
    bool missing_noted;    // see language_note_missing
    bool missing_prompted; // see language_note_prompted
    // A load on a worker that found the language unusable, and why, until
    // the next language_load_soon passes it on; CX_OK if there is none.
    Status load_failure;
    const char *load_failure_text;

    // Everything below is filled in by language_load, and taken over whole
    // from the Language a load fills.
    LanguageState state;
    Arena arena; // what loading made, apart from tree-sitter's and PCRE2's own
    // What loading left out of the queries and why, in a line for the
    // person to read; NULL if nothing. See language_note_problems.
    const char *problems;
    bool problems_noted;
    Dylib lib;
    const TSLanguage *grammar;
    TSQuery *highlights; // NULL if the language has no highlight query
    // For each capture of the query, what its name stands for: what the
    // scope function (languages_set_scopes) makes of it, 0 for nothing.
    // Worked out again, and `scopes_version` changed, when that changes.
    u8 *capture_scope;
    u32 scopes_version;
    // For each capture, whether it is "none": what it marks is drawn as
    // ordinary text, over whatever a larger node around it was given (the
    // code substituted into a string).
    bool *capture_clears;
    LanguagePredicates *predicates; // for each pattern of the query
    // For each pattern, how it ranks against others that mark the same
    // text, from 1 to 255: LANGUAGE_PRIORITY unless it says otherwise
    // ("(#set! priority 95)"). The higher is drawn.
    u8 *pattern_priority;
    u32 capture_count;
    u32 pattern_count;
    // NULL if the language has no text-object query. For each of its
    // captures, which object and form it marks: 0 for none, otherwise
    // 1 + 2 * object, plus 1 for the inside form.
    TSQuery *textobjects;
    u8 *object_capture;
    u32 object_capture_count;
    // NULL if the language has no injection query, or none of its patterns
    // can name a language the editor knows. For each of its patterns: the
    // conditions, and what it says. The ids of the captures
    // @injection.content and @injection.language, UINT32_MAX for none.
    TSQuery *injections;
    LanguagePredicates *injection_predicates;
    LanguageInjection *injection_patterns;
    u32 injection_pattern_count;
    u32 injection_content;
    u32 injection_language;
    // NULL if the language has no indent query, or none of its patterns can
    // be used. For each capture, what it marks (LanguageIndentCapture); for
    // each pattern, its conditions and what it sets.
    TSQuery *indents;
    u8 *indent_capture;
    LanguagePredicates *indent_predicates;
    LanguageIndentPattern *indent_patterns;
    u32 indent_pattern_count;
    // NULL if the language has no locals query, or none of its patterns can
    // be used. For each capture, what it marks (LanguageLocal); for each
    // pattern, its conditions and where it puts definitions.
    TSQuery *locals;
    u8 *local_capture;
    LanguagePredicates *local_predicates;
    LanguageLocalPattern *local_patterns;
    u32 local_pattern_count;
    // What a use of a name defined as each kind is drawn as where the
    // highlight query has no more to say of it than "variable": the scope
    // of "variable.parameter" for a parameter, 0 for a kind that adds
    // nothing. And the scope of "variable" itself. Worked out with
    // `capture_scope`.
    u8 local_scope[LANGUAGE_LOCAL_COUNT];
    u8 variable_scope;
    // What brackets are drawn as with rainbow brackets, by depth (the first
    // for the outermost, repeating after `rainbow_count`): the scopes of
    // "rainbow.1", "rainbow.2" and so on for as many in a row as the theme
    // styles, or else of the names in RAINBOW_FALLBACK (language.c). 0
    // counts if nothing is styled. Worked out with `capture_scope`.
    u8 rainbow_scope[LANGUAGE_RAINBOW_MAX];
    u8 rainbow_count;
} Language;

#define LANGUAGE_PRIORITY 100

#define LANGUAGES_MAX 256
#define LANGUAGES_RUNTIME_DIRS_MAX 4

// What a capture's name in a highlight query ("keyword.return")
// stands for, as a value from 1 to 255 that whoever draws knows the style
// of; 0 for nothing. Asked once for each capture when a language is loaded,
// and again for all of them by languages_set_scopes, never as text is drawn.
typedef u8 (*LanguageScopeFn)(const void *ctx, Str capture_name);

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
    // Loads going on on workers (language_load_soon), likewise.
    Pool loads;
    bool loads_ready;
    isize loads_running;
    // See languages_set_scopes. With none, a capture is its Scope
    // (scope_from_name).
    LanguageScopeFn scope_fn;
    const void *scope_ctx;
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
    const LanguageCommand *servers; // its language servers; may be none
    isize server_count;             // at most LANGUAGE_SERVERS_NAMED_MAX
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
    LanguageSwitch insert_final_newline;
    LanguageSwitch trim_trailing_whitespace;
    Str auto_pairs; // opener and closer of each pair, one after another; see Language
    bool auto_pairs_set;
    Str queries_source; // see Language
    Str queries_rev;
    Str queries_path;
} LanguageInfo;

// Makes a language known, or replaces what is said of one that is: its name
// decides which. Every field of `info` takes the place of what the entry had,
// so a later call must say all of it again, empty fields included; only what
// the entry has loaded (its grammar and queries) is kept. Everything is
// copied. CX_ERR_OVERFLOW past LANGUAGES_MAX.
MUST_CHECK Status languages_add(Languages *l, const LanguageInfo *info);

// What is said of `language`, as languages_add takes it, as views into the
// language: for saying all of it again with some of it changed. Its `id` is
// the name where nothing else was said.
LanguageInfo language_info(const Language *language);

// True the first time it is asked of a language that turned out to have
// no grammar installed: for telling the user so once, not at every frame.
bool language_note_missing(Language *language);
// True the first time it is asked of a language that turned out to have
// no grammar installed: for prompting the user to install it once per session.
bool language_note_prompted(Language *language);
// The first time it is asked of a language whose load left something out
// of its queries (`problems`), that text; NULL after, and when there is
// nothing: for telling the user once.
const char *language_note_problems(Language *language);
// Forgets that a language's grammar was missing or would not load, so
// that the next language_load looks again: for after one is installed.
void language_retry(Language *language);
// Unloads every grammar. Every syntax tree made with one must be gone
// first, and no parse or load may be running (`parses_running` and
// `loads_running` are zero: a parse that has been abandoned still has to
// come to a stop). Safe on a zeroed Languages.
void languages_destroy(Languages *l);

// Says what the captures of highlight queries stand for from now on, and
// works it out again for every language loaded: for when the styles they
// are drawn in change (a theme is chosen). `ctx` is handed to `fn` and must
// outlive its use.
void languages_set_scopes(Languages *l, LanguageScopeFn fn, const void *ctx);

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
// The language a name written in a document or a query stands for ("c",
// "Rust", "js"): one of that name, else one with that file extension, the
// case of ASCII letters not counting in either. NULL if none.
Language *languages_by_alias(Languages *l, Str name);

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
// The conditions known are "eq?", "any-of?", "contains?", "match?",
// "lua-match?" (a Lua pattern), "has-parent?", "has-ancestor?" and
// "kind-eq?", each also with "not-" before it.
MUST_CHECK Status language_load(Languages *l, Language *language, Arena *scratch, Err *err);

// Where work may be done in the background, and who to tell when it is done.
typedef struct LanguageBackground {
    Loop *loop;
    void (*wake)(void *user); // may be NULL; called on the main thread
    void *user;
} LanguageBackground;

// As language_load, but with `background` the language is loaded on a
// worker: an unloaded language is LANGUAGE_LOADING when this returns, and
// becomes READY, MISSING or BROKEN on the main thread later, after which
// `background->wake` is called. A load that finds the language unusable
// returns its error, with the reason in `err`, from the next call for the
// language. The loop shutting down meanwhile leaves the language unloaded.
// With `background` NULL, this is language_load. language_load itself on a
// language that is loading does nothing.
MUST_CHECK Status language_load_soon(Languages *l, Language *language,
                                     const LanguageBackground *background, Arena *scratch,
                                     Err *err);

#endif
