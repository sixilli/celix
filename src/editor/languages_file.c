#include "editor/languages_file.h"

#include <stdarg.h>
#include <stdio.h>
#include <tomlc17.h>

#include "core/path.h"
#include "core/strbuf.h"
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

// file-types: a list of extensions, kept as one string with a space
// between, since an extension has no space in it. False, with the problem
// counted, if any is wrong.
static Status read_file_types(Reader *r, Str name, toml_datum_t value, StrBuf *types,
                              bool *out_ok) {
    int k;
    *out_ok = true;
    if (value.type != TOML_ARRAY) {
        problem(r, value.lineno, "[%.*s] file-types must be a list", (int)name.len,
                (const char *)name.ptr);
        *out_ok = false;
        return CX_OK;
    }
    for (k = 0; k < value.u.arr.size; k++) {
        toml_datum_t item = value.u.arr.elem[k];
        Str type = {(const u8 *)item.u.str.ptr, item.type == TOML_STRING ? item.u.str.len : 0};
        if (type.len == 0 || memchr(type.ptr, ' ', (usize)type.len)) {
            problem(r, item.lineno, "[%.*s] file-types holds extensions: \"rs\", \"py\"",
                    (int)name.len, (const char *)name.ptr);
            *out_ok = false;
            continue;
        }
        if (types->len > 0) TRY(strbuf_append(types, S(" ")));
        TRY(strbuf_append(types, type));
    }
    return CX_OK;
}

// language-server: the program, then its arguments, each a string, the
// program not empty. Views into the TOML, in an array in scratch.
static Status read_server(Reader *r, Str name, toml_datum_t value, LanguageInfo *info,
                          bool *out_ok) {
    Str *server;
    bool fine = true;
    int k;
    *out_ok = false;
    if (value.type != TOML_ARRAY || value.u.arr.size == 0) {
        problem(r, value.lineno, "[%.*s] language-server must be a list: [\"clangd\"]",
                (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    server = ARENA_ARRAY(r->scratch, Str, value.u.arr.size);
    if (!server) return CX_ERR_OOM;
    for (k = 0; k < value.u.arr.size && fine; k++) {
        toml_datum_t item = value.u.arr.elem[k];
        fine = item.type == TOML_STRING && (k > 0 || item.u.str.len > 0);
        if (fine) server[k] = (Str){(const u8 *)item.u.str.ptr, item.u.str.len};
    }
    if (!fine) {
        problem(r, value.lineno,
                "[%.*s] language-server is the program and its arguments, as strings: "
                "[\"clangd\"]",
                (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    info->server = server;
    info->server_count = value.u.arr.size;
    *out_ok = true;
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

// One language: a table of what is said of it.
static Status read_language(Reader *r, Str name, toml_datum_t table) {
    LanguageInfo info = {0};
    StrBuf types;
    bool ok = true;
    int i;

    if (table.type != TOML_TABLE) {
        problem(r, table.lineno, "'%.*s' must be a table: [%.*s]", (int)name.len,
                (const char *)name.ptr, (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    info.name = name;
    strbuf_init(&types, r->scratch);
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
        } else if (str_eq(key, S("inherits"))) {
            fine = read_string(r, name, key, value, &info.inherits);
        } else if (str_eq(key, S("file-types"))) {
            TRY(read_file_types(r, name, value, &types, &fine));
        } else if (str_eq(key, S("language-server"))) {
            TRY(read_server(r, name, value, &info, &fine));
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
    info.file_types = strbuf_str(&types);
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
