#include "syntax/language.h"

#include <stdarg.h>
#include <stdio.h>
#include <tree_sitter/api.h>

#include "core/num.h"
#include "core/path.h"
#include "core/number.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/job.h"
#include "syntax/scope.h"

// A query file larger than this is not a query file.
#define QUERY_MAX_BYTES MB(4)

// How many files deep "; inherits:" may go, the language's own included,
// and how many files one query may be put together from.
#define QUERY_INHERIT_MAX 8
#define QUERY_FILES_MAX 16

// How many patterns of one query may be left out before the query is given up.
#define QUERY_SALVAGE_MAX 64

// What one language's load may keep, and what a load on a worker may use for
// the time being: reservations, committed as used.
#define LOAD_KEEP_BYTES MB(64)
#define LOAD_SCRATCH_BYTES MB(256)

// What a load reads besides files, copied from the Languages on the main
// thread, so that a worker reads nothing of them. The strings themselves are
// the Languages', which never change them and outlive every load.
typedef struct LoadSource {
    const char *name;
    Str runtime_dirs[LANGUAGES_RUNTIME_DIRS_MAX];
    isize runtime_dir_count;
    // The name and file types of each language known: what an injection
    // query may name.
    Str *known_names;
    Str *known_types;
    isize known_count;
} LoadSource;

// A load on a worker. It belongs to the Languages, in `loads`, until its
// `done` has run.
typedef struct LanguageLoad {
    Languages *languages; // main thread only
    Language *language;   // main thread only
    LanguageBackground background;
    Job *job;
    // The worker's: what it is given, its scratch, and what it makes, which
    // the main thread takes over when it is done.
    LoadSource source;
    Arena scratch;
    Language made;
    Status status;
    Err err;
} LanguageLoad;

void languages_init(Languages *l) {
    *l = (Languages){0};
}

// Lets go of everything language_load made, its arena included.
static void unload(Language *language) {
    LanguagePredicates *lists[4] = {language->predicates, language->injection_predicates,
                                    language->indent_predicates, language->local_predicates};
    u32 counts[4] = {language->pattern_count, language->injection_pattern_count,
                     language->indent_pattern_count, language->local_pattern_count};
    u32 p;
    isize i, q;
    for (q = 0; q < 4; q++) {
        for (p = 0; lists[q] && p < counts[q]; p++) {
            for (i = 0; i < lists[q][p].len; i++) regex_destroy(&lists[q][p].items[i].regex);
        }
    }
    if (language->highlights) ts_query_delete(language->highlights);
    if (language->textobjects) ts_query_delete(language->textobjects);
    if (language->injections) ts_query_delete(language->injections);
    if (language->indents) ts_query_delete(language->indents);
    if (language->locals) ts_query_delete(language->locals);
    language->locals = NULL;
    language->local_capture = NULL;
    language->local_predicates = NULL;
    language->local_patterns = NULL;
    language->local_pattern_count = 0;
    language->indents = NULL;
    language->indent_capture = NULL;
    language->indent_predicates = NULL;
    language->indent_patterns = NULL;
    language->indent_pattern_count = 0;
    language->injections = NULL;
    language->injection_predicates = NULL;
    language->injection_patterns = NULL;
    language->injection_pattern_count = 0;
    language->textobjects = NULL;
    language->object_capture = NULL;
    language->object_capture_count = 0;
    dylib_close(&language->lib);
    language->grammar = NULL;
    language->highlights = NULL;
    language->capture_scope = NULL;
    language->capture_clears = NULL;
    language->predicates = NULL;
    language->pattern_priority = NULL;
    language->problems = NULL;
    language->capture_count = 0;
    language->pattern_count = 0;
    if (language->arena.base) arena_destroy(&language->arena);
    language->arena = (Arena){0};
}

void languages_destroy(Languages *l) {
    isize i;
    ASSERT(l->parses_running == 0 && l->loads_running == 0);
    for (i = 0; i < l->count; i++) unload(&l->items[i]);
    if (l->arena.base) arena_destroy(&l->arena);
    *l = (Languages){0};
}

static Status ensure_arena(Languages *l) {
    return l->arena.base ? CX_OK : arena_init(&l->arena, MB(64));
}

// A copy of `s` with a NUL after it, in the languages' arena.
static Status keep(Languages *l, Str s, const char **out) {
    char *copy;
    TRY(str_to_cstr(&l->arena, s, &copy));
    *out = copy;
    return CX_OK;
}

Status languages_add(Languages *l, const LanguageInfo *info) {
    Language *language = languages_by_name(l, info->name);
    Language fresh = {0};

    if (info->name.len == 0) return CX_ERR_INVALID_ARG;
    TRY(ensure_arena(l));
    if (!l->items) {
        // All of them at once, where they stay: documents point to them.
        l->items = arena_push_zero(&l->arena, sizeof(Language) * LANGUAGES_MAX, _Alignof(Language));
        if (!l->items) return CX_ERR_OOM;
    }
    // A language that is in use keeps its grammar; what is said of it
    // (its file types, where its grammar comes from) is brought up to date.
    if (!language) {
        if (l->count >= LANGUAGES_MAX) return CX_ERR_OVERFLOW;
        language = &l->items[l->count];
    } else {
        fresh = *language;
    }
    TRY(keep(l, info->name, &fresh.name));
    TRY(keep(l, info->file_types, &fresh.file_types));
    TRY(keep(l, info->source, &fresh.source));
    TRY(keep(l, info->rev, &fresh.rev));
    TRY(keep(l, info->path, &fresh.path));
    TRY(keep(l, info->queries_source, &fresh.queries_source));
    TRY(keep(l, info->queries_rev, &fresh.queries_rev));
    TRY(keep(l, info->queries_path, &fresh.queries_path));
    TRY(str_copy(&l->arena, info->comment_token, &fresh.comment_token));
    TRY(str_copy(&l->arena, info->block_comment_start, &fresh.block_comment_start));
    TRY(str_copy(&l->arena, info->block_comment_end, &fresh.block_comment_end));
    TRY(str_copy(&l->arena, info->file_names, &fresh.file_names));
    TRY(str_copy(&l->arena, info->shebangs, &fresh.shebangs));
    TRY(str_copy(&l->arena, info->id.len > 0 ? info->id : info->name, &fresh.id));
    TRY(str_copy(&l->arena, info->config, &fresh.config));
    fresh.server_timeout_s = info->server_timeout_s;
    fresh.indent = info->indent;
    fresh.format_on_save = info->format_on_save;
    fresh.insert_final_newline = info->insert_final_newline;
    fresh.trim_trailing_whitespace = info->trim_trailing_whitespace;
    TRY(str_copy(&l->arena, info->auto_pairs, &fresh.auto_pairs));
    fresh.auto_pairs_set = info->auto_pairs_set;
    fresh.servers = NULL;
    fresh.server_count = 0;
    ASSERT(info->server_count <= LANGUAGE_SERVERS_NAMED_MAX);
    if (info->server_count > 0) {
        isize i, k;
        fresh.servers = ARENA_ARRAY(&l->arena, LanguageCommand, info->server_count);
        if (!fresh.servers) return CX_ERR_OOM;
        for (i = 0; i < info->server_count; i++) {
            const LanguageCommand *from = &info->servers[i];
            Str *args = ARENA_ARRAY(&l->arena, Str, from->count);
            if (!args) return CX_ERR_OOM;
            for (k = 0; k < from->count; k++) TRY(str_copy(&l->arena, from->args[k], &args[k]));
            fresh.servers[i] = (LanguageCommand){args, from->count};
        }
        fresh.server_count = info->server_count;
    }
    if (language == &l->items[l->count]) l->count++;
    *language = fresh;
    return CX_OK;
}

LanguageInfo language_info(const Language *language) {
    return (LanguageInfo){
        .name = str_from_cstr(language->name),
        .file_types = str_from_cstr(language->file_types),
        .source = str_from_cstr(language->source),
        .rev = str_from_cstr(language->rev),
        .path = str_from_cstr(language->path),
        .servers = language->servers,
        .server_count = language->server_count,
        .comment_token = language->comment_token,
        .block_comment_start = language->block_comment_start,
        .block_comment_end = language->block_comment_end,
        .file_names = language->file_names,
        .shebangs = language->shebangs,
        .id = language->id,
        .config = language->config,
        .server_timeout_s = language->server_timeout_s,
        .indent = language->indent,
        .format_on_save = language->format_on_save,
        .insert_final_newline = language->insert_final_newline,
        .trim_trailing_whitespace = language->trim_trailing_whitespace,
        .auto_pairs = language->auto_pairs,
        .auto_pairs_set = language->auto_pairs_set,
        .queries_source = str_from_cstr(language->queries_source),
        .queries_rev = str_from_cstr(language->queries_rev),
        .queries_path = str_from_cstr(language->queries_path),
    };
}

bool language_note_missing(Language *language) {
    if (language->state != LANGUAGE_MISSING || language->missing_noted) return false;
    language->missing_noted = true;
    return true;
}

bool language_note_prompted(Language *language) {
    if (language->state != LANGUAGE_MISSING || language->missing_prompted) return false;
    language->missing_prompted = true;
    return true;
}

const char *language_note_problems(Language *language) {
    if (!language->problems || language->problems_noted) return NULL;
    language->problems_noted = true;
    return language->problems;
}

void language_retry(Language *language) {
    if (language->state != LANGUAGE_MISSING && language->state != LANGUAGE_BROKEN) return;
    language->state = LANGUAGE_UNLOADED;
    language->missing_noted = false;
    language->missing_prompted = false;
    language->problems_noted = false;
    language->load_failure = CX_OK;
}

Status languages_add_runtime_dir(Languages *l, Str dir) {
    if (l->runtime_dir_count >= LANGUAGES_RUNTIME_DIRS_MAX) return CX_ERR_OVERFLOW;
    TRY(ensure_arena(l));
    TRY(str_copy(&l->arena, dir, &l->runtime_dirs[l->runtime_dir_count]));
    l->runtime_dir_count++;
    return CX_OK;
}

Language *languages_for_path(Languages *l, Str path, Str first_line) {
    Str base = path_base(path);
    Str extension = path_extension(path);
    Str program = path_interpreter(first_line);
    Str unversioned = program;
    isize i;
    while (unversioned.len > 0 && ((unversioned.ptr[unversioned.len - 1] >= '0' &&
                                    unversioned.ptr[unversioned.len - 1] <= '9') ||
                                   unversioned.ptr[unversioned.len - 1] == '.')) {
        unversioned.len--;
    }
    for (i = 0; i < l->count; i++) {
        if (str_has_word(l->items[i].file_names, base)) return &l->items[i];
    }
    for (i = 0; i < l->count && extension.len > 0; i++) {
        if (str_has_word(str_from_cstr(l->items[i].file_types), extension)) return &l->items[i];
    }
    for (i = 0; i < l->count && extension.len > 0; i++) {
        if (str_has_word_ascii_case(str_from_cstr(l->items[i].file_types), extension)) {
            return &l->items[i];
        }
    }
    for (i = 0; i < l->count && program.len > 0; i++) {
        if (str_has_word(l->items[i].shebangs, program) ||
            str_has_word(l->items[i].shebangs, unversioned)) {
            return &l->items[i];
        }
    }
    return NULL;
}

Language *languages_by_name(Languages *l, Str name) {
    isize i;
    for (i = 0; i < l->count; i++) {
        const char *item = l->items[i].name;
        if (str_eq(str_from_cstr(item), name)) return &l->items[i];
    }
    return NULL;
}

Language *languages_by_alias(Languages *l, Str name) {
    isize i;
    for (i = 0; i < l->count; i++) {
        if (str_eq_ascii_case(str_from_cstr(l->items[i].name), name)) return &l->items[i];
    }
    for (i = 0; i < l->count; i++) {
        if (str_has_word_ascii_case(str_from_cstr(l->items[i].file_types), name)) {
            return &l->items[i];
        }
    }
    return NULL;
}

// --- Loading ---------------------------------------------------------------------

// The first runtime directory that has the file `parts[0]/parts[1]/...`,
// with the whole path, in `a`. An empty `*out` if none has it.
static Status find_in_runtime(const LoadSource *src, Arena *a, const Str *parts, isize part_count,
                              Str *out) {
    isize d, i;
    *out = (Str){0};
    for (d = 0; d < src->runtime_dir_count; d++) {
        ArenaMark mark = arena_mark(a);
        Str path = src->runtime_dirs[d];
        for (i = 0; i < part_count; i++) TRY(path_join(a, path, parts[i], &path));
        if (file_exists(a, path)) {
            *out = path;
            return CX_OK;
        }
        arena_rewind(mark);
    }
    return CX_OK;
}

typedef const TSLanguage *(*GrammarFn)(void);

// Loads the grammar's library and takes the grammar from it. With no
// library to be found, the language is left without a grammar and that is
// not an error.
static Status load_grammar(const LoadSource *src, Language *language, Arena *scratch, Err *err) {
    Str parts[2], file, path;
    char symbol[96];
    GrammarFn make;
    u32 abi;
    int n, i;

    TRY(str_concat(scratch, str_from_cstr(src->name), S(CX_DYLIB_SUFFIX), &file));
    parts[0] = S("grammars");
    parts[1] = file;
    TRY(find_in_runtime(src, scratch, parts, 2, &path));
    if (path.len == 0) return CX_OK;
    TRY(dylib_open(scratch, path, &language->lib, err));

    // By convention a grammar's one public function is tree_sitter_<name>,
    // with anything that cannot be in a C name turned into '_'.
    n = snprintf(symbol, sizeof symbol, "tree_sitter_%s", src->name);
    if (n < 0 || n >= (int)sizeof symbol) return CX_ERR_OVERFLOW;
    for (i = 0; i < n; i++) {
        char c = symbol[i];
        bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!word) symbol[i] = '_';
    }
    make = (GrammarFn)dylib_function(language->lib, symbol);
    if (!make) {
        return ERR(err, CX_ERR_UNSUPPORTED, "'%.*s' is not a grammar: it has no function %s",
                   (int)path.len, (const char *)path.ptr, symbol);
    }
    language->grammar = make();
    abi = language->grammar ? ts_language_abi_version(language->grammar) : 0;
    if (abi < TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION || abi > TREE_SITTER_LANGUAGE_VERSION) {
        return ERR(err, CX_ERR_UNSUPPORTED,
                   "'%.*s' was made for tree-sitter ABI %u; this celix reads %d to %d",
                   (int)path.len, (const char *)path.ptr, (unsigned)abi,
                   TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION, TREE_SITTER_LANGUAGE_VERSION);
    }
    return CX_OK;
}

static const char *query_error_name(TSQueryError error) {
    switch (error) {
    case TSQueryErrorNone: break;
    case TSQueryErrorSyntax: return "a syntax error";
    case TSQueryErrorNodeType: return "a kind of node the grammar does not have";
    case TSQueryErrorField: return "a field the grammar does not have";
    case TSQueryErrorCapture: return "a capture that is not defined";
    case TSQueryErrorStructure: return "a pattern that can never match";
    case TSQueryErrorLanguage: return "a grammar that cannot be used";
    }
    return "an error";
}

static Str query_string(const TSQuery *query, u32 id) {
    u32 len = 0;
    const char *text = ts_query_string_value_for_id(query, id, &len);
    return (Str){(const u8 *)text, (isize)len};
}

// What a load says about the queries it could not use whole: one line, the
// parts joined by "; ".
typedef struct Notes {
    char text[640];
    usize len;
} Notes;

static void notes_add(Notes *n, const char *fmt, ...) PRINTF_LIKE(2, 3);

static void notes_add(Notes *n, const char *fmt, ...) {
    va_list ap;
    int wrote;
    if (n->len > 0 && n->len + 2 < sizeof n->text) {
        memcpy(n->text + n->len, "; ", 3);
        n->len += 2;
    }
    va_start(ap, fmt);
    wrote = vsnprintf(n->text + n->len, sizeof n->text - n->len, fmt, ap);
    va_end(ap);
    if (wrote > 0) n->len += (usize)wrote;
    if (n->len >= sizeof n->text) n->len = sizeof n->text - 1;
}

// One predicate of a pattern, as tree-sitter gives it: its name, then what
// it was given. The pattern of "lua-match?" is a Lua pattern, and is made
// into one of ours. A name that ends in "?" and is not known is a condition
// the editor cannot check: it never holds, and `notes` names it once. Other
// names ("offset!") say nothing that matters here and are left out.
static Status add_predicate(Arena *keep, Arena *scratch, const TSQuery *query,
                            const TSQueryPredicateStep *steps, u32 count, LanguagePredicates *out,
                            Notes *notes, Err *err) {
    static const struct {
        Str name;
        LanguagePredicateKind kind;
    } LISTS[] = {{S_INIT("any-of?"), LANGUAGE_PREDICATE_ANY_OF},
                 {S_INIT("eq?"), LANGUAGE_PREDICATE_ANY_OF},
                 {S_INIT("contains?"), LANGUAGE_PREDICATE_CONTAINS},
                 {S_INIT("has-parent?"), LANGUAGE_PREDICATE_HAS_PARENT},
                 {S_INIT("has-ancestor?"), LANGUAGE_PREDICATE_HAS_ANCESTOR},
                 {S_INIT("kind-eq?"), LANGUAGE_PREDICATE_KIND_EQ}};
    LanguagePredicate p = {0};
    Str name;
    u32 i;
    usize k;
    bool eq, match, lua, listed = false;

    if (count == 0 || steps[0].type != TSQueryPredicateStepTypeString) return CX_OK;
    name = query_string(query, steps[0].value_id);
    if (name.len > 4 && str_starts_with(name, S("not-"))) {
        p.negated = true;
        name = (Str){name.ptr + 4, name.len - 4};
    }
    eq = str_eq(name, S("eq?"));
    lua = str_eq(name, S("lua-match?"));
    match = lua || str_eq(name, S("match?"));
    for (k = 0; k < ARRAY_COUNT(LISTS); k++) {
        if (!str_eq(name, LISTS[k].name)) continue;
        p.kind = LISTS[k].kind;
        listed = true;
    }
    if (!match && !listed) {
        char label[64];
        usize shown = (usize)num_min(name.len, 60);
        if (name.len == 0 || name.ptr[name.len - 1] != '?') return CX_OK;
        label[0] = '#';
        memcpy(label + 1, name.ptr, shown);
        label[shown + 1] = 0;
        if (!strstr(notes->text, label)) {
            notes_add(notes, "%s is not a known condition, so its patterns draw nothing", label);
        }
        p.kind = LANGUAGE_PREDICATE_NEVER;
        return ARRAY_PUSH(keep, out, &p);
    }

    // All of them test a capture, named first.
    if (count < 3 || steps[1].type != TSQueryPredicateStepTypeCapture) {
        return ERR(err, CX_ERR_INVALID_ARG, "#%.*s wants a capture and something to hold it to",
                   (int)name.len, (const char *)name.ptr);
    }
    p.capture = steps[1].value_id;
    if (eq && count == 3 && steps[2].type == TSQueryPredicateStepTypeCapture) {
        p.kind = LANGUAGE_PREDICATE_EQ;
        p.other = steps[2].value_id;
        return ARRAY_PUSH(keep, out, &p);
    }
    for (i = 2; i < count; i++) {
        if (steps[i].type != TSQueryPredicateStepTypeString || ((eq || match) && count != 3)) {
            return ERR(err, CX_ERR_INVALID_ARG, "#%.*s is given something it cannot use",
                       (int)name.len, (const char *)name.ptr);
        }
    }
    if (match) {
        Str pattern = query_string(query, steps[2].value_id);
        p.kind = LANGUAGE_PREDICATE_MATCH;
        if (lua) {
            StrBuf made;
            Status st;
            strbuf_init(&made, scratch);
            st = regex_from_lua_pattern(&made, pattern);
            if (st != CX_OK && st != CX_ERR_OOM) {
                return ERR(err, st, "#lua-match? has a pattern celix cannot use: %.*s",
                           (int)pattern.len, (const char *)pattern.ptr);
            }
            TRY(st);
            pattern = strbuf_str(&made);
        }
        TRY(regex_compile(pattern, 0, &p.regex, err));
        if (ARRAY_PUSH(keep, out, &p) != CX_OK) {
            regex_destroy(&p.regex);
            return CX_ERR_OOM;
        }
        return CX_OK;
    }
    p.string_count = (isize)count - 2;
    p.strings = ARENA_ARRAY(keep, Str, p.string_count);
    if (!p.strings) return CX_ERR_OOM;
    for (i = 2; i < count; i++) p.strings[i - 2] = query_string(query, steps[i].value_id);
    return ARRAY_PUSH(keep, out, &p);
}


// The top-level pattern of a query text that holds byte `at`, as [*out_from,
// *out_to): a group "(...)" or "[...]" or a string, with the captures and
// quantifiers after it. Comments and strings are stepped over. False if
// `at` is in none: between patterns, or in text whose brackets do not pair.
static bool pattern_around(Str s, isize at, isize *out_from, isize *out_to) {
    isize i = 0, start = -1;
    int depth = 0;

    while (i < s.len) {
        u8 c = s.ptr[i];
        if (c == ';') {
            while (i < s.len && s.ptr[i] != '\n') i++;
            continue;
        }
        if (c == '"') {
            if (depth == 0 && start < 0) start = i;
            for (i++; i < s.len && s.ptr[i] != '"'; i++) {
                if (s.ptr[i] == '\\') i++;
            }
            i++;
            if (depth > 0) continue;
        } else if (c == '(' || c == '[') {
            if (depth == 0 && start < 0) start = i;
            depth++;
            i++;
            continue;
        } else if (c == ')' || c == ']') {
            if (depth > 0) depth--;
            i++;
            if (depth > 0 || start < 0) continue;
        } else {
            i++;
            continue;
        }
        for (;;) {
            isize j = i;
            while (j < s.len && (s.ptr[j] == ' ' || s.ptr[j] == '\t' || s.ptr[j] == '\r' ||
                                 s.ptr[j] == '\n')) {
                j++;
            }
            if (j < s.len && (s.ptr[j] == '*' || s.ptr[j] == '+' || s.ptr[j] == '?')) {
                i = j + 1;
            } else if (j < s.len && s.ptr[j] == '@') {
                i = j + 1;
                while (i < s.len && s.ptr[i] > ' ' && !strchr("()[];\"", s.ptr[i])) i++;
            } else {
                break;
            }
        }
        if (at >= start && at < i) {
            *out_from = start;
            *out_to = i;
            return true;
        }
        start = -1;
    }
    return false;
}

typedef struct QueryFiles {
    Str paths[QUERY_FILES_MAX], texts[QUERY_FILES_MAX];
    isize count;
} QueryFiles;

// Reads the file `file` of the query directory `name` into `files`, after
// the same file of every directory that its leading "; inherits:" lines
// name, and of those that theirs name: the farthest first. Nothing is added
// if the directory has no such file. `depth` is how many files have led
// here.
static Status gather_query(const LoadSource *src, Arena *scratch, Str name, Str file, isize depth,
                           QueryFiles *files, Notes *notes, Err *err) {
    Str parts[3] = {S_INIT("queries"), name, file};
    Str path, text;
    isize at = 0;

    // Each file that led here has still to be added, and this one.
    if (files->count + depth >= QUERY_FILES_MAX) {
        return ERR(err, CX_ERR_INVALID_ARG,
                   "%.*s: the queries it adds to are too many, or go in a circle", (int)file.len,
                   (const char *)file.ptr);
    }
    TRY(find_in_runtime(src, scratch, parts, 3, &path));
    if (path.len == 0) return CX_OK;
    TRY(file_read_all(scratch, path, QUERY_MAX_BYTES, &text, err));
    while (at < text.len) {
        isize end = at;
        Str line, names;
        while (end < text.len && text.ptr[end] != '\n') end++;
        line = str_trim((Str){text.ptr + at, end - at});
        at = end + 1;
        if (line.len == 0) continue;
        if (line.ptr[0] != ';') break;
        while (line.len > 0 && (line.ptr[0] == ';' || line.ptr[0] == ' ')) {
            line = (Str){line.ptr + 1, line.len - 1};
        }
        if (!str_starts_with(line, S("inherits:"))) continue;
        names = (Str){line.ptr + 9, line.len - 9};
        while (names.len > 0) {
            isize comma = str_find(names, S(","));
            Str parent = str_trim(comma < 0 ? names : (Str){names.ptr, comma});
            bool optional =
                parent.len > 2 && parent.ptr[0] == '(' && parent.ptr[parent.len - 1] == ')';
            isize before = files->count;
            names = comma < 0 ? (Str){0} : (Str){names.ptr + comma + 1, names.len - comma - 1};
            if (optional) parent = (Str){parent.ptr + 1, parent.len - 2};
            if (parent.len == 0 || (optional && depth > 0)) continue;
            TRY(gather_query(src, scratch, parent, file, depth + 1, files, notes, err));
            if (files->count == before && !optional) {
                notes_add(notes, "%.*s adds to the %.*s of %.*s, which is not there",
                          (int)path.len, (const char *)path.ptr, (int)file.len,
                          (const char *)file.ptr, (int)parent.len, (const char *)parent.ptr);
            }
        }
    }
    files->paths[files->count] = path;
    files->texts[files->count] = text;
    files->count++;
    return CX_OK;
}

// Reads one query file of a language, with the files it inherits ahead of
// it (see gather_query), and compiles the lot as one query. A pattern
// that the grammar will not take is blanked out and the rest compiled
// again, up to QUERY_SALVAGE_MAX times; `notes` says what was left out.
// `*out` is NULL, and that is not an error, if the language has no such
// file. An error is a file that cannot be read, or text that cannot be
// made into a query by leaving patterns out.
static Status load_query(const LoadSource *src, const Language *language, Arena *scratch, Str file,
                         TSQuery **out, Notes *notes, Err *err) {
    QueryFiles files = {0};
    const Str *paths = files.paths, *texts = files.texts;
    Str view;
    isize starts[QUERY_FILES_MAX], found, total = 0, i, first_at = -1;
    TSQueryError error = TSQueryErrorNone, first_error = TSQueryErrorNone;
    isize dropped = 0, own, own_dropped = 0, note_at = -1;
    TSQueryError note_error = TSQueryErrorNone;
    u32 error_at = 0;
    u8 *buf;

    *out = NULL;
    TRY(gather_query(src, scratch, str_from_cstr(src->name), file, 0, &files, notes, err));
    found = files.count;
    if (found == 0) return CX_OK;
    ASSERT(0 < found && found <= QUERY_FILES_MAX);
    own = found - 1;
    for (i = 0; i < found; i++) total += texts[i].len + 1;

    buf = arena_push(scratch, (usize)total, 1);
    if (!buf) return CX_ERR_OOM;
    total = 0;
    for (i = 0; i < found; i++) {
        starts[i] = total;
        if (texts[i].len > 0) memcpy(buf + total, texts[i].ptr, (usize)texts[i].len);
        total += texts[i].len;
        buf[total++] = '\n';
    }
    view = (Str){buf, total};

    for (;;) {
        isize from, to;
        *out = ts_query_new(language->grammar, (const char *)buf, (u32)total, &error_at, &error);
        if (*out) break;
        if (first_at < 0) {
            first_at = (isize)error_at;
            first_error = error;
        }
        if (error == TSQueryErrorLanguage || dropped == QUERY_SALVAGE_MAX ||
            !pattern_around(view, (isize)error_at, &from, &to)) {
            break;
        }
        for (i = from; i < to; i++) {
            if (buf[i] != '\n') buf[i] = ' ';
        }
        dropped++;
        if (from >= starts[own]) {
            if (note_at < 0) {
                note_at = (isize)error_at;
                note_error = error;
            }
            own_dropped++;
        }
    }

    // A pattern left out of a language's own file is a mistake to be told of.
    // One left out of a file it inherits is not: that file is written for
    // the grammars it serves, and a grammar that lacks a node type of it
    // (TypeScript has no JSX) is not at fault.
    if (!*out && first_at >= 0) {
        isize piece = 0, line = 1;
        for (i = 0; i < found; i++) {
            if (starts[i] <= first_at) piece = i;
        }
        for (i = starts[piece]; i < first_at; i++) line += buf[i] == '\n';
        return ERR(err, CX_ERR_INVALID_ARG, "%.*s, line %d: %s", (int)paths[piece].len,
                   (const char *)paths[piece].ptr, (int)line, query_error_name(first_error));
    }
    if (own_dropped > 0) {
        isize line = 1;
        for (i = starts[own]; i < note_at; i++) line += buf[i] == '\n';
        notes_add(notes, "%.*s: %d pattern%s left out, the first at line %d: %s",
                  (int)paths[own].len, (const char *)paths[own].ptr, (int)own_dropped,
                  own_dropped == 1 ? "" : "s", (int)line, query_error_name(note_error));
    }
    return CX_OK;
}

// Reads the text-object query, if the language has one, and works out
// which object and form each of its captures marks: "function.around",
// "parameter.inside". Captures by other names mark nothing.
static Status load_textobjects(const LoadSource *src, Language *language, Arena *scratch,
                               Notes *notes, Err *err) {
    static const char *const NAMES[LANGUAGE_OBJECT_COUNT] = {"function", "class", "parameter",
                                                             "comment",  "test",
                                                             "entry",    "markup"};
    u32 count, i;

    TRY(load_query(src, language, scratch, S("textobjects.scm"), &language->textobjects, notes,
                   err));
    if (!language->textobjects) return CX_OK;
    count = ts_query_capture_count(language->textobjects);
    language->object_capture = arena_push_zero(&language->arena, (usize)count + 1, 1);
    if (!language->object_capture) return CX_ERR_OOM;
    language->object_capture_count = count;
    for (i = 0; i < count; i++) {
        u32 len = 0;
        const char *text = ts_query_capture_name_for_id(language->textobjects, i, &len);
        Str name = {(const u8 *)text, (isize)len};
        int object;
        for (object = 0; object < LANGUAGE_OBJECT_COUNT; object++) {
            isize n = (isize)strlen(NAMES[object]);
            Str form;
            if (name.len <= n + 1 || !str_starts_with(name, str_from_cstr(NAMES[object]))) {
                continue;
            }
            if (name.ptr[n] != '.') continue;
            form = (Str){name.ptr + n + 1, name.len - n - 1};
            if (str_eq(form, S("around"))) language->object_capture[i] = (u8)(1 + 2 * object);
            if (str_eq(form, S("inside"))) language->object_capture[i] = (u8)(2 + 2 * object);
        }
    }
    return CX_OK;
}

// What the capture name `name` stands for, with the scope function in force.
static u8 scope_of(const Languages *l, Str name) {
    Scope scope;
    if (l->scope_fn) return l->scope_fn(l->scope_ctx, name);
    scope = scope_from_name(name);
    return (u8)scope;
}

// What rainbow brackets are drawn as where the theme styles no "rainbow.1":
// the theme's own colours for these, those it has no style for left out.
static const char *const RAINBOW_FALLBACK[] = {"keyword", "string", "function",
                                                "type",    "constant", "number"};

// Works out `capture_scope` from the names of the highlight query's
// captures, with the scope function in force, `local_scope` and
// `variable_scope` from the names a use of a local is drawn by, and
// `rainbow_scope` from the names of the colours of rainbow brackets.
static void resolve_scopes(const Languages *l, Language *language) {
    static const Str LOCAL_NAMES[LANGUAGE_LOCAL_COUNT] = {
        [LANGUAGE_LOCAL_PARAMETER] = S_INIT("variable.parameter"),
        [LANGUAGE_LOCAL_FUNCTION] = S_INIT("function"),
        [LANGUAGE_LOCAL_METHOD] = S_INIT("function.method"),
        [LANGUAGE_LOCAL_MACRO] = S_INIT("constant.macro"),
        [LANGUAGE_LOCAL_TYPE] = S_INIT("type"),
        [LANGUAGE_LOCAL_FIELD] = S_INIT("variable.member"),
        [LANGUAGE_LOCAL_CONSTANT] = S_INIT("constant"),
        [LANGUAGE_LOCAL_NAMESPACE] = S_INIT("module")};
    u32 i;
    for (i = 0; i < language->capture_count; i++) {
        u32 len = 0;
        const char *text = ts_query_capture_name_for_id(language->highlights, i, &len);
        language->capture_scope[i] = scope_of(l, (Str){(const u8 *)text, (isize)len});
    }
    for (i = 0; i < LANGUAGE_LOCAL_COUNT; i++) {
        language->local_scope[i] = 0;
        if (LOCAL_NAMES[i].len > 0) language->local_scope[i] = scope_of(l, LOCAL_NAMES[i]);
    }
    language->variable_scope = scope_of(l, S("variable"));
    language->rainbow_count = 0;
    for (i = 0; i < LANGUAGE_RAINBOW_MAX; i++) {
        u8 name[8 + NUMBER_FORMAT_MAX] = "rainbow.";
        isize digits = number_format_i64((i64)i + 1, name + 8);
        u8 scope = scope_of(l, (Str){name, 8 + digits});
        if (scope == 0) break;
        language->rainbow_scope[language->rainbow_count++] = scope;
    }
    if (language->rainbow_count == 0) {
        for (i = 0; i < ARRAY_COUNT(RAINBOW_FALLBACK); i++) {
            u8 scope = scope_of(l, str_from_cstr(RAINBOW_FALLBACK[i]));
            if (scope != 0) language->rainbow_scope[language->rainbow_count++] = scope;
        }
    }
    language->scopes_version++;
}

void languages_set_scopes(Languages *l, LanguageScopeFn fn, const void *ctx) {
    isize i;
    l->scope_fn = fn;
    l->scope_ctx = ctx;
    for (i = 0; i < l->count; i++) {
        if (l->items[i].highlights) resolve_scopes(l, &l->items[i]);
    }
}

// Works out the conditions of each pattern of `query`, read from `file`: a
// list for each pattern, in `keep`, in `*out`. A condition that is wrongly
// written makes its pattern match nothing, and is said in `notes`.
// Directives ("#set!") are not conditions; the caller reads what it needs.
static Status load_predicates(Arena *keep, Arena *scratch, const TSQuery *query, const char *file,
                              LanguagePredicates **out, Notes *notes) {
    u32 count = ts_query_pattern_count(query), p, i;

    *out = arena_push_zero(keep, ((usize)count + 1) * sizeof **out, _Alignof(LanguagePredicates));
    if (!*out) return CX_ERR_OOM;
    for (p = 0; p < count; p++) {
        u32 n = 0, start = 0;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, p, &n);
        for (i = 0; i < n; i++) {
            Err reason = {0};
            LanguagePredicate never = {0};
            Status st;
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            st = add_predicate(keep, scratch, query, steps + start, i - start, &(*out)[p], notes,
                               &reason);
            start = i + 1;
            if (st == CX_OK) continue;
            if (st == CX_ERR_OOM) return st;
            never.kind = LANGUAGE_PREDICATE_NEVER;
            notes_add(notes, "%s: %s", file, reason.msg[0] ? reason.msg : status_name(st));
            TRY(ARRAY_PUSH(keep, &(*out)[p], &never));
        }
    }
    return CX_OK;
}

// Reads the highlight query, if the language has one, and works out what
// each of its captures and predicates means, and the priority a pattern
// sets for itself. What each capture stands for (`capture_scope`) is left
// for the main thread to work out.
static Status load_highlights(const LoadSource *src, Language *language, Arena *scratch,
                              Notes *notes, Err *err) {
    Arena *keep = &language->arena;
    const TSQuery *query;
    u32 i, p;

    TRY(load_query(src, language, scratch, S("highlights.scm"), &language->highlights, notes,
                   err));
    query = language->highlights;
    if (!query) return CX_OK;

    language->capture_count = ts_query_capture_count(query);
    language->pattern_count = ts_query_pattern_count(query);
    language->capture_scope = ARENA_ARRAY(keep, u8, language->capture_count + 1);
    language->capture_clears =
        arena_push_zero(keep, ((usize)language->capture_count + 1) * sizeof(bool), 1);
    language->pattern_priority = ARENA_ARRAY(keep, u8, language->pattern_count + 1);
    if (!language->capture_scope || !language->capture_clears || !language->pattern_priority) {
        return CX_ERR_OOM;
    }

    for (i = 0; i < language->capture_count; i++) {
        u32 len = 0;
        const char *text = ts_query_capture_name_for_id(query, i, &len);
        language->capture_clears[i] = str_eq((Str){(const u8 *)text, (isize)len}, S("none"));
    }
    for (p = 0; p < language->pattern_count; p++) {
        u32 count = 0, start = 0;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, p, &count);
        language->pattern_priority[p] = LANGUAGE_PRIORITY;
        for (i = 0; i < count; i++) {
            isize priority;
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            if (i - start == 3 && steps[start + 1].type == TSQueryPredicateStepTypeString &&
                steps[start + 2].type == TSQueryPredicateStepTypeString &&
                str_eq(query_string(query, steps[start].value_id), S("set!")) &&
                str_eq(query_string(query, steps[start + 1].value_id), S("priority")) &&
                number_parse_count(query_string(query, steps[start + 2].value_id), &priority) ==
                    CX_OK) {
                language->pattern_priority[p] = (u8)num_clamp(priority, 1, 255);
            }
            start = i + 1;
        }
    }
    return load_predicates(keep, scratch, query, "highlights.scm", &language->predicates, notes);
}

// Reads the injection query, if the language has one: which captures mark
// the text in another language and the text that names it, and what each
// pattern says (LanguageInjection). A pattern is turned off if it cannot name
// a language the editor knows, or says what the editor does not do:
// "#offset!", "#gsub!" or any other directive but "#set!", and
// "injection.self", "injection.parent" or any other "injection." setting
// but the three of LanguageInjection. The query is let go if no pattern is
// left, or it has no @injection.content.
static Status load_injections(const LoadSource *src, Language *language, Arena *scratch,
                              Notes *notes, Err *err) {
    TSQuery *query;
    u32 count, p, i, kept = 0;

    TRY(load_query(src, language, scratch, S("injections.scm"), &language->injections, notes,
                   err));
    query = language->injections;
    if (!query) return CX_OK;
    language->injection_content = language->injection_language = UINT32_MAX;
    for (i = 0; i < ts_query_capture_count(query); i++) {
        u32 len = 0;
        const char *text = ts_query_capture_name_for_id(query, i, &len);
        Str name = {(const u8 *)text, (isize)len};
        if (str_eq(name, S("injection.content"))) language->injection_content = i;
        if (str_eq(name, S("injection.language"))) language->injection_language = i;
    }
    count = ts_query_pattern_count(query);
    language->injection_patterns =
        arena_push_zero(&language->arena, ((usize)count + 1) * sizeof(LanguageInjection),
                        _Alignof(LanguageInjection));
    if (!language->injection_patterns) return CX_ERR_OOM;
    for (p = 0; p < count && language->injection_content != UINT32_MAX; p++) {
        LanguageInjection *pattern = &language->injection_patterns[p];
        u32 n = 0, start = 0;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, p, &n);
        bool usable = true;
        for (i = 0; i < n; i++) {
            Str name = {0}, key = {0};
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            if (steps[start].type == TSQueryPredicateStepTypeString) {
                name = query_string(query, steps[start].value_id);
            }
            if (i - start >= 2 && steps[start + 1].type == TSQueryPredicateStepTypeString) {
                key = query_string(query, steps[start + 1].value_id);
            }
            if (!str_eq(name, S("set!"))) {
                usable = usable && !str_ends_with(name, S("!"));
            } else if (str_eq(key, S("injection.language")) && i - start == 3 &&
                       steps[start + 2].type == TSQueryPredicateStepTypeString) {
                pattern->language = query_string(query, steps[start + 2].value_id);
            } else if (str_eq(key, S("injection.combined"))) {
                pattern->combined = true;
            } else if (str_eq(key, S("injection.include-children"))) {
                pattern->include_children = true;
            } else if (str_starts_with(key, S("injection."))) {
                usable = false;
            }
            start = i + 1;
        }
        if (pattern->language.len > 0) {
            // As languages_by_alias, from the copy of the list.
            bool known = false;
            isize k;
            for (k = 0; k < src->known_count && !known; k++) {
                known = str_eq_ascii_case(src->known_names[k], pattern->language) ||
                        str_has_word_ascii_case(src->known_types[k], pattern->language);
            }
            usable = usable && known;
        } else {
            usable = usable && language->injection_language != UINT32_MAX &&
                     ts_query_capture_quantifier_for_id(query, p, language->injection_language) !=
                         TSQuantifierZero;
        }
        if (usable) {
            kept++;
        } else {
            ts_query_disable_pattern(query, p);
        }
    }
    if (kept == 0) {
        ts_query_delete(query);
        language->injections = NULL;
        language->injection_patterns = NULL;
        return CX_OK;
    }
    language->injection_pattern_count = count;
    return load_predicates(&language->arena, scratch, query, "injections.scm",
                           &language->injection_predicates, notes);
}

// Reads the indent query, if the language has one: what each capture marks
// (LanguageIndentCapture) and what each pattern sets (LanguageIndentPattern).
// A pattern is turned off if it says what the editor does not do: any
// directive but "#set!", or any "indent." setting but the three of
// LanguageIndentPattern (nvim-treesitter's "indent.start_at_same_line" and
// "indent.avoid_last_matching_next" are not done). The query is let go if no
// pattern is left.
static Status load_indents(const LoadSource *src, Language *language, Arena *scratch,
                           Notes *notes, Err *err) {
    static const Str NAMES[] = {S_INIT(""),           S_INIT("indent.begin"),
                                S_INIT("indent.end"), S_INIT("indent.branch"),
                                S_INIT("indent.dedent"), S_INIT("indent.align"),
                                S_INIT("indent.auto"), S_INIT("indent.ignore"),
                                S_INIT("indent.zero")};
    TSQuery *query;
    u32 count, captures, p, i, kept = 0;
    usize k;

    TRY(load_query(src, language, scratch, S("indents.scm"), &language->indents, notes, err));
    query = language->indents;
    if (!query) return CX_OK;
    captures = ts_query_capture_count(query);
    count = ts_query_pattern_count(query);
    language->indent_capture = arena_push_zero(&language->arena, (usize)captures + 1, 1);
    language->indent_patterns =
        arena_push_zero(&language->arena, ((usize)count + 1) * sizeof(LanguageIndentPattern),
                        _Alignof(LanguageIndentPattern));
    if (!language->indent_capture || !language->indent_patterns) return CX_ERR_OOM;
    for (i = 0; i < captures; i++) {
        u32 len = 0;
        const char *text = ts_query_capture_name_for_id(query, i, &len);
        for (k = 1; k < ARRAY_COUNT(NAMES); k++) {
            if (str_eq((Str){(const u8 *)text, (isize)len}, NAMES[k])) {
                language->indent_capture[i] = (u8)k;
            }
        }
    }
    for (p = 0; p < count; p++) {
        LanguageIndentPattern *pattern = &language->indent_patterns[p];
        u32 n = 0, start = 0;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, p, &n);
        bool usable = true;
        for (i = 0; i < n; i++) {
            Str name = {0}, key = {0}, value = {0};
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            if (steps[start].type == TSQueryPredicateStepTypeString) {
                name = query_string(query, steps[start].value_id);
            }
            if (i - start >= 2 && steps[start + 1].type == TSQueryPredicateStepTypeString) {
                key = query_string(query, steps[start + 1].value_id);
            }
            if (i - start == 3 && steps[start + 2].type == TSQueryPredicateStepTypeString) {
                value = query_string(query, steps[start + 2].value_id);
            }
            if (!str_eq(name, S("set!"))) {
                usable = usable && !str_ends_with(name, S("!"));
            } else if (str_eq(key, S("indent.immediate"))) {
                pattern->immediate = true;
            } else if (str_eq(key, S("indent.open_delimiter")) && value.len > 0) {
                pattern->open_delimiter = value;
            } else if (str_eq(key, S("indent.close_delimiter")) && value.len > 0) {
                pattern->close_delimiter = value;
            } else if (str_starts_with(key, S("indent."))) {
                usable = false;
            }
            start = i + 1;
        }
        if (usable) {
            kept++;
        } else {
            ts_query_disable_pattern(query, p);
        }
    }
    if (kept == 0) {
        ts_query_delete(query);
        language->indents = NULL;
        language->indent_capture = NULL;
        language->indent_patterns = NULL;
        return CX_OK;
    }
    language->indent_pattern_count = count;
    return load_predicates(&language->arena, scratch, query, "indents.scm",
                           &language->indent_predicates, notes);
}

// Reads the locals query, if the language has one: what each capture marks
// (LanguageLocal) and where each pattern puts its definitions
// (LanguageLocalPattern). A capture of another name in "local." is turned
// off. A pattern is turned off if it says what the editor does not do: any
// directive but "#set!", a scope other than "local", "parent" or "global",
// or any other "definition." or "local." setting ("reference.kind" is a hint
// and is let be). The query is let go if no pattern is left.
static Status load_locals(const LoadSource *src, Language *language, Arena *scratch,
                          Notes *notes, Err *err) {
    static const Str NAMES[LANGUAGE_LOCAL_COUNT] = {
        S_INIT(""),           S_INIT("scope"),     S_INIT("reference"), S_INIT("definition"),
        S_INIT("var"),        S_INIT("parameter"), S_INIT("function"),  S_INIT("method"),
        S_INIT("macro"),      S_INIT("type"),      S_INIT("field"),     S_INIT("constant"),
        S_INIT("enum"),       S_INIT("namespace"), S_INIT("import")};
    TSQuery *query;
    u32 count, captures, p, i, kept = 0;

    TRY(load_query(src, language, scratch, S("locals.scm"), &language->locals, notes, err));
    query = language->locals;
    if (!query) return CX_OK;
    captures = ts_query_capture_count(query);
    count = ts_query_pattern_count(query);
    language->local_capture = arena_push_zero(&language->arena, (usize)captures + 1, 1);
    language->local_patterns =
        arena_push_zero(&language->arena, ((usize)count + 1) * sizeof(LanguageLocalPattern),
                        _Alignof(LanguageLocalPattern));
    if (!language->local_capture || !language->local_patterns) return CX_ERR_OOM;
    for (i = 0; i < captures; i++) {
        u32 len = 0;
        const char *text = ts_query_capture_name_for_id(query, i, &len);
        Str name = {(const u8 *)text, (isize)len}, rest;
        u8 k;
        if (!str_starts_with(name, S("local."))) continue;
        rest = (Str){name.ptr + 6, name.len - 6};
        for (k = LANGUAGE_LOCAL_SCOPE; k < LANGUAGE_LOCAL_COUNT; k++) {
            Str want = k > LANGUAGE_LOCAL_DEFINITION ? S("definition.") : S("");
            if (rest.len == want.len + NAMES[k].len && str_starts_with(rest, want) &&
                str_ends_with(rest, NAMES[k])) {
                language->local_capture[i] = k;
            }
        }
        if (language->local_capture[i] == LANGUAGE_LOCAL_NONE) {
            ts_query_disable_capture(query, text, len);
        }
    }
    for (p = 0; p < count; p++) {
        LanguageLocalPattern *pattern = &language->local_patterns[p];
        u32 n = 0, start = 0;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, p, &n);
        bool usable = true;
        for (i = 0; i < n; i++) {
            Str name = {0}, key = {0}, value = {0};
            u8 k, kind = LANGUAGE_LOCAL_NONE;
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            if (steps[start].type == TSQueryPredicateStepTypeString) {
                name = query_string(query, steps[start].value_id);
            }
            if (i - start >= 2 && steps[start + 1].type == TSQueryPredicateStepTypeString) {
                key = query_string(query, steps[start + 1].value_id);
            }
            if (i - start == 3 && steps[start + 2].type == TSQueryPredicateStepTypeString) {
                value = query_string(query, steps[start + 2].value_id);
            }
            start = i + 1;
            if (!str_eq(name, S("set!"))) {
                usable = usable && !str_ends_with(name, S("!"));
                continue;
            }
            if (!str_starts_with(key, S("definition.")) && !str_starts_with(key, S("local."))) {
                continue;
            }
            for (k = LANGUAGE_LOCAL_VAR; k < LANGUAGE_LOCAL_COUNT; k++) {
                if (key.len == 11 + NAMES[k].len + 6 && str_starts_with(key, S("definition.")) &&
                    str_ends_with(key, S(".scope")) &&
                    memcmp(key.ptr + 11, NAMES[k].ptr, (usize)NAMES[k].len) == 0) {
                    kind = k;
                }
            }
            if (kind != LANGUAGE_LOCAL_NONE && str_eq(value, S("parent"))) {
                pattern->parent |= (u16)(1U << kind);
            } else if (kind != LANGUAGE_LOCAL_NONE && str_eq(value, S("global"))) {
                pattern->global |= (u16)(1U << kind);
            } else if (kind == LANGUAGE_LOCAL_NONE || !str_eq(value, S("local"))) {
                usable = false;
            }
        }
        if (usable) {
            kept++;
        } else {
            ts_query_disable_pattern(query, p);
        }
    }
    if (kept == 0) {
        ts_query_delete(query);
        language->locals = NULL;
        language->local_capture = NULL;
        language->local_patterns = NULL;
        return CX_OK;
    }
    language->local_pattern_count = count;
    return load_predicates(&language->arena, scratch, query, "locals.scm",
                           &language->local_predicates, notes);
}

// What a load of `language` reads of `l`, in `*out`, with the list of
// languages known copied into `a`.
static Status source_of(const Languages *l, const Language *language, Arena *a, LoadSource *out) {
    Str *names = ARENA_ARRAY(a, Str, l->count + 1), *types = ARENA_ARRAY(a, Str, l->count + 1);
    isize i;
    *out = (LoadSource){0};
    if (!names || !types) return CX_ERR_OOM;
    for (i = 0; i < l->count; i++) {
        names[i] = str_from_cstr(l->items[i].name);
        types[i] = str_from_cstr(l->items[i].file_types);
    }
    out->name = language->name;
    memcpy(out->runtime_dirs, l->runtime_dirs, sizeof l->runtime_dirs);
    out->runtime_dir_count = l->runtime_dir_count;
    out->known_names = names;
    out->known_types = types;
    out->known_count = l->count;
    return CX_OK;
}

// Says in `notes` which query files of the language a runtime directory
// hides from a later one (the user's from the one celix comes with) while
// the grammar has been built at another commit since the file was last
// written. What says "since" is what the installer leaves: it keeps the
// library of each commit it builds beside the one in use, as
// grammars/<name>@<commit><suffix>, and each file's time is when that
// commit was built. A query file that has a copy of what an install wrote
// beside it (<file>.installed) is the installer's and not meant to be
// hidden, so it is not said to be. Nothing is said without a library of a
// commit to compare with.
static Status note_hidden_queries(const LoadSource *src, Arena *scratch, Notes *notes) {
    static const Str FILES[] = {S_INIT("highlights.scm"), S_INIT("textobjects.scm"),
                                S_INIT("injections.scm"), S_INIT("indents.scm"),
                                S_INIT("locals.scm")};
    Str parts[2] = {S_INIT("grammars"), {0}};
    Str library, built_tag = {0}, prefix, name = str_from_cstr(src->name);
    DirList list;
    FileStat latest = {0}, info;
    usize f;
    isize i, d;

    TRY(str_concat(scratch, name, S(CX_DYLIB_SUFFIX), &parts[1]));
    TRY(find_in_runtime(src, scratch, parts, 2, &library));
    if (library.len == 0) return CX_OK;
    TRY(str_concat(scratch, name, S("@"), &prefix));
    if (dir_read(scratch, path_dir(library), &list, NULL) != CX_OK) return CX_OK;
    for (i = 0; i < list.len; i++) {
        Str entry = list.items[i].name, path;
        if (!str_starts_with(entry, prefix) || !str_ends_with(entry, S(CX_DYLIB_SUFFIX))) continue;
        TRY(path_join(scratch, path_dir(library), entry, &path));
        if (file_stat(scratch, path, &info) != CX_OK || info.mtime_ns <= latest.mtime_ns) {
            continue;
        }
        latest = info;
        built_tag = (Str){entry.ptr + prefix.len, entry.len - prefix.len - S(CX_DYLIB_SUFFIX).len};
    }
    if (latest.mtime_ns == 0) return CX_OK;
    for (f = 0; f < ARRAY_COUNT(FILES); f++) {
        Str mine = {0}, hidden = {0};
        Str file_parts[3] = {S_INIT("queries"), name, FILES[f]};
        ArenaMark mark = arena_mark(scratch);
        for (d = 0; d < src->runtime_dir_count && hidden.len == 0; d++) {
            Str path = src->runtime_dirs[d];
            isize k;
            for (k = 0; k < 3; k++) TRY(path_join(scratch, path, file_parts[k], &path));
            if (!file_exists(scratch, path)) continue;
            if (mine.len == 0) {
                mine = path;
            } else {
                hidden = path;
            }
        }
        if (hidden.len > 0) {
            Str copy;
            TRY(str_concat(scratch, mine, S(".installed"), &copy));
            if (!file_exists(scratch, copy) && file_stat(scratch, mine, &info) == CX_OK &&
                info.mtime_ns < latest.mtime_ns) {
                notes_add(notes,
                          "%.*s hides %.*s, and the grammar has been built at %.*s since it was "
                          "last changed",
                          (int)mine.len, (const char *)mine.ptr, (int)hidden.len,
                          (const char *)hidden.ptr, (int)built_tag.len,
                          (const char *)built_tag.ptr);
            }
        }
        arena_rewind(mark);
    }
    return CX_OK;
}

// Loads the grammar and the queries of the language `src` names into
// `made`, a zeroed Language that is the caller's alone, with what is kept in
// `made->arena`; what the captures of the highlight query stand for is left
// to adopt. Reads nothing but `src` and the runtime directories, so that it
// may run on a worker, whose job `job` is then: the load stops between
// queries once it is cancelled. NULL in the foreground. Uses `scratch`.
static Status load_parts(const LoadSource *src, Language *made, Arena *scratch, Job *job,
                         Err *err) {
    static Status (*const QUERIES[])(const LoadSource *, Language *, Arena *, Notes *, Err *) = {
        load_highlights, load_textobjects, load_injections, load_indents, load_locals};
    Notes notes = {0};
    Status st = arena_init(&made->arena, LOAD_KEEP_BYTES);
    usize q;

    if (st == CX_OK) st = load_grammar(src, made, scratch, err);
    if (st == CX_OK && made->grammar) st = note_hidden_queries(src, scratch, &notes);
    for (q = 0; st == CX_OK && made->grammar && q < ARRAY_COUNT(QUERIES); q++) {
        Err why = {0};
        if (job && job_is_cancelled(job)) break;
        st = QUERIES[q](src, made, scratch, &notes, &why);
        if (st != CX_OK && st != CX_ERR_OOM) {
            notes_add(&notes, "%s", why.msg[0] ? why.msg : status_name(st));
            st = CX_OK;
        }
    }
    if (st == CX_OK && notes.len > 0) {
        char *text;
        st = str_to_cstr(&made->arena, (Str){(const u8 *)notes.text, (isize)notes.len}, &text);
        made->problems = text;
    }
    return st;
}

// On the main thread: makes `language` what the load that filled `made`
// made of it, `st` being how the load went (see language_load for the
// outcome). What is kept is taken over whole, from `state` on; what was not
// is let go.
static Status adopt(const Languages *l, Language *language, Language *made, Status st) {
    usize from = offsetof(Language, state);
    u32 version = language->scopes_version;

    if (st != CX_OK || !made->grammar) {
        unload(made);
        language->state = st != CX_OK ? LANGUAGE_BROKEN : LANGUAGE_MISSING;
        return st;
    }
    memcpy((u8 *)language + from, (const u8 *)made + from, sizeof *language - from);
    language->scopes_version = version;
    if (language->highlights) resolve_scopes(l, language);
    language->state = LANGUAGE_READY;
    return CX_OK;
}

Status language_load(Languages *l, Language *language, Arena *scratch, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    LoadSource src;
    Language made = {0};
    Status st;

    if (language->state != LANGUAGE_UNLOADED) return CX_OK;
    st = source_of(l, language, scratch, &src);
    if (st == CX_OK) st = load_parts(&src, &made, scratch, NULL, err);
    arena_rewind(mark);
    return adopt(l, language, &made, st);
}

// On a worker: everything it touches is the load's own.
static void load_work(Job *job, void *user) {
    LanguageLoad *load = user;
    load->status = load_parts(&load->source, &load->made, &load->scratch, job, &load->err);
}

// Back on the main thread. A cancelled load (the loop is shutting down)
// leaves the language as it found it, unloaded. A failure is kept for the
// next language_load_soon to pass on.
static void load_done(void *user, bool cancelled) {
    LanguageLoad *load = user;
    Languages *l = load->languages;
    Language *language = load->language;
    LanguageBackground background = load->background;
    Status st = CX_OK;

    if (cancelled) {
        unload(&load->made);
        language->state = LANGUAGE_UNLOADED;
    } else {
        st = adopt(l, language, &load->made, load->status);
    }
    if (st != CX_OK) {
        Str why = str_from_cstr(load->err.msg[0] ? load->err.msg : status_name(st));
        language->load_failure = st;
        // Without memory for the reason, the status is said alone.
        if (keep(l, why, &language->load_failure_text) != CX_OK) {
            language->load_failure_text = NULL;
        }
    }
    arena_destroy(&load->scratch);
    pool_free(&l->loads, load);
    l->loads_running--;
    if (!cancelled && background.wake) background.wake(background.user);
}

Status language_load_soon(Languages *l, Language *language, const LanguageBackground *background,
                          Arena *scratch, Err *err) {
    LanguageLoad *load;
    Status st;

    if (!background) return language_load(l, language, scratch, err);
    if (language->load_failure != CX_OK) {
        st = language->load_failure;
        language->load_failure = CX_OK;
        return ERR(err, st, "%s",
                   language->load_failure_text ? language->load_failure_text : status_name(st));
    }
    if (language->state != LANGUAGE_UNLOADED) return CX_OK;
    TRY(ensure_arena(l));
    if (!l->loads_ready) {
        pool_init(&l->loads, &l->arena, sizeof(LanguageLoad), _Alignof(LanguageLoad));
        l->loads_ready = true;
    }
    load = pool_alloc_zero(&l->loads);
    if (!load) return CX_ERR_OOM;
    st = arena_init(&load->scratch, LOAD_SCRATCH_BYTES);
    if (st == CX_OK) st = source_of(l, language, &load->scratch, &load->source);
    if (st == CX_OK) {
        load->languages = l;
        load->language = language;
        load->background = *background;
        st = job_start(background->loop, load_work, load_done, load, &load->job, err);
    }
    if (st != CX_OK) {
        if (load->scratch.base) arena_destroy(&load->scratch);
        pool_free(&l->loads, load);
        return st;
    }
    language->state = LANGUAGE_LOADING;
    l->loads_running++;
    return CX_OK;
}
