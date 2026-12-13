#include "editor/recent_files.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "platform/file.h"
#include "port/std_dir.h"

// The most the state file may hold: more is not a list of ours.
#define RECENT_FILE_MAX_BYTES MB(1)

#define RECENT_FILE_NAME "recent-files"

Status recent_files_keep(Editor *ed) {
    return std_dir_get(ed->perm, STD_DIR_DATA, &ed->recent.dir);
}

// Puts `path`, a full path, in the list at `at` and the rest after it, as
// far as the list holds. A path already in the list moves to the front. A
// path too long, or with a line break in it, is left out.
static Status recent_insert(Editor *ed, Str path, isize at) {
    RecentFiles *r = &ed->recent;
    isize found = -1, i, moved;
    if (path.len > RECENT_PATH_MAX || str_find(path, S("\n")) >= 0) return CX_OK;
    if (!r->entries) {
        r->entries = ARENA_ARRAY(ed->perm, RecentEntry, RECENT_FILES_MAX);
        if (!r->entries) return CX_ERR_OOM;
    }
    for (i = 0; i < r->count && found < 0; i++) {
        if (str_eq((Str){r->entries[i].bytes, r->entries[i].len}, path)) found = i;
    }
    if (found >= 0) {
        if (found < at) return CX_OK;
        moved = found - at;
    } else {
        if (at >= RECENT_FILES_MAX) return CX_OK;
        if (r->count < RECENT_FILES_MAX) r->count++;
        moved = r->count - 1 - at;
    }
    memmove(&r->entries[at + 1], &r->entries[at], (usize)moved * sizeof r->entries[0]);
    r->entries[at].len = path.len;
    memcpy(r->entries[at].bytes, path.ptr, (usize)path.len);
    return CX_OK;
}

Status recent_files_note(Editor *ed, Str path) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str full = path;
    Status st = CX_OK;
    if (!path_is_absolute(path) && ed->cwd.len > 0) st = path_join(ed->scratch, ed->cwd, path, &full);
    if (st == CX_OK && path_is_absolute(full)) {
        st = path_normalize(ed->scratch, full, &full);
        if (st == CX_OK) st = recent_insert(ed, full, 0);
        if (st == CX_OK) ed->recent.dirty = true;
    }
    arena_rewind(mark);
    return st;
}

// Appends what the state file has, after what is in the list. Does nothing
// if that was done, or if nothing is kept.
static Status recent_load(Editor *ed, Err *err) {
    RecentFiles *r = &ed->recent;
    ArenaMark mark;
    Str file = {0}, path, line;
    StrSplit lines;
    Status st;

    if (r->loaded || r->dir.len == 0) return CX_OK;
    r->loaded = true;
    mark = arena_mark(ed->scratch);
    st = path_join(ed->scratch, r->dir, S(RECENT_FILE_NAME), &path);
    if (st == CX_OK) st = file_read_all(ed->scratch, path, RECENT_FILE_MAX_BYTES, &file, err);
    if (st == CX_ERR_NOT_FOUND) st = CX_OK;
    lines = str_split(file, S("\n"));
    while (st == CX_OK && str_split_next(&lines, &line)) {
        line = str_trim(line);
        if (path_is_absolute(line)) st = recent_insert(ed, line, r->count);
    }
    arena_rewind(mark);
    return st;
}

Status recent_files_save(Editor *ed, Err *err) {
    RecentFiles *r = &ed->recent;
    ArenaMark mark;
    StrBuf out;
    Str path;
    isize i;
    Status st;

    if (r->dir.len == 0 || !r->dirty) return CX_OK;
    TRY(recent_load(ed, err));
    mark = arena_mark(ed->scratch);
    strbuf_init(&out, ed->scratch);
    for (i = 0; i < r->count; i++) {
        st = strbuf_append(&out, (Str){r->entries[i].bytes, r->entries[i].len});
        if (st == CX_OK) st = strbuf_append_byte(&out, '\n');
        if (st != CX_OK) {
            arena_rewind(mark);
            return ERR(err, st, "cannot make the list of recent files: %s", status_name(st));
        }
    }
    st = dir_create_all(ed->scratch, r->dir);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot make '%.*s': %s", (int)r->dir.len, (const char *)r->dir.ptr,
                 status_name(st));
    } else {
        st = path_join(ed->scratch, r->dir, S(RECENT_FILE_NAME), &path);
        if (st == CX_OK) st = file_write_replacing(ed->scratch, path, strbuf_str(&out), err);
    }
    if (st == CX_OK) r->dirty = false;
    arena_rewind(mark);
    return st;
}

static Status open_recent(Editor *ed, const PickerItem *item) {
    return editor_go_to_file(ed, item->text);
}

Status recent_files_picker_open(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Err err = {0};
    isize i;
    Status st = recent_load(ed, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "Recent files not read: %s", err.msg);
        return st;
    }
    TRY(picker_begin(&ed->picker, "Recent files", open_recent));
    for (i = 0; i < ed->recent.count; i++) {
        Str path = {ed->recent.entries[i].bytes, ed->recent.entries[i].len};
        if (file_exists(ed->scratch, path)) TRY(picker_add(&ed->picker, path, i));
    }
    return editor_open_picker(ed, "No recent files");
}
