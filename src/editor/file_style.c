#include "editor/file_style.h"

#include "core/editorconfig.h"
#include "core/path.h"
#include "core/str.h"
#include "core/utf8.h"
#include "platform/file.h"
#include "platform/os.h"

#define FILE_STYLE_FILES_MAX 64
#define FILE_STYLE_FILE_BYTES_MAX MB(1)
#define FILE_STYLE_NAME ".editorconfig"

static LanguageSwitch to_switch(i32 flag) {
    if (flag == EDITORCONFIG_FLAG_TRUE) return LANGUAGE_SWITCH_ON;
    return flag == EDITORCONFIG_FLAG_FALSE ? LANGUAGE_SWITCH_OFF : LANGUAGE_SWITCH_UNSET;
}

Status file_style_apply(Document *d, Arena *scratch, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Str texts[FILE_STYLE_FILES_MAX], files[FILE_STYLE_FILES_MAX], dirs[FILE_STYLE_FILES_MAX];
    EditorconfigProps props = {0};
    Status first = CX_OK;
    Str full, dir;
    isize count = 0, i;
    Status st = os_full_path(scratch, d->path, &full);

    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot place '%.*s' to look for %s: %s", (int)d->path.len,
                   (const char *)d->path.ptr, FILE_STYLE_NAME, status_name(st));
    }
    for (dir = path_dir(full); count < FILE_STYLE_FILES_MAX;) {
        Str file, parent;
        st = path_join(scratch, dir, S(FILE_STYLE_NAME), &file);
        if (st == CX_OK) {
            st = file_read_all(scratch, file, FILE_STYLE_FILE_BYTES_MAX, &texts[count], NULL);
        }
        if (st == CX_ERR_OOM) {
            arena_rewind(mark);
            return ERR(err, st, "out of memory reading %s files", FILE_STYLE_NAME);
        }
        if (st == CX_OK) {
            files[count] = file;
            dirs[count] = dir;
            if (editorconfig_is_root(texts[count++])) break;
        } else if (st != CX_ERR_NOT_FOUND && first == CX_OK) {
            first = ERR(err, st, "cannot read '%.*s': %s", (int)file.len, (const char *)file.ptr,
                        status_name(st));
        }
        parent = path_dir(dir);
        if (parent.len == dir.len) break;
        dir = parent;
    }

    for (i = count - 1; i >= 0; i--) {
        Str below;
        u8 *slashed;
        EditorconfigReport report;
        isize j;
        bool inside = path_relative(full, dirs[i], &below);
        ASSERT(inside);
        slashed = arena_push(scratch, (usize)below.len, 1);
        if (!slashed) {
            arena_rewind(mark);
            return ERR(err, CX_ERR_OOM, "out of memory reading %s files", FILE_STYLE_NAME);
        }
        for (j = 0; j < below.len; j++) slashed[j] = path_is_sep(below.ptr[j]) ? '/' : below.ptr[j];
        report = editorconfig_apply(texts[i], (Str){slashed, below.len}, &props);
        if (report.problems > 0 && first == CX_OK) {
            first = ERR(err, CX_ERR_INVALID_ARG, "%.*s line %d is not understood%s",
                        (int)files[i].len, (const char *)files[i].ptr,
                        (int)report.first_problem_line, report.problems > 1 ? " (and more)" : "");
        }
    }
    editorconfig_settle(&props);

    d->style_indent_known = props.indent_style == EDITORCONFIG_STYLE_TAB || props.indent_size > 0 ||
                            (props.indent_style == EDITORCONFIG_STYLE_SPACE && props.tab_width > 0);
    d->style_indent = props.indent_style == EDITORCONFIG_STYLE_TAB ? 0
                      : props.indent_size > 0                      ? props.indent_size
                                                                   : props.tab_width;
    d->style_tab_width = props.tab_width;
    d->style_final_newline = to_switch(props.insert_final_newline);
    d->style_trim_whitespace = to_switch(props.trim_trailing_whitespace);
    if (d->text.newlines == 0 && props.end_of_line == EDITORCONFIG_EOL_LF) {
        d->line_ending = TEXT_LINE_ENDING_LF;
    } else if (d->text.newlines == 0 && props.end_of_line == EDITORCONFIG_EOL_CRLF) {
        d->line_ending = TEXT_LINE_ENDING_CRLF;
    }
    if (d->encoding == ENCODING_UTF8 && props.charset == EDITORCONFIG_CHARSET_UTF8) d->bom = false;
    if (d->encoding == ENCODING_UTF8 && props.charset == EDITORCONFIG_CHARSET_UTF8_BOM) d->bom = true;
    arena_rewind(mark);
    return first;
}
