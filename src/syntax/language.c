#include "syntax/language.h"

#include <stdio.h>
#include <tree_sitter/api.h>

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "syntax/scope.h"

// A query file larger than this is not a query file.
#define QUERY_MAX_BYTES MB(4)

void languages_init(Languages *l) {
    *l = (Languages){0};
}

// Lets go of everything language_load made, except what is in the arena.
static void unload(Language *language) {
    u32 p;
    isize i;
    for (p = 0; language->predicates && p < language->pattern_count; p++) {
        for (i = 0; i < language->predicates[p].len; i++) {
            regex_destroy(&language->predicates[p].items[i].regex);
        }
    }
    if (language->highlights) ts_query_delete(language->highlights);
    if (language->textobjects) ts_query_delete(language->textobjects);
    language->textobjects = NULL;
    language->object_capture = NULL;
    language->object_capture_count = 0;
    dylib_close(&language->lib);
    language->grammar = NULL;
    language->highlights = NULL;
    language->capture_scope = NULL;
    language->predicates = NULL;
    language->capture_count = 0;
    language->pattern_count = 0;
}

void languages_destroy(Languages *l) {
    isize i;
    ASSERT(l->parses_running == 0);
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
    TRY(keep(l, info->inherits, &fresh.inherits));
    fresh.server = NULL;
    fresh.server_count = 0;
    if (info->server_count > 0) {
        isize i;
        fresh.server = ARENA_ARRAY(&l->arena, Str, info->server_count);
        if (!fresh.server) return CX_ERR_OOM;
        for (i = 0; i < info->server_count; i++) {
            TRY(str_copy(&l->arena, info->server[i], &fresh.server[i]));
        }
        fresh.server_count = info->server_count;
    }
    if (language == &l->items[l->count]) l->count++;
    *language = fresh;
    return CX_OK;
}

bool language_note_missing(Language *language) {
    if (language->state != LANGUAGE_MISSING || language->missing_noted) return false;
    language->missing_noted = true;
    return true;
}

void language_retry(Language *language) {
    if (language->state != LANGUAGE_MISSING && language->state != LANGUAGE_BROKEN) return;
    language->state = LANGUAGE_UNLOADED;
    language->missing_noted = false;
}

Status languages_add_runtime_dir(Languages *l, Str dir) {
    if (l->runtime_dir_count >= LANGUAGES_RUNTIME_DIRS_MAX) return CX_ERR_OVERFLOW;
    TRY(ensure_arena(l));
    TRY(str_copy(&l->arena, dir, &l->runtime_dirs[l->runtime_dir_count]));
    l->runtime_dir_count++;
    return CX_OK;
}

// True if `word` is one of the words of `list`, which are separated by
// single spaces.
static bool list_has(const char *list, Str word) {
    const char *at = list;
    while (*at) {
        const char *end = at;
        while (*end && *end != ' ') end++;
        if (str_eq((Str){(const u8 *)at, end - at}, word)) return true;
        at = *end ? end + 1 : end;
    }
    return false;
}

Language *languages_for_path(Languages *l, Str path) {
    Str extension = path_extension(path);
    isize i;
    if (extension.len == 0) return NULL;
    for (i = 0; i < l->count; i++) {
        if (list_has(l->items[i].file_types, extension)) return &l->items[i];
    }
    return NULL;
}

Language *languages_by_name(Languages *l, Str name) {
    isize i;
    for (i = 0; i < l->count; i++) {
        const char *item = l->items[i].name;
        if (str_eq((Str){(const u8 *)item, (isize)strlen(item)}, name)) return &l->items[i];
    }
    return NULL;
}

// --- Loading ---------------------------------------------------------------------

// The first runtime directory that has the file `parts[0]/parts[1]/...`,
// with the whole path, in `a`. An empty `*out` if none has it.
static Status find_in_runtime(const Languages *l, Arena *a, const Str *parts, isize part_count,
                              Str *out) {
    isize d, i;
    *out = (Str){0};
    for (d = 0; d < l->runtime_dir_count; d++) {
        ArenaMark mark = arena_mark(a);
        Str path = l->runtime_dirs[d];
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
static Status load_grammar(const Languages *l, Language *language, Arena *scratch, Err *err) {
    Str name = {(const u8 *)language->name, (isize)strlen(language->name)};
    Str parts[2], file, path;
    char symbol[96];
    GrammarFn make;
    u32 abi;
    int n, i;

    TRY(str_concat(scratch, name, S(CX_DYLIB_SUFFIX), &file));
    parts[0] = S("grammars");
    parts[1] = file;
    TRY(find_in_runtime(l, scratch, parts, 2, &path));
    if (path.len == 0) return CX_OK;
    TRY(dylib_open(scratch, path, &language->lib, err));

    // By convention a grammar's one public function is tree_sitter_<name>,
    // with anything that cannot be in a C name turned into '_'.
    n = snprintf(symbol, sizeof symbol, "tree_sitter_%s", language->name);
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

// One predicate of a pattern, as tree-sitter gives it: its name, then what
// it was given. Predicates the editor does not know are left out, which
// treats them as holding.
static Status add_predicate(Languages *l, const TSQuery *query, const TSQueryPredicateStep *steps,
                            u32 count, LanguagePredicates *out, Err *err) {
    LanguagePredicate p = {0};
    Str name;
    u32 i;
    bool eq, match, any_of;

    if (count == 0 || steps[0].type != TSQueryPredicateStepTypeString) return CX_OK;
    name = query_string(query, steps[0].value_id);
    if (name.len > 4 && memcmp(name.ptr, "not-", 4) == 0) {
        p.negated = true;
        name = (Str){name.ptr + 4, name.len - 4};
    }
    eq = str_eq(name, S("eq?"));
    match = str_eq(name, S("match?"));
    any_of = str_eq(name, S("any-of?"));
    if (!eq && !match && !any_of) return CX_OK;

    // All three test a capture, named first.
    if (count < 3 || steps[1].type != TSQueryPredicateStepTypeCapture) {
        return ERR(err, CX_ERR_INVALID_ARG, "#%.*s wants a capture and something to hold it to",
                   (int)name.len, (const char *)name.ptr);
    }
    p.capture = steps[1].value_id;
    if (eq && count == 3 && steps[2].type == TSQueryPredicateStepTypeCapture) {
        p.kind = LANGUAGE_PREDICATE_EQ;
        p.other = steps[2].value_id;
        return ARRAY_PUSH(&l->arena, out, &p);
    }
    for (i = 2; i < count; i++) {
        if (steps[i].type != TSQueryPredicateStepTypeString || ((eq || match) && count != 3)) {
            return ERR(err, CX_ERR_INVALID_ARG, "#%.*s is given something it cannot use",
                       (int)name.len, (const char *)name.ptr);
        }
    }
    if (match) {
        p.kind = LANGUAGE_PREDICATE_MATCH;
        TRY(regex_compile(query_string(query, steps[2].value_id), 0, &p.regex, err));
        if (ARRAY_PUSH(&l->arena, out, &p) != CX_OK) {
            regex_destroy(&p.regex);
            return CX_ERR_OOM;
        }
        return CX_OK;
    }
    p.kind = LANGUAGE_PREDICATE_ANY_OF;
    p.string_count = (isize)count - 2;
    p.strings = ARENA_ARRAY(&l->arena, Str, p.string_count);
    if (!p.strings) return CX_ERR_OOM;
    for (i = 2; i < count; i++) p.strings[i - 2] = query_string(query, steps[i].value_id);
    return ARRAY_PUSH(&l->arena, out, &p);
}

// Reads the highlight query, if the language has one, and works out what
// each of its captures and predicates means.
// Finds one of the language's query files in the runtime directories and
// compiles it. `*out` is NULL, and that is not an error, if the language
// has no such file; `*out_path`, in `scratch`, is where it was found.
static Status load_query(const Languages *l, const Language *language, Arena *scratch, Str file,
                         TSQuery **out, Str *out_path, Err *err) {
    Str parts[3], source, base_path = {0};
    TSQueryError error = TSQueryErrorNone;
    isize base_len = 0;
    u32 error_at = 0;

    *out = NULL;
    parts[0] = S("queries");
    parts[1] = (Str){(const u8 *)language->name, (isize)strlen(language->name)};
    parts[2] = file;
    TRY(find_in_runtime(l, scratch, parts, 3, out_path));
    if (out_path->len == 0) return CX_OK;
    TRY(file_read_all(scratch, *out_path, QUERY_MAX_BYTES, &source, err));

    // A language whose grammar is another's with more added (C++ and C,
    // TypeScript and JavaScript) has a query that only says what is new:
    // the other's goes first, and the two are read as one.
    if (language->inherits[0]) {
        Str before, joined;
        parts[1] = (Str){(const u8 *)language->inherits, (isize)strlen(language->inherits)};
        TRY(find_in_runtime(l, scratch, parts, 3, &base_path));
        if (base_path.len == 0) {
            return ERR(err, CX_ERR_NOT_FOUND,
                       "%s adds to the %s query of %s, which is not installed: install %s too",
                       language->name, (const char *)file.ptr, language->inherits,
                       language->inherits);
        }
        TRY(file_read_all(scratch, base_path, QUERY_MAX_BYTES, &before, err));
        TRY(str_concat(scratch, before, S("\n"), &joined));
        base_len = joined.len;
        TRY(str_concat(scratch, joined, source, &source));
    }

    *out = ts_query_new(language->grammar, (const char *)source.ptr, (u32)source.len, &error_at,
                        &error);
    if (!*out) {
        // Which of the two files, and which line of it.
        Str where = (isize)error_at < base_len ? base_path : *out_path;
        isize line = 1, at = (isize)error_at < base_len ? 0 : base_len;
        for (; at < (isize)error_at && at < source.len; at++) line += source.ptr[at] == '\n';
        return ERR(err, CX_ERR_INVALID_ARG, "%.*s, line %d: %s", (int)where.len,
                   (const char *)where.ptr, (int)line, query_error_name(error));
    }
    return CX_OK;
}

// Reads the text-object query, if the language has one, and works out
// which object and form each of its captures marks: "function.around",
// "parameter.inside". Captures by other names mark nothing.
static Status load_textobjects(Languages *l, Language *language, Arena *scratch, Err *err) {
    static const char *const NAMES[LANGUAGE_OBJECT_COUNT] = {"function", "class", "parameter",
                                                             "comment", "test"};
    Str path;
    u32 count, i;

    TRY(load_query(l, language, scratch, S("textobjects.scm"), &language->textobjects, &path, err));
    if (!language->textobjects) return CX_OK;
    count = ts_query_capture_count(language->textobjects);
    language->object_capture = arena_push_zero(&l->arena, (usize)count + 1, 1);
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
            if (name.len <= n + 1 || memcmp(name.ptr, NAMES[object], (usize)n) != 0) continue;
            if (name.ptr[n] != '.') continue;
            form = (Str){name.ptr + n + 1, name.len - n - 1};
            if (str_eq(form, S("around"))) language->object_capture[i] = (u8)(1 + 2 * object);
            if (str_eq(form, S("inside"))) language->object_capture[i] = (u8)(2 + 2 * object);
        }
    }
    return CX_OK;
}

static Status load_highlights(Languages *l, Language *language, Arena *scratch, Err *err) {
    Str path;
    u32 i, p;

    TRY(load_query(l, language, scratch, S("highlights.scm"), &language->highlights, &path, err));
    if (!language->highlights) return CX_OK;

    language->capture_count = ts_query_capture_count(language->highlights);
    language->pattern_count = ts_query_pattern_count(language->highlights);
    language->capture_scope = ARENA_ARRAY(&l->arena, u8, language->capture_count + 1);
    language->predicates = arena_push_zero(
        &l->arena, ((usize)language->pattern_count + 1) * sizeof *language->predicates,
        _Alignof(LanguagePredicates));
    if (!language->capture_scope || !language->predicates) return CX_ERR_OOM;

    for (i = 0; i < language->capture_count; i++) {
        u32 len = 0;
        const char *name = ts_query_capture_name_for_id(language->highlights, i, &len);
        Scope scope = scope_from_name((Str){(const u8 *)name, (isize)len});
        language->capture_scope[i] = (u8)scope;
    }
    for (p = 0; p < language->pattern_count; p++) {
        u32 count = 0, start = 0;
        const TSQueryPredicateStep *steps =
            ts_query_predicates_for_pattern(language->highlights, p, &count);
        for (i = 0; i < count; i++) {
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            if (add_predicate(l, language->highlights, steps + start, i - start,
                              &language->predicates[p], err) != CX_OK) {
                // Say where; the reason is already in `err`.
                Err reason = err ? *err : (Err){0};
                return ERR(err, CX_ERR_INVALID_ARG, "%.*s: %s", (int)path.len,
                           (const char *)path.ptr, reason.msg);
            }
            start = i + 1;
        }
    }
    return CX_OK;
}

Status language_load(Languages *l, Language *language, Arena *scratch, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Status st;

    if (language->state != LANGUAGE_UNLOADED) return CX_OK;
    st = ensure_arena(l);
    if (st == CX_OK) st = load_grammar(l, language, scratch, err);
    if (st == CX_OK && language->grammar) st = load_highlights(l, language, scratch, err);
    if (st == CX_OK && language->grammar) st = load_textobjects(l, language, scratch, err);
    arena_rewind(mark);
    if (st != CX_OK) {
        unload(language);
        language->state = LANGUAGE_BROKEN;
        return st;
    }
    language->state = language->grammar ? LANGUAGE_READY : LANGUAGE_MISSING;
    return CX_OK;
}
