#include "editor/goto_file.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/editor.h"
#include "platform/file.h"
#include "platform/os.h"

Status goto_file_open(Editor *ed, GotoFileWhere where) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    Str buffer_dir = path_dir(ed->doc->path);
    Str *found = ARENA_ARRAY(ed->scratch, Str, sel->len);
    Str home;
    StrBuf missing;
    isize i, opened = 0;

    if (!found) return CX_ERR_OOM;
    if (os_home_dir(ed->scratch, &home) != CX_OK) home = (Str){0};
    strbuf_init(&missing, ed->scratch);
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        Str path, candidate = {0};
        bool exists = false;

        if (to <= text_next_grapheme(text, from)) {
            isize line_start = text_line_start(text, from), line_end = text_line_end(text, from);
            Str line;
            TRY(rope_copy_str(ed->scratch, text, line_start, line_end, &line));
            path = from < line_end ? path_around(line, from - line_start) : (Str){0};
        } else {
            TRY(rope_copy_str(ed->scratch, text, from, to, &path));
            path = str_trim(path);
        }
        if (path.len == 0) continue;
        TRY(path_expand_home(ed->scratch, path, home, &path));
        if (!path_is_absolute(path) && buffer_dir.len > 0) {
            TRY(path_join(ed->scratch, buffer_dir, path, &candidate));
            TRY(path_normalize(ed->scratch, candidate, &candidate));
            exists = file_exists(ed->scratch, candidate);
        }
        if (!exists) {
            candidate = path;
            exists = file_exists(ed->scratch, candidate);
        }
        if (exists) {
            found[opened++] = candidate;
        } else {
            if (missing.len > 0) TRY(strbuf_append(&missing, S(", ")));
            TRY(strbuf_append(&missing, path));
        }
    }
    for (i = 0; i < opened; i++) {
        if (where == GOTO_FILE_HERE) {
            TRY(editor_go_to_file(ed, found[i]));
        } else {
            TRY(editor_split_go_to_file(ed, where == GOTO_FILE_BESIDE, found[i]));
        }
    }
    if (missing.len > 0) {
        editor_message(ed, true, "No such file: '%.*s'", (int)missing.len,
                       (const char *)missing.ptr);
    } else if (opened == 0) {
        editor_message(ed, true, "No path under the cursor");
    }
    return CX_OK;
}
