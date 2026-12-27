#include "editor/languages_file.h"

#include <stdarg.h>
#include <stdio.h>
#include <tomlc17.h>

#include "core/path.h"
#include "core/strbuf.h"
#include "core/utf8.h"
#include "editor/editor.h"
#include "lsp/settings.h"
#include "platform/file.h"

// A list of languages longer than this is not a list of languages.
#define LANGUAGES_FILE_MAX_BYTES MB(4)

typedef struct Reader {
    Languages *languages;
    Arena *scratch;
    Str file;
    LanguagesFileReport *report;
} Reader;

// Counts a problem, and keeps the first.
static void problem(Reader *r, int line, const char *fmt, ...) PRINTF_LIKE(3, 4);

static void problem(Reader *r, int line, const char *fmt, ...) {
    char text[144];
    char name[64];
    isize shown;
    va_list ap;
    r->report->problems++;
    if (r->report->problems > 1) return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    // The end of the path is the part that tells files apart. Cut short,
    // it starts after a separator, and says it was cut.
    if (r->file.len <= (isize)sizeof name - 1) {
        shown = r->file.len;
        if (shown > 0) memcpy(name, r->file.ptr, (usize)shown);
    } else {
        Str tail = {r->file.ptr + r->file.len - ((isize)sizeof name - 4), (isize)sizeof name - 4};
        while (tail.len > 0 && !path_is_sep(tail.ptr[0])) {
            tail.ptr++;
            tail.len--;
        }
        if (tail.len == 0) tail = path_base(r->file); // one very long name: as much as fits
        if (tail.len > (isize)sizeof name - 4) tail.len = (isize)sizeof name - 4;
        memcpy(name, "...", 3);
        memcpy(name + 3, tail.ptr, (usize)tail.len);
        shown = 3 + tail.len;
    }
    name[shown] = 0;
    if (line > 0) {
        snprintf(r->report->first, sizeof r->report->first, "%s line %d: %s", name, line, text);
    } else {
        snprintf(r->report->first, sizeof r->report->first, "%s: %s", name, text);
    }
}

// A value that must be a string, if it is there at all. False, with the
// problem counted, if it is something else.
static bool read_string(Reader *r, Str language, Str key, toml_datum_t value, Str *out) {
    if (value.type == TOML_STRING) {
        *out = (Str){(const u8 *)value.u.str.ptr, value.u.str.len};
        return true;
    }
    problem(r, value.lineno, "[%.*s] %.*s must be a string", (int)language.len,
            (const char *)language.ptr, (int)key.len, (const char *)key.ptr);
    return false;
}

// file-types, file-names, shebangs: a list of words (extensions, file
// names, interpreters), kept in `out`, in scratch, as one string with a
// space between, since none has a space in it; an empty list leaves none.
// False, with the problem counted and `out` left as it was, if any is
// wrong.
static Status read_words(Reader *r, Str name, Str key, toml_datum_t value, Str *out, bool *out_ok) {
    StrBuf words;
    int k;
    *out_ok = true;
    if (value.type != TOML_ARRAY) {
        problem(r, value.lineno, "[%.*s] %.*s must be a list", (int)name.len,
                (const char *)name.ptr, (int)key.len, (const char *)key.ptr);
        *out_ok = false;
        return CX_OK;
    }
    strbuf_init(&words, r->scratch);
    for (k = 0; k < value.u.arr.size; k++) {
        toml_datum_t item = value.u.arr.elem[k];
        Str word = {(const u8 *)item.u.str.ptr, item.type == TOML_STRING ? item.u.str.len : 0};
        if (word.len == 0 || memchr(word.ptr, ' ', (usize)word.len)) {
            problem(r, item.lineno, "[%.*s] %.*s holds strings with no space in them",
                    (int)name.len, (const char *)name.ptr, (int)key.len, (const char *)key.ptr);
            *out_ok = false;
            continue;
        }
        if (words.len > 0) TRY(strbuf_append(&words, S(" ")));
        TRY(strbuf_append(&words, word));
    }
    if (*out_ok) *out = strbuf_str(&words);
    return CX_OK;
}

// indent: { tab-width = 4, unit = "    " }, each of them optional, and each
// one given taking the place of what `info` had. The unit is one tab or from
// 1 to EDITOR_INDENT_MAX spaces; the tab width is 1 to 16 columns. False,
// with the problem counted, otherwise.
static bool read_indent(Reader *r, Str name, toml_datum_t value, LanguageInfo *info) {
    LanguageIndent indent = info->indent;
    bool fine = value.type == TOML_TABLE;
    int k;
    for (k = 0; fine && k < value.u.tab.size; k++) {
        Str key = {(const u8 *)value.u.tab.key[k], value.u.tab.len[k]};
        toml_datum_t item = value.u.tab.value[k];
        if (str_eq(key, S("tab-width"))) {
            fine = item.type == TOML_INT64 && item.u.int64 >= 1 && item.u.int64 <= 16;
            if (fine) indent.tab_width = (i32)item.u.int64;
        } else if (str_eq(key, S("unit"))) {
            Str unit = {(const u8 *)item.u.str.ptr, item.type == TOML_STRING ? item.u.str.len : 0};
            bool tab = str_eq(unit, S("\t"));
            isize spaces = 0;
            while (!tab && spaces < unit.len && unit.ptr[spaces] == ' ') spaces++;
            fine = tab || (spaces >= 1 && spaces == unit.len && spaces <= EDITOR_INDENT_MAX);
            if (fine) {
                indent.unit = tab ? 0 : (i32)spaces;
                indent.unit_known = true;
            }
        } else {
            fine = false;
        }
    }
    if (!fine) {
        problem(r, value.lineno,
                "[%.*s] indent must be { tab-width = 4, unit = \"    \" }: a unit is a tab or "
                "up to 16 spaces",
                (int)name.len, (const char *)name.ptr);
        return false;
    }
    info->indent = indent;
    return true;
}

// language-server: one server, the program, then its arguments, each a
// string, the program not empty: ["clangd"]. language-servers (`several`): a
// list of up to LANGUAGE_SERVERS_NAMED_MAX of those. Either, as an empty
// list, leaves no server. Views into the TOML, in arrays in scratch.
static Status read_servers(Reader *r, Str name, bool several, toml_datum_t value,
                           LanguageInfo *info, bool *out_ok) {
    LanguageCommand *servers;
    int count = several && value.type == TOML_ARRAY ? value.u.arr.size : 1;
    bool fine = value.type == TOML_ARRAY && value.u.arr.size > 0;
    int c, k;
    *out_ok = false;
    if (value.type == TOML_ARRAY && value.u.arr.size == 0) {
        info->servers = NULL;
        info->server_count = 0;
        *out_ok = true;
        return CX_OK;
    }
    if (!several && !fine) {
        problem(r, value.lineno, "[%.*s] language-server must be a list: [\"clangd\"]",
                (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    fine = fine && count <= LANGUAGE_SERVERS_NAMED_MAX;
    servers = ARENA_ARRAY(r->scratch, LanguageCommand, count);
    if (!servers) return CX_ERR_OOM;
    for (c = 0; c < count && fine; c++) {
        toml_datum_t command = several ? value.u.arr.elem[c] : value;
        Str *args = NULL;
        fine = command.type == TOML_ARRAY && command.u.arr.size > 0;
        if (fine) {
            args = ARENA_ARRAY(r->scratch, Str, command.u.arr.size);
            if (!args) return CX_ERR_OOM;
        }
        for (k = 0; fine && k < command.u.arr.size; k++) {
            toml_datum_t item = command.u.arr.elem[k];
            fine = item.type == TOML_STRING && (k > 0 || item.u.str.len > 0);
            if (fine) args[k] = (Str){(const u8 *)item.u.str.ptr, item.u.str.len};
        }
        if (fine) servers[c] = (LanguageCommand){args, command.u.arr.size};
    }
    if (!fine && several) {
        problem(r, value.lineno,
                "[%.*s] language-servers is a list of up to %d servers, each the program and "
                "its arguments as strings: [[\"clangd\"], [\"efm-langserver\"]]",
                (int)name.len, (const char *)name.ptr, LANGUAGE_SERVERS_NAMED_MAX);
        return CX_OK;
    }
    if (!fine) {
        problem(r, value.lineno,
                "[%.*s] language-server is the program and its arguments, as strings: "
                "[\"clangd\"]",
                (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    info->servers = servers;
    info->server_count = count;
    *out_ok = true;
    return CX_OK;
}

// block-comment-tokens: { start = "/*", end = "*/" }, strings that are not
// empty, each one given taking the place of what `info` had; both must be
// there after. False, with the problem counted, otherwise.
static bool read_block_tokens(Reader *r, Str name, toml_datum_t value, LanguageInfo *info) {
    Str start = info->block_comment_start, end = info->block_comment_end;
    bool fine = value.type == TOML_TABLE;
    int k;
    for (k = 0; fine && k < value.u.tab.size; k++) {
        Str key = {(const u8 *)value.u.tab.key[k], value.u.tab.len[k]};
        toml_datum_t item = value.u.tab.value[k];
        Str *into = str_eq(key, S("start")) ? &start : str_eq(key, S("end")) ? &end : NULL;
        fine = into && item.type == TOML_STRING && item.u.str.len > 0;
        if (fine) *into = (Str){(const u8 *)item.u.str.ptr, item.u.str.len};
    }
    if (!fine || start.len == 0 || end.len == 0) {
        problem(r, value.lineno,
                "[%.*s] block-comment-tokens must be { start = \"/*\", end = \"*/\" }",
                (int)name.len, (const char *)name.ptr);
        return false;
    }
    info->block_comment_start = start;
    info->block_comment_end = end;
    return true;
}

// auto-pairs: a list of strings of two characters each, an opener and its
// closer: ["()", "[]", "\"\""], kept in `info`, in scratch. The list may be
// empty: the language has none. `*out_ok` is false, with the problem
// counted, otherwise.
static Status read_auto_pairs(Reader *r, Str name, toml_datum_t value, LanguageInfo *info,
                              bool *out_ok) {
    StrBuf pairs;
    int k;
    *out_ok = value.type == TOML_ARRAY;
    strbuf_init(&pairs, r->scratch);
    for (k = 0; *out_ok && k < value.u.arr.size; k++) {
        toml_datum_t item = value.u.arr.elem[k];
        Str pair = {(const u8 *)item.u.str.ptr, item.type == TOML_STRING ? item.u.str.len : 0};
        Utf8Decoded open = {0}, close = {0};
        if (pair.len > 0) open = utf8_decode(pair, 0);
        if (open.valid && open.len < pair.len) close = utf8_decode(pair, open.len);
        if (close.valid && open.len + close.len == pair.len) {
            TRY(strbuf_append(&pairs, pair));
        } else {
            *out_ok = false;
        }
    }
    if (!*out_ok) {
        problem(r, value.lineno,
                "[%.*s] auto-pairs is a list of strings of an opener and a closer: [\"()\"]",
                (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    info->auto_pairs = strbuf_str(&pairs);
    info->auto_pairs_set = true;
    return CX_OK;
}

// A name ends up in file names and in the name of a function: small
// letters, digits, - and _.
static bool is_language_name(Str name) {
    isize i;
    for (i = 0; i < name.len; i++) {
        u8 c = name.ptr[i];
        bool fine = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!fine) return false;
    }
    return true;
}

// queries: { source = "https://...", rev = "<commit>", path = "queries" }:
// where the queries are kept if not in the grammar's repository, each key
// given taking the place of what `info` had. `source` and `rev` are needed,
// there after; `path`, the directory of the "*.scm" files in the
// repository, is "queries" if not said. False, with the problem counted,
// otherwise.
static bool read_queries(Reader *r, Str name, toml_datum_t value, LanguageInfo *info) {
    Str source = info->queries_source, rev = info->queries_rev, path = info->queries_path;
    bool fine = value.type == TOML_TABLE;
    int k;
    for (k = 0; fine && k < value.u.tab.size; k++) {
        Str key = {(const u8 *)value.u.tab.key[k], value.u.tab.len[k]};
        toml_datum_t item = value.u.tab.value[k];
        Str *into = str_eq(key, S("source")) ? &source
                    : str_eq(key, S("rev"))  ? &rev
                    : str_eq(key, S("path")) ? &path
                                             : NULL;
        fine = into && item.type == TOML_STRING;
        if (fine) *into = (Str){(const u8 *)item.u.str.ptr, item.u.str.len};
    }
    if (!fine || source.len == 0 || rev.len == 0) {
        problem(r, value.lineno,
                "[%.*s] queries must be { source = \"https://...\", rev = \"<commit>\", "
                "path = \"queries\" }: source and rev are needed",
                (int)name.len, (const char *)name.ptr);
        return false;
    }
    info->queries_source = source;
    info->queries_rev = rev;
    info->queries_path = path;
    return true;
}

// One language: a table of what is said of it. A language known already
// (named in a file read before, as the user's file names one that came with
// celix) keeps what this table does not say: each field given takes the
// place of that field, and a table (indent, block-comment-tokens, queries,
// config) of the keys it gives. A table with a mistake in it changes
// nothing.
static Status read_language(Reader *r, Str name, toml_datum_t table) {
    const Language *known = languages_by_name(r->languages, name);
    LanguageInfo info = known ? language_info(known) : (LanguageInfo){0};
    bool ok = true;
    int i;

    if (table.type != TOML_TABLE) {
        problem(r, table.lineno, "'%.*s' must be a table: [%.*s]", (int)name.len,
                (const char *)name.ptr, (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    info.name = name;
    for (i = 0; i < table.u.tab.size; i++) {
        Str key = {(const u8 *)table.u.tab.key[i], table.u.tab.len[i]};
        toml_datum_t value = table.u.tab.value[i];
        bool fine = true;
        if (str_eq(key, S("source"))) {
            fine = read_string(r, name, key, value, &info.source);
        } else if (str_eq(key, S("rev"))) {
            fine = read_string(r, name, key, value, &info.rev);
        } else if (str_eq(key, S("path"))) {
            fine = read_string(r, name, key, value, &info.path);
        } else if (str_eq(key, S("queries"))) {
            fine = read_queries(r, name, value, &info);
        } else if (str_eq(key, S("file-types"))) {
            TRY(read_words(r, name, key, value, &info.file_types, &fine));
        } else if (str_eq(key, S("file-names"))) {
            TRY(read_words(r, name, key, value, &info.file_names, &fine));
        } else if (str_eq(key, S("shebangs"))) {
            TRY(read_words(r, name, key, value, &info.shebangs, &fine));
        } else if (str_eq(key, S("language-id"))) {
            fine = read_string(r, name, key, value, &info.id);
            if (fine && info.id.len == 0) {
                problem(r, value.lineno, "[%.*s] language-id must not be empty", (int)name.len,
                        (const char *)name.ptr);
                fine = false;
            }
        } else if (str_eq(key, S("indent"))) {
            fine = read_indent(r, name, value, &info);
        } else if (str_eq(key, S("format-on-save")) || str_eq(key, S("insert-final-newline")) ||
                   str_eq(key, S("trim-trailing-whitespace"))) {
            LanguageSwitch *into = str_eq(key, S("format-on-save")) ? &info.format_on_save
                                   : str_eq(key, S("insert-final-newline"))
                                       ? &info.insert_final_newline
                                       : &info.trim_trailing_whitespace;
            fine = value.type == TOML_BOOLEAN;
            if (fine) {
                *into = value.u.boolean ? LANGUAGE_SWITCH_ON : LANGUAGE_SWITCH_OFF;
            } else {
                problem(r, value.lineno, "[%.*s] %.*s must be true or false", (int)name.len,
                        (const char *)name.ptr, (int)key.len, (const char *)key.ptr);
            }
        } else if (str_eq(key, S("language-server")) || str_eq(key, S("language-servers"))) {
            TRY(read_servers(r, name, str_eq(key, S("language-servers")), value, &info, &fine));
        } else if (str_eq(key, S("config"))) {
            Status made = value.type == TOML_TABLE
                              ? lsp_settings_from_toml(r->scratch, info.config, value, &info.config)
                              : CX_ERR_INVALID_ARG;
            if (made == CX_ERR_OOM) return made;
            fine = made == CX_OK;
            if (!fine) {
                problem(r, value.lineno,
                        "[%.*s.config] must be a table of settings, with no dates or times",
                        (int)name.len, (const char *)name.ptr);
            }
        } else if (str_eq(key, S("timeout"))) {
            fine = value.type == TOML_INT64 && value.u.int64 >= 1 &&
                   value.u.int64 <= LANGUAGE_SERVER_TIMEOUT_MAX_S;
            if (fine) {
                info.server_timeout_s = (i32)value.u.int64;
            } else {
                problem(r, value.lineno,
                        "[%.*s] timeout is the seconds the language server has, from 1 to %d",
                        (int)name.len, (const char *)name.ptr, LANGUAGE_SERVER_TIMEOUT_MAX_S);
            }
        } else if (str_eq(key, S("comment-token"))) {
            fine = read_string(r, name, key, value, &info.comment_token);
            if (fine && info.comment_token.len == 0) {
                problem(r, value.lineno, "[%.*s] comment-token must not be empty", (int)name.len,
                        (const char *)name.ptr);
                fine = false;
            }
        } else if (str_eq(key, S("auto-pairs"))) {
            TRY(read_auto_pairs(r, name, value, &info, &fine));
        } else if (str_eq(key, S("block-comment-tokens"))) {
            fine = read_block_tokens(r, name, value, &info);
        } else {
            problem(r, value.lineno, "[%.*s] has nothing called '%.*s'", (int)name.len,
                    (const char *)name.ptr, (int)key.len, (const char *)key.ptr);
            fine = false;
        }
        ok = ok && fine;
    }
    if (!is_language_name(name)) {
        problem(r, table.lineno,
                "'%.*s' is not a name for a language: small letters, digits, - and _",
                (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    if (!ok) return CX_OK;
    return languages_add(r->languages, &info);
}

Status languages_file_apply(Languages *l, Arena *scratch, Str file, Str toml,
                            LanguagesFileReport *report) {
    Reader r = {l, scratch, file, report};
    ArenaMark mark = arena_mark(scratch);
    toml_result_t parsed;
    Status st = CX_OK;
    int i;

    if (toml.len > INT32_MAX) {
        problem(&r, 0, "the file is too large");
        return CX_OK;
    }
    parsed = toml_parse((const char *)toml.ptr, (int)toml.len);
    if (!parsed.ok) {
        problem(&r, 0, "%s", parsed.errmsg);
        toml_free(parsed);
        return CX_OK;
    }
    for (i = 0; i < parsed.toptab.u.tab.size && st == CX_OK; i++) {
        Str name = {(const u8 *)parsed.toptab.u.tab.key[i], parsed.toptab.u.tab.len[i]};
        st = read_language(&r, name, parsed.toptab.u.tab.value[i]);
        if (st == CX_ERR_OVERFLOW) {
            problem(&r, 0, "more languages than celix has room for");
            st = CX_OK;
            break;
        }
    }
    toml_free(parsed);
    arena_rewind(mark);
    return st;
}

Status languages_file_load(Languages *l, Arena *scratch, LanguagesFileReport *report) {
    ArenaMark mark = arena_mark(scratch);
    bool any = false;
    Status st = CX_OK;
    isize d;

    // From the last place searched to the first, so that the first has
    // the last word.
    for (d = l->runtime_dir_count - 1; d >= 0 && st == CX_OK; d--) {
        Str path, text;
        Err err = {0};
        st = path_join(scratch, l->runtime_dirs[d], S("languages.toml"), &path);
        if (st != CX_OK || !file_exists(scratch, path)) continue;
        st = file_read_all(scratch, path, LANGUAGES_FILE_MAX_BYTES, &text, &err);
        if (st != CX_OK) {
            // There, and not readable: said, and the others still count.
            Reader r = {l, scratch, path, report};
            problem(&r, 0, "%s", err.msg[0] ? err.msg : status_name(st));
            st = CX_OK;
            continue;
        }
        any = true;
        st = languages_file_apply(l, scratch, path, text, report);
    }
    if (st == CX_OK && !any && report->problems == 0) {
        report->problems = 1;
        snprintf(report->first, sizeof report->first,
                 "no languages.toml in any runtime directory: no language is known");
    }
    arena_rewind(mark);
    return st;
}
