#include "syntax/language.h"

#include <stdarg.h>
#include <stdio.h>
#include <tree_sitter/api.h>

#include "core/num.h"
#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "syntax/scope.h"

// A query file larger than this is not a query file.
#define QUERY_MAX_BYTES MB(4)

// How many languages a chain of `inherits` may have, the language itself
// included.
#define LANGUAGE_INHERIT_MAX 8

// How many patterns of one query may be left out before the query is given up.
#define QUERY_SALVAGE_MAX 64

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
    language->problems = NULL;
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

const char *language_note_problems(Language *language) {
    if (!language->problems || language->problems_noted) return NULL;
    language->problems_noted = true;
    return language->problems;
}

void language_retry(Language *language) {
    if (language->state != LANGUAGE_MISSING && language->state != LANGUAGE_BROKEN) return;
    language->state = LANGUAGE_UNLOADED;
    language->missing_noted = false;
    language->problems_noted = false;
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
// it was given. "lua-match?" is taken as "match?". A name that ends in "?"
// and is not known is a condition the editor cannot check: it never holds,
// and `notes` names it once. Other names ("set!", "offset!") say nothing
// that matters here and are left out.
static Status add_predicate(Languages *l, const TSQuery *query, const TSQueryPredicateStep *steps,
                            u32 count, LanguagePredicates *out, Notes *notes, Err *err) {
    LanguagePredicate p = {0};
    Str name;
    u32 i;
    bool eq, match, any_of;

    if (count == 0 || steps[0].type != TSQueryPredicateStepTypeString) return CX_OK;
    name = query_string(query, steps[0].value_id);
    if (name.len > 4 && str_starts_with(name, S("not-"))) {
        p.negated = true;
        name = (Str){name.ptr + 4, name.len - 4};
    }
    eq = str_eq(name, S("eq?"));
    match = str_eq(name, S("match?")) || str_eq(name, S("lua-match?"));
    any_of = str_eq(name, S("any-of?"));
    if (!eq && !match && !any_of) {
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
        return ARRAY_PUSH(&l->arena, out, &p);
    }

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

// Reads one query file of a language, and of the languages it `inherits`
// from, the farthest first, and compiles the lot as one query. A pattern
// that the grammar will not take is blanked out and the rest compiled
// again, up to QUERY_SALVAGE_MAX times; `notes` says what was left out.
// `*out` is NULL, and that is not an error, if no language in the chain has
// the file. An error is a file that cannot be read, or text that cannot
// be made into a query by leaving patterns out.
static Status load_query(Languages *l, const Language *language, Arena *scratch, Str file,
                         TSQuery **out, Notes *notes, Err *err) {
    const Language *chain[LANGUAGE_INHERIT_MAX], *up, *parent;
    Str parts[3], paths[LANGUAGE_INHERIT_MAX], texts[LANGUAGE_INHERIT_MAX], view;
    isize starts[LANGUAGE_INHERIT_MAX], n = 0, found = 0, total = 0, i, first_at = -1;
    TSQueryError error = TSQueryErrorNone, first_error = TSQueryErrorNone;
    isize dropped = 0;
    u32 error_at = 0;
    u8 *buf;

    *out = NULL;
    for (up = language; up; up = parent) {
        parent = NULL;
        if (n == LANGUAGE_INHERIT_MAX) {
            return ERR(err, CX_ERR_INVALID_ARG,
                       "%s: the languages it adds to are too many, or go in a circle",
                       language->name);
        }
        chain[n++] = up;
        if (up->inherits[0]) {
            parent = languages_by_name(l, str_from_cstr(up->inherits));
            if (!parent) {
                return ERR(err, CX_ERR_NOT_FOUND, "%s adds to %s, which celix does not know of",
                           up->name, up->inherits);
            }
        }
    }
    parts[0] = S("queries");
    parts[2] = file;
    for (i = n - 1; i >= 0; i--) {
        parts[1] = str_from_cstr(chain[i]->name);
        TRY(find_in_runtime(l, scratch, parts, 3, &paths[found]));
        if (paths[found].len == 0) continue;
        TRY(file_read_all(scratch, paths[found], QUERY_MAX_BYTES, &texts[found], err));
        total += texts[found].len + 1;
        found++;
    }
    if (found == 0) return CX_OK;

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
    }

    if (first_at >= 0) {
        isize piece = 0, line = 1;
        for (i = 0; i < found; i++) {
            if (starts[i] <= first_at) piece = i;
        }
        for (i = starts[piece]; i < first_at; i++) line += buf[i] == '\n';
        if (!*out) {
            return ERR(err, CX_ERR_INVALID_ARG, "%.*s, line %d: %s", (int)paths[piece].len,
                       (const char *)paths[piece].ptr, (int)line, query_error_name(first_error));
        }
        notes_add(notes, "%.*s: %d pattern%s left out, the first at line %d: %s",
                  (int)paths[piece].len, (const char *)paths[piece].ptr, (int)dropped,
                  dropped == 1 ? "" : "s", (int)line, query_error_name(first_error));
    }
    return CX_OK;
}

// Reads the text-object query, if the language has one, and works out
// which object and form each of its captures marks: "function.around",
// "parameter.inside". Captures by other names mark nothing.
static Status load_textobjects(Languages *l, Language *language, Arena *scratch, Notes *notes,
                               Err *err) {
    static const char *const NAMES[LANGUAGE_OBJECT_COUNT] = {"function", "class", "parameter",
                                                             "comment", "test"};
    u32 count, i;

    TRY(load_query(l, language, scratch, S("textobjects.scm"), &language->textobjects, notes, err));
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

// Reads the highlight query, if the language has one, and works out what
// each of its captures and predicates means. A predicate that is wrongly
// written makes its pattern match nothing, and is said in `notes`.
static Status load_highlights(Languages *l, Language *language, Arena *scratch, Notes *notes,
                              Err *err) {
    u32 i, p;

    TRY(load_query(l, language, scratch, S("highlights.scm"), &language->highlights, notes, err));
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
            Err reason = {0};
            Status st;
            if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
            st = add_predicate(l, language->highlights, steps + start, i - start,
                               &language->predicates[p], notes, &reason);
            start = i + 1;
            if (st == CX_OK) continue;
            if (st == CX_ERR_OOM) return st;
            {
                LanguagePredicate never = {0};
                never.kind = LANGUAGE_PREDICATE_NEVER;
                notes_add(notes, "highlights.scm: %s",
                          reason.msg[0] ? reason.msg : status_name(st));
                TRY(ARRAY_PUSH(&l->arena, &language->predicates[p], &never));
            }
        }
    }
    return CX_OK;
}

Status language_load(Languages *l, Language *language, Arena *scratch, Err *err) {
    static Status (*const QUERIES[])(Languages *, Language *, Arena *, Notes *, Err *) = {
        load_highlights, load_textobjects};
    ArenaMark mark = arena_mark(scratch);
    Notes notes = {0};
    Status st;
    usize q;

    if (language->state != LANGUAGE_UNLOADED) return CX_OK;
    st = ensure_arena(l);
    if (st == CX_OK) st = load_grammar(l, language, scratch, err);
    for (q = 0; st == CX_OK && language->grammar && q < ARRAY_COUNT(QUERIES); q++) {
        Err why = {0};
        st = QUERIES[q](l, language, scratch, &notes, &why);
        if (st != CX_OK && st != CX_ERR_OOM) {
            notes_add(&notes, "%s", why.msg[0] ? why.msg : status_name(st));
            st = CX_OK;
        }
    }
    if (st == CX_OK && notes.len > 0) {
        st = keep(l, (Str){(const u8 *)notes.text, (isize)notes.len}, &language->problems);
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        unload(language);
        language->state = LANGUAGE_BROKEN;
        return st;
    }
    language->state = language->grammar ? LANGUAGE_READY : LANGUAGE_MISSING;
    return CX_OK;
}
