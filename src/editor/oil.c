#include "editor/oil.h"

#include "core/array.h"
#include "core/changeset.h"
#include "core/decoration.h"
#include "core/grapheme.h"
#include "core/num.h"
#include "core/path.h"
#include "core/rope.h"
#include "core/selection.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/transaction.h"
#include "editor/command.h"
#include "editor/cursor.h"
#include "editor/editor.h"
#include "editor/explorer.h"
#include "editor/keymap.h"
#include "editor/language_servers.h"
#include "editor/popup.h"
#include "editor/theme.h"
#include "platform/file.h"
#include "platform/os.h"

// Memory reserved per oil buffer for its directory path, entry snapshot and spans.
#define OIL_ARENA_BYTES MB(16)
// Maximum entries counted for a single-directory delete confirmation message.
#define OIL_DELETE_COUNT_MAX 10000

// ---------------------------------------------------------------------------
// Predicates and small helpers
// ---------------------------------------------------------------------------

bool oil_is_buffer(const Buffer *b) {
    return b != NULL && b->oil.dir.len > 0;
}

bool oil_focused(const Editor *ed) {
    return oil_is_buffer(ed->buffer) && ed->mode == MODE_NORMAL;
}

void oil_buffer_destroy(Document *doc, OilBuffer *oil) {
    if (oil->spans_parked) {
        document_forget_spans(doc, &oil->spans);
        oil->spans_parked = false;
    }
    if (oil->arena.base) arena_destroy(&oil->arena);
    *oil = (OilBuffer){0};
}

static bool name_eq(Str a, Str b) {
    return CX_BACKSLASH_IS_SEP ? str_eq_ascii_case(a, b) : str_eq(a, b);
}

static Status said(Editor *ed, Status st, const Err *err) {
    if (st != CX_OK) {
        editor_message(ed, true, "%s", (err && err->msg[0]) ? err->msg : status_name(st));
    }
    return st;
}

static isize buffer_window_count(const Editor *ed, const Buffer *b) {
    isize i, count = 0;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i]->buffer == b) count++;
    }
    return count;
}

static bool can_reuse_oil(const Editor *ed, const Buffer *b) {
    return oil_is_buffer(b) && !document_is_modified(&b->doc) && buffer_window_count(ed, b) <= 1;
}

static bool is_untouched_scratch(const Editor *ed, const Buffer *b) {
    return b != NULL && b->doc.path.len == 0 && !oil_is_buffer(b) && b->doc.text.len == 0 &&
           !document_is_modified(&b->doc) && buffer_window_count(ed, b) <= 1;
}

// Resolves `dir` (~ expanded, joined with ed->cwd if relative, normalized) into `a`.
static Status resolve_dir(const Editor *ed, Arena *a, Str dir, Str *out, Err *err) {
    Str expanded = {0};
    *out = (Str){0};
    TRY(path_expand_home(a, dir, ed->home, &expanded));
    if (!path_is_absolute(expanded)) {
        if (ed->cwd.len == 0) {
            return ERR(err, CX_ERR_NOT_FOUND, "the working directory is not known");
        }
        TRY(path_join(a, ed->cwd, expanded, &expanded));
    }
    return path_normalize(a, expanded, out);
}

// Parent of normalized full directory path `cur`; empty `*out` if already at root.
static Status parent_dir_of(Arena *a, Str cur, Str *out) {
    Str parent;
    *out = (Str){0};
    if (CX_BACKSLASH_IS_SEP && cur.len == 3 && cur.ptr[1] == ':' && path_is_sep(cur.ptr[2])) {
        return CX_OK;
    }
    parent = path_dir(cur);
    if (parent.len == 0 || str_eq(parent, cur)) return CX_OK;
    if (CX_BACKSLASH_IS_SEP && parent.len == 2 && parent.ptr[1] == ':') {
        static const u8 SEP[1] = {CX_DIR_SEP};
        return str_concat(a, parent, (Str){SEP, 1}, out);
    }
    *out = parent;
    return CX_OK;
}

static int by_kind_and_name(const void *a, const void *b, void *ctx) {
    const OilEntry *x = a;
    const OilEntry *y = b;
    (void)ctx;
    if (x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
    return str_compare(x->name, y->name);
}

// Validates that `raw` (already trimmed and stripped of trailing separators) is a
// relative path with no '.' or '..' component that stays strictly inside `base_dir`.
static Status validate_entry_path(Arena *a, Str base_dir, Str raw, Str *out_rel, Str *out_full,
                                  Err *err) {
    isize at = 0;
    Str full = {0}, rel = {0};
    *out_rel = (Str){0};
    *out_full = (Str){0};
    if (raw.len == 0) {
        return ERR(err, CX_ERR_INVALID_ARG, "empty entry path");
    }
    if (path_is_absolute(raw)) {
        return ERR(err, CX_ERR_INVALID_ARG, "absolute paths are not allowed: '%.*s'",
                   (int)raw.len, (const char *)raw.ptr);
    }
    while (at < raw.len) {
        isize end = at;
        Str part;
        while (end < raw.len && !path_is_sep(raw.ptr[end])) end++;
        part = (Str){raw.ptr + at, end - at};
        if (str_eq(part, S(".")) || str_eq(part, S(".."))) {
            return ERR(err, CX_ERR_INVALID_ARG, "path '%.*s' cannot contain '.' or '..'",
                       (int)raw.len, (const char *)raw.ptr);
        }
        at = end + 1;
    }
    TRY(path_join(a, base_dir, raw, &full));
    TRY(path_normalize(a, full, &full));
    if (!path_relative(full, base_dir, &rel) || rel.len == 0 || str_eq(rel, S("."))) {
        return ERR(err, CX_ERR_INVALID_ARG, "path '%.*s' escapes the directory", (int)raw.len,
                   (const char *)raw.ptr);
    }
    *out_rel = rel;
    *out_full = full;
    return CX_OK;
}

// Trimmed text of the primary cursor's line in `b`, without trailing separators.
static Status current_line_entry(const Buffer *b, Arena *a, Str *out) {
    Rope text = b->doc.text;
    isize pos = cursor_pos(text, selection_primary(&b->doc.selection));
    isize ls = text_line_start(text, pos);
    isize le = text_line_end(text, pos);
    Str line = {0};
    *out = (Str){0};
    TRY(rope_copy_str(a, text, ls, le, &line));
    line = str_trim(line);
    while (line.len > 0 && path_is_sep(line.ptr[line.len - 1])) line.len--;
    *out = line;
    return CX_OK;
}

static Status set_cursor_at(Editor *ed, Buffer *b, isize byte_pos) {
    Range r = range_point(byte_pos);
    Selection sel = {0};
    if (b != ed->buffer || ed->mode != MODE_INSERT) r = cursor_widen(b->doc.text, r);
    TRY(selection_from_ranges(ed->scratch, &r, 1, 0, &sel));
    return document_set_selection(&b->doc, &sel);
}

// Moves `b`'s cursor to the first line whose entry name matches `focus_name`, if any.
static Status focus_entry_in_text(Editor *ed, Buffer *b, Str focus_name) {
    Rope text = b->doc.text;
    isize lines = rope_line_count(text);
    isize ln;
    if (focus_name.len == 0) return CX_OK;
    for (ln = 0; ln < lines; ln++) {
        ArenaMark mark = arena_mark(ed->scratch);
        isize ls = rope_line_to_byte(text, ln);
        isize le = text_line_end(text, ls);
        Str line = {0};
        Status st = rope_copy_str(ed->scratch, text, ls, le, &line);
        if (st != CX_OK) {
            arena_rewind(mark);
            return st;
        }
        line = str_trim(line);
        while (line.len > 0 && path_is_sep(line.ptr[line.len - 1])) line.len--;
        if (name_eq(line, focus_name)) {
            arena_rewind(mark);
            return set_cursor_at(ed, b, ls);
        }
        arena_rewind(mark);
    }
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Decorations and listing
// ---------------------------------------------------------------------------

static Status apply_decorations(Editor *ed, Buffer *b) {
    u8 dir_style;
    isize i;
    if (ed->oil_ns < 0) ed->oil_ns = editor_decoration_namespace(ed);
    decoration_clear(&b->doc.decorations, ed->oil_ns);
    dir_style = theme_scope_for(&ed->theme, S("function"));
    if (dir_style == 0) return CX_OK;
    for (i = 0; i < b->oil.entry_count; i++) {
        DocumentSpan sp;
        Decoration d = {0};
        if (!b->oil.entries[i].is_dir) continue;
        sp = b->oil.spans.items[i];
        if (sp.to <= sp.from || sp.from < 0 || sp.to > b->doc.text.len) continue;
        d.from = sp.from;
        d.to = sp.to;
        d.ns = ed->oil_ns;
        d.kind = (u8)DECORATION_STYLE;
        d.style = dir_style;
        TRY(decoration_add(&b->doc.decorations, &d, b->doc.text.len));
    }
    return CX_OK;
}

void oil_theme_changed(Editor *ed) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        if (!oil_is_buffer(ed->buffers[i])) continue;
        // Best effort: missing highlight style does not stop a theme change.
        Status ignored = apply_decorations(ed, ed->buffers[i]);
        (void)ignored;
    }
}

// Lists `full_dir` into `b`, replacing its document text and snapshot.
// If `focus_name` is non-empty and matches an entry, places the cursor on it;
// otherwise if `fallback_line >= 0` and entries exist, clamps to that line.
static Status populate_oil_buffer(Editor *ed, Buffer *b, Str full_dir, Str focus_name,
                                  isize fallback_line, Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str dir_copy = {0}, focus_copy = {0};
    DirList list = {0};
    OilEntry *filtered = NULL;
    isize count = 0, i;
    isize *line_starts = NULL, *line_ends = NULL;
    StrBuf text;
    Str buf_text;
    isize focus_byte = 0;
    bool focused = false;
    Transaction tr = {0};
    Status st = CX_OK;

    // Copy inputs out of b->oil.arena before it may be reset.
    st = str_copy(ed->scratch, full_dir, &dir_copy);
    if (st == CX_OK && focus_name.len > 0) st = str_copy(ed->scratch, focus_name, &focus_copy);
    if (st == CX_OK) st = dir_read(ed->scratch, dir_copy, &list, err);
    if (st != CX_OK) goto done;

    if (list.len > 0) {
        filtered = ARENA_ARRAY(ed->scratch, OilEntry, list.len);
        if (!filtered) {
            st = ERR(err, CX_ERR_OOM, "out of memory listing directory");
            goto done;
        }
    }
    for (i = 0; i < list.len; i++) {
        const DirEntry *e = &list.items[i];
        bool is_dir = e->is_dir;
        if (!b->oil.show_hidden && e->name.len > 0 && e->name.ptr[0] == '.') continue;
        if (e->is_link) {
            ArenaMark link_mark = arena_mark(ed->scratch);
            FileStat stat = {0};
            Str child_path = {0};
            if (path_join(ed->scratch, dir_copy, e->name, &child_path) == CX_OK &&
                file_stat(ed->scratch, child_path, &stat) == CX_OK && stat.is_dir) {
                is_dir = true;
            }
            arena_rewind(link_mark);
        }
        filtered[count++] = (OilEntry){e->name, is_dir, e->is_link};
    }
    if (count > 1) sort_array(filtered, count, sizeof filtered[0], by_kind_and_name, NULL);

    strbuf_init(&text, ed->scratch);
    if (count > 0) {
        line_starts = ARENA_ARRAY(ed->scratch, isize, count);
        line_ends = ARENA_ARRAY(ed->scratch, isize, count);
        if (!line_starts || !line_ends) {
            st = ERR(err, CX_ERR_OOM, "out of memory building directory listing");
            goto done;
        }
    }
    for (i = 0; i < count; i++) {
        line_starts[i] = text.len;
        st = strbuf_append(&text, filtered[i].name);
        if (st == CX_OK && filtered[i].is_dir) st = strbuf_append_byte(&text, '/');
        line_ends[i] = text.len;
        if (st == CX_OK) st = strbuf_append_byte(&text, '\n');
        if (st != CX_OK) {
            st = ERR(err, st, "out of memory building directory listing");
            goto done;
        }
        if (!focused && focus_copy.len > 0 && name_eq(filtered[i].name, focus_copy)) {
            focus_byte = line_starts[i];
            focused = true;
        }
    }
    if (!focused && fallback_line >= 0 && count > 0) {
        focus_byte = line_starts[num_clamp(fallback_line, 0, count - 1)];
    }
    buf_text = strbuf_str(&text);

    if (!b->oil.arena.base) {
        st = arena_init(&b->oil.arena, OIL_ARENA_BYTES);
        if (st != CX_OK) {
            st = ERR(err, st, "cannot reserve memory for directory buffer");
            goto done;
        }
    }

    if (b->oil.spans_parked) {
        document_forget_spans(&b->doc, &b->oil.spans);
        b->oil.spans_parked = false;
    }

    // Replace document text and reset history cleanly so the listing is the base state.
    if (b->doc.text.len > 0) st = changeset_delete(ed->scratch, &tr.changes, b->doc.text.len);
    if (st == CX_OK && buf_text.len > 0) st = changeset_insert(ed->scratch, &tr.changes, buf_text);
    if (st == CX_OK && (b->doc.text.len > 0 || buf_text.len > 0)) {
        st = selection_point(ed->scratch, focus_byte, &tr.selection);
        if (st == CX_OK) st = document_apply(&b->doc, &tr);
    }
    if (st == CX_OK) {
        b->doc.line_ending = TEXT_LINE_ENDING_LF;
        st = document_commit(&b->doc, ed->now_ms);
    }
    if (st == CX_OK) st = document_forget_history(&b->doc, ed->now_ms);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot update directory buffer: %s", status_name(st));
        goto done;
    }
    b->doc.saved_revision = b->doc.history.current;
    b->history_drops_told = b->doc.history_drops;

    // Populate OilBuffer metadata and spans in its own arena.
    arena_reset(&b->oil.arena);
    b->oil.dir = (Str){0};
    b->oil.display_dir = (Str){0};
    b->oil.entries = NULL;
    b->oil.entry_count = 0;
    b->oil.spans = (DocumentSpans){0};

    st = str_copy(&b->oil.arena, dir_copy, &b->oil.dir);
    if (st == CX_OK) {
        if (dir_copy.len > 0 && path_is_sep(dir_copy.ptr[dir_copy.len - 1])) {
            st = str_copy(&b->oil.arena, dir_copy, &b->oil.display_dir);
        } else {
            static const u8 SEP[1] = {CX_DIR_SEP};
            st = str_concat(&b->oil.arena, dir_copy, (Str){SEP, 1}, &b->oil.display_dir);
        }
    }
    if (st == CX_OK && count > 0) {
        b->oil.entries = ARENA_ARRAY(&b->oil.arena, OilEntry, count);
        b->oil.spans.items = ARENA_ARRAY(&b->oil.arena, DocumentSpan, count);
        if (!b->oil.entries || !b->oil.spans.items) st = CX_ERR_OOM;
    }
    for (i = 0; st == CX_OK && i < count; i++) {
        b->oil.entries[i].is_dir = filtered[i].is_dir;
        b->oil.entries[i].is_link = filtered[i].is_link;
        st = str_copy(&b->oil.arena, filtered[i].name, &b->oil.entries[i].name);
        b->oil.spans.items[i] = (DocumentSpan){line_starts[i], line_ends[i], false};
    }
    if (st != CX_OK) {
        st = ERR(err, st, "out of memory storing directory snapshot");
        goto done;
    }
    b->oil.entry_count = count;
    b->oil.spans.count = count;
    document_park_spans(&b->doc, &b->oil.spans);
    b->oil.spans_parked = true;

    st = set_cursor_at(ed, b, focus_byte);
    if (st == CX_OK) st = apply_decorations(ed, b);
    if (st != CX_OK) st = ERR(err, st, "cannot finish directory buffer: %s", status_name(st));

done:
    arena_rewind(mark);
    return st;
}

// ---------------------------------------------------------------------------
// Public open / reload / focus
// ---------------------------------------------------------------------------

Status oil_reload(Editor *ed, Buffer *b, Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str focus = {0};
    isize line = 0;
    Status st;
    if (!oil_is_buffer(b)) {
        arena_rewind(mark);
        return ERR(err, CX_ERR_INVALID_ARG, "not a directory buffer");
    }
    line = rope_byte_to_line(b->doc.text,
                             cursor_pos(b->doc.text, selection_primary(&b->doc.selection)));
    st = current_line_entry(b, ed->scratch, &focus);
    if (st == CX_OK) st = populate_oil_buffer(ed, b, b->oil.dir, focus, line, err);
    arena_rewind(mark);
    return st;
}

void oil_focus_gained(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        if (!oil_is_buffer(b) || document_is_modified(&b->doc)) continue;
        // Silently ignore directories removed or unreadable while unfocused.
        Status ignored = oil_reload(ed, b, NULL);
        (void)ignored;
    }
    arena_rewind(mark);
}

Status oil_open_dir(Editor *ed, Str dir, Str focus_name, Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str full_dir = {0}, focus_copy = {0};
    Buffer *existing = NULL, *cur = ed->buffer;
    isize i;
    Status st = CX_OK;

    if (focus_name.len > 0) {
        st = str_copy(ed->scratch, focus_name, &focus_copy);
        if (st != CX_OK) goto done;
    }
    st = resolve_dir(ed, ed->scratch, dir, &full_dir, err);
    if (st != CX_OK) goto done;
    if (!dir_exists(ed->scratch, full_dir)) {
        st = ERR(err, CX_ERR_NOT_FOUND, "'%.*s' is not a directory", (int)full_dir.len,
                 (const char *)full_dir.ptr);
        goto done;
    }

    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        if (!oil_is_buffer(b)) continue;
        if (str_eq(b->oil.dir, full_dir) || file_same(ed->scratch, b->oil.dir, full_dir)) {
            existing = b;
            break;
        }
    }

    if (existing) {
        Buffer *prev_last = ed->window->last_buffer;
        bool close_cur = cur && cur != existing && can_reuse_oil(ed, cur);
        st = editor_show_buffer(ed, existing);
        if (st != CX_OK) goto done;
        if (close_cur) {
            st = editor_close_buffer(ed, cur);
            if (st != CX_OK) goto done;
            ed->window->last_buffer = (prev_last && prev_last != cur && prev_last != existing)
                                          ? prev_last
                                          : NULL;
        }
        if (!document_is_modified(&existing->doc)) {
            st = populate_oil_buffer(ed, existing, existing->oil.dir, focus_copy, -1, err);
        } else if (focus_copy.len > 0) {
            st = focus_entry_in_text(ed, existing, focus_copy);
        }
        goto done;
    }

    if (cur && can_reuse_oil(ed, cur)) {
        st = populate_oil_buffer(ed, cur, full_dir, focus_copy, -1, err);
        if (st == CX_OK) {
            ed->view->top_line = 0;
            ed->view->top_offset = 0;
            ed->view->left_column = 0;
            ed->view->known = false;
        }
        goto done;
    }

    {
        Buffer *replaced = is_untouched_scratch(ed, cur) ? cur : NULL;
        Buffer *last_before = ed->window->last_buffer;
        Buffer *nb;
        st = editor_new_buffer(ed);
        if (st != CX_OK) {
            st = ERR(err, st, "cannot open directory buffer: %s", status_name(st));
            goto done;
        }
        nb = ed->buffer;
        st = populate_oil_buffer(ed, nb, full_dir, focus_copy, -1, err);
        if (st != CX_OK) {
            // Undo the new buffer and put the previous one back.
            if (cur) {
                Status show_st = editor_show_buffer(ed, cur);
                (void)show_st;
            }
            {
                Status close_st = editor_close_buffer(ed, nb);
                (void)close_st;
            }
            if (ed->buffer == cur) ed->window->last_buffer = last_before;
            goto done;
        }
        if (replaced) {
            st = editor_close_buffer(ed, replaced);
            if (st == CX_OK) {
                ed->window->last_buffer = (last_before && last_before != replaced &&
                                           last_before != nb)
                                              ? last_before
                                              : NULL;
            }
        }
    }

done:
    arena_rewind(mark);
    return st;
}

// ---------------------------------------------------------------------------
// Navigation commands
// ---------------------------------------------------------------------------

Status oil_parent(const CommandContext *cc) {
    Editor *ed = cc->ed;
    ArenaMark mark = arena_mark(ed->scratch);
    Err err = {0};
    Status st = CX_OK;

    if (ed->mode == MODE_SELECT) {
        ed->mode = MODE_NORMAL;
        ed->key_state = 0;
        ed->pending_count = 0;
    }

    if (!oil_is_buffer(ed->buffer)) {
        Str target_dir = {0}, focus = {0};
        if (ed->doc->path.len > 0) {
            Str full = {0};
            st = resolve_dir(ed, ed->scratch, ed->doc->path, &full, &err);
            if (st == CX_OK) {
                focus = path_base(full);
                st = parent_dir_of(ed->scratch, full, &target_dir);
            }
            if (st != CX_OK) {
                st = said(ed, st, &err);
                goto done;
            }
            while (target_dir.len > 0 && !dir_exists(ed->scratch, target_dir)) {
                Str up = {0};
                focus = (Str){0};
                st = parent_dir_of(ed->scratch, target_dir, &up);
                if (st != CX_OK) {
                    st = said(ed, st, &err);
                    goto done;
                }
                target_dir = up;
            }
            if (target_dir.len == 0) {
                target_dir = ed->cwd;
                focus = (Str){0};
            }
        } else {
            target_dir = ed->cwd;
        }
        if (target_dir.len == 0) {
            editor_message(ed, true, "the working directory is not known");
            st = CX_ERR_NOT_FOUND;
            goto done;
        }
        if (!is_untouched_scratch(ed, ed->buffer)) {
            st = editor_record_jump(ed);
            if (st != CX_OK) goto done;
        }
        st = said(ed, oil_open_dir(ed, target_dir, focus, &err), &err);
        goto done;
    }

    {
        Str cur = ed->buffer->oil.dir;
        Str parent = {0};
        Str focus = path_base(cur);
        st = parent_dir_of(ed->scratch, cur, &parent);
        if (st == CX_OK && parent.len > 0 && !str_eq(parent, cur)) {
            st = said(ed, oil_open_dir(ed, parent, focus, &err), &err);
        }
    }

done:
    arena_rewind(mark);
    return st;
}

static Status select_entry(const CommandContext *cc, bool split, bool side_by_side) {
    Editor *ed = cc->ed;
    Buffer *b = cc->buffer;
    ArenaMark mark = arena_mark(ed->scratch);
    Str entry = {0}, rel = {0}, target = {0};
    Err err = {0};
    Status st = CX_OK;

    if (!oil_is_buffer(b)) goto done;
    st = current_line_entry(b, ed->scratch, &entry);
    if (st != CX_OK || entry.len == 0) goto done;

    st = validate_entry_path(ed->scratch, b->oil.dir, entry, &rel, &target, &err);
    if (st != CX_OK) {
        st = said(ed, st, &err);
        goto done;
    }

    if (dir_exists(ed->scratch, target)) {
        Window *old_win = ed->window;
        if (split) {
            st = editor_split(ed, side_by_side);
            if (st != CX_OK || ed->window == old_win) goto done;
        }
        st = oil_open_dir(ed, target, (Str){0}, &err);
        if (st != CX_OK) {
            if (split && ed->window != old_win) {
                Status close_st = editor_close_window(ed, ed->window);
                (void)close_st;
            }
            st = said(ed, st, &err);
        }
        goto done;
    }

    if (split) {
        st = editor_split_go_to_file(ed, side_by_side, target);
        goto done;
    }

    {
        Buffer *oil_buf = ed->buffer;
        Buffer *prev_last = ed->window->last_buffer;
        bool close_oil = can_reuse_oil(ed, oil_buf);
        if (!close_oil) {
            st = editor_record_jump(ed);
            if (st != CX_OK) goto done;
        }
        st = editor_open(ed, target, &err);
        if (st != CX_OK) {
            st = said(ed, st, &err);
            goto done;
        }
        if (close_oil && ed->buffer != oil_buf) {
            st = editor_close_buffer(ed, oil_buf);
            if (st == CX_OK) {
                ed->window->last_buffer = (prev_last && prev_last != oil_buf &&
                                           prev_last != ed->buffer)
                                              ? prev_last
                                              : NULL;
            }
        }
    }

done:
    arena_rewind(mark);
    return st;
}

Status oil_select(const CommandContext *cc) {
    return select_entry(cc, false, false);
}

Status oil_select_vsplit(const CommandContext *cc) {
    return select_entry(cc, true, true);
}

Status oil_select_hsplit(const CommandContext *cc) {
    return select_entry(cc, true, false);
}

Status oil_toggle_hidden(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Buffer *b = cc->buffer;
    Err err = {0};
    Status st;
    if (!oil_is_buffer(b)) return CX_OK;
    if (document_is_modified(&b->doc)) {
        editor_message(ed, true, "Save or reload changes before toggling hidden entries");
        return CX_OK;
    }
    b->oil.show_hidden = !b->oil.show_hidden;
    st = oil_reload(ed, b, &err);
    if (st != CX_OK) {
        b->oil.show_hidden = !b->oil.show_hidden;
        return said(ed, st, &err);
    }
    editor_message(ed, false, "Hidden files %s", b->oil.show_hidden ? "shown" : "left out");
    return CX_OK;
}

Status oil_typed(const CommandContext *cc, Str argument) {
    Editor *ed = cc->ed;
    ArenaMark mark = arena_mark(ed->scratch);
    Err err = {0};
    Str dir = {0};
    Status st;

    argument = str_trim(argument);
    if (argument.len == 0) {
        arena_rewind(mark);
        if (oil_is_buffer(ed->buffer)) {
            if (!document_is_modified(ed->doc)) {
                return said(ed, oil_reload(ed, ed->buffer, &err), &err);
            }
            return CX_OK;
        }
        return oil_parent(cc);
    }

    st = resolve_dir(ed, ed->scratch, argument, &dir, &err);
    if (st != CX_OK) {
        st = said(ed, st, &err);
        goto done;
    }
    if (!is_untouched_scratch(ed, ed->buffer) && !can_reuse_oil(ed, ed->buffer)) {
        st = editor_record_jump(ed);
        if (st != CX_OK) goto done;
    }
    st = said(ed, oil_open_dir(ed, dir, (Str){0}, &err), &err);

done:
    arena_rewind(mark);
    return st;
}

// ---------------------------------------------------------------------------
// Reconciliation and saving
// ---------------------------------------------------------------------------

typedef struct OilParsedLine {
    isize line_num;
    Str rel;
    Str full;
    bool want_dir;
    isize matched_orig;
} OilParsedLine;

typedef ARRAY_OF(OilParsedLine) OilParsedLines;

typedef enum OilOpKind {
    OIL_OP_RENAME,
    OIL_OP_DELETE,
    OIL_OP_CREATE
} OilOpKind;

typedef struct OilOp {
    OilOpKind kind;
    Str from_rel;
    Str from;
    Str to_rel;
    Str to;
    Str temp;
    bool is_dir;
    bool is_link;
    bool stage;
    bool failed;
} OilOp;

typedef ARRAY_OF(OilOp) OilOps;

typedef struct OilBufferMove {
    Buffer *buf;
    isize op_idx;
    Str new_path;
} OilBufferMove;

typedef ARRAY_OF(OilBufferMove) OilBufferMoves;

static Status make_temp_path(Arena *a, Str dir, isize idx, Str *out) {
    i64 pid = os_process_id();
    isize attempt;
    *out = (Str){0};
    for (attempt = 0; attempt < 1000; attempt++) {
        StrBuf name;
        Str candidate = {0};
        strbuf_init(&name, a);
        if (attempt == 0) {
            TRY(strbuf_appendf(&name, ".celix-oil-tmp-%lld-%lld", (long long)pid, (long long)idx));
        } else {
            TRY(strbuf_appendf(&name, ".celix-oil-tmp-%lld-%lld-%lld", (long long)pid,
                               (long long)idx, (long long)attempt));
        }
        TRY(path_join(a, dir, strbuf_str(&name), &candidate));
        if (!file_exists(a, candidate) && !dir_exists(a, candidate) &&
            !file_is_link(a, candidate)) {
            *out = candidate;
            return CX_OK;
        }
    }
    return CX_ERR_EXISTS;
}

static Status parse_oil_lines(Editor *ed, const Buffer *b, OilParsedLines *out) {
    Rope text = b->doc.text;
    isize lines = rope_line_count(text);
    isize ln;
    *out = (OilParsedLines){0};

    for (ln = 0; ln < lines; ln++) {
        isize ls = rope_line_to_byte(text, ln);
        isize le = text_line_end(text, ls);
        Str raw = {0}, trimmed, stripped, rel = {0}, full = {0};
        Err err = {0};
        bool want_dir;
        isize k;
        OilParsedLine item;
        Status st;

        TRY(rope_copy_str(ed->scratch, text, ls, le, &raw));
        if (raw.len > 0 && raw.ptr[raw.len - 1] == '\r') raw.len--;
        trimmed = str_trim(raw);
        if (trimmed.len == 0) continue;

        want_dir = path_is_sep(trimmed.ptr[trimmed.len - 1]);
        stripped = trimmed;
        while (stripped.len > 0 && path_is_sep(stripped.ptr[stripped.len - 1])) stripped.len--;

        st = validate_entry_path(ed->scratch, b->oil.dir, stripped, &rel, &full, &err);
        if (st != CX_OK) {
            editor_message(ed, true, "Line %d: %s", (int)(ln + 1),
                           err.msg[0] ? err.msg : status_name(st));
            return st;
        }
        for (k = 0; k < out->len; k++) {
            if (name_eq(out->items[k].rel, rel)) {
                editor_message(ed, true, "Duplicate entry '%.*s'", (int)rel.len,
                               (const char *)rel.ptr);
                return CX_ERR_INVALID_ARG;
            }
        }
        item = (OilParsedLine){ln, rel, full, want_dir, -1};
        TRY(ARRAY_PUSH(ed->scratch, out, &item));
    }
    return CX_OK;
}

static isize find_unmatched_line(const OilParsedLines *now, isize line_num) {
    isize j;
    for (j = 0; j < now->len; j++) {
        if (now->items[j].line_num == line_num && now->items[j].matched_orig < 0) return j;
    }
    return -1;
}

static Status match_pair(Editor *ed, const OilBuffer *oil, isize *orig_match, OilParsedLines *now,
                         isize i, isize j) {
    if (!oil->entries[i].is_dir && now->items[j].want_dir) {
        editor_message(ed, true, "Cannot turn file '%.*s' into a directory",
                       (int)oil->entries[i].name.len, (const char *)oil->entries[i].name.ptr);
        return CX_ERR_INVALID_ARG;
    }
    orig_match[i] = j;
    now->items[j].matched_orig = i;
    return CX_OK;
}

// Reconciles `b->oil.entries` against `now`, producing `ops` and counts.
static Status reconcile_oil(Editor *ed, const Buffer *b, OilParsedLines *now, OilOps *ops,
                            isize *out_creates, isize *out_renames, isize *out_deletes) {
    const OilBuffer *oil = &b->oil;
    Rope text = b->doc.text;
    isize orig_count = oil->entry_count;
    isize *orig_match = NULL;
    isize *span_lines = NULL;
    isize i, j;

    *ops = (OilOps){0};
    *out_creates = 0;
    *out_renames = 0;
    *out_deletes = 0;

    if (orig_count > 0) {
        orig_match = ARENA_ARRAY(ed->scratch, isize, orig_count);
        span_lines = ARENA_ARRAY(ed->scratch, isize, orig_count);
        if (!orig_match || !span_lines) return CX_ERR_OOM;
        for (i = 0; i < orig_count; i++) {
            orig_match[i] = -1;
            span_lines[i] = rope_byte_to_line(text, oil->spans.items[i].from);
        }
    }

    // Pass 1a: exact name match on the entry's own line (untouched entries).
    for (i = 0; i < orig_count; i++) {
        j = find_unmatched_line(now, span_lines[i]);
        if (j >= 0 && str_eq(oil->entries[i].name, now->items[j].rel)) {
            TRY(match_pair(ed, oil, orig_match, now, i, j));
        }
    }

    // Pass 2a: unmatched orig with non-empty span -> unique unmatched line at span's line.
    for (i = 0; i < orig_count; i++) {
        DocumentSpan sp;
        isize k;
        bool ambiguous = false;
        if (orig_match[i] >= 0) continue;
        sp = oil->spans.items[i];
        if (sp.to <= sp.from) continue;
        j = find_unmatched_line(now, span_lines[i]);
        if (j < 0) continue;
        for (k = 0; k < orig_count; k++) {
            if (k == i || orig_match[k] >= 0) continue;
            if (oil->spans.items[k].to > oil->spans.items[k].from &&
                span_lines[k] == span_lines[i]) {
                ambiguous = true;
                break;
            }
        }
        if (!ambiguous) TRY(match_pair(ed, oil, orig_match, now, i, j));
    }

    // Pass 2b: unmatched orig with empty span on a line with no other orig span.
    for (i = 0; i < orig_count; i++) {
        DocumentSpan sp;
        isize k;
        bool shared = false;
        if (orig_match[i] >= 0) continue;
        sp = oil->spans.items[i];
        if (sp.from != sp.to) continue;
        j = find_unmatched_line(now, span_lines[i]);
        if (j < 0) continue;
        for (k = 0; k < orig_count; k++) {
            if (k != i && span_lines[k] == span_lines[i]) {
                shared = true;
                break;
            }
        }
        if (!shared) TRY(match_pair(ed, oil, orig_match, now, i, j));
    }

    // Pass 1b: remaining exact name matches anywhere (e.g. reordered lines).
    for (i = 0; i < orig_count; i++) {
        if (orig_match[i] >= 0) continue;
        for (j = 0; j < now->len; j++) {
            if (now->items[j].matched_orig >= 0) continue;
            if (str_eq(oil->entries[i].name, now->items[j].rel)) {
                TRY(match_pair(ed, oil, orig_match, now, i, j));
                break;
            }
        }
    }

    // Pass 3: single unmatched orig and single unmatched now bracketed by identical anchors.
    i = 0;
    while (i < orig_count) {
        isize start, end, now_prev, now_next;
        if (orig_match[i] >= 0) {
            i++;
            continue;
        }
        start = i;
        while (i < orig_count && orig_match[i] < 0) i++;
        end = i;
        if (end - start != 1) continue;
        now_prev = start > 0 ? orig_match[start - 1] : -1;
        now_next = end < orig_count ? orig_match[end] : now->len;
        if (now_next - now_prev == 2 && now->items[now_prev + 1].matched_orig < 0) {
            TRY(match_pair(ed, oil, orig_match, now, start, now_prev + 1));
        }
    }

    // Build operation list.
    for (i = 0; i < orig_count; i++) {
        Str from_full = {0};
        TRY(path_join(ed->scratch, oil->dir, oil->entries[i].name, &from_full));
        TRY(path_normalize(ed->scratch, from_full, &from_full));
        if (orig_match[i] >= 0) {
            const OilParsedLine *dst = &now->items[orig_match[i]];
            if (!str_eq(oil->entries[i].name, dst->rel)) {
                OilOp op = {0};
                op.kind = OIL_OP_RENAME;
                TRY(str_copy(ed->scratch, oil->entries[i].name, &op.from_rel));
                op.from = from_full;
                op.to_rel = dst->rel;
                op.to = dst->full;
                op.is_dir = oil->entries[i].is_dir;
                op.is_link = oil->entries[i].is_link;
                TRY(ARRAY_PUSH(ed->scratch, ops, &op));
                (*out_renames)++;
            }
        } else {
            OilOp op = {0};
            op.kind = OIL_OP_DELETE;
            TRY(str_copy(ed->scratch, oil->entries[i].name, &op.from_rel));
            op.from = from_full;
            op.is_dir = oil->entries[i].is_dir;
            op.is_link = oil->entries[i].is_link;
            TRY(ARRAY_PUSH(ed->scratch, ops, &op));
            (*out_deletes)++;
        }
    }
    for (j = 0; j < now->len; j++) {
        if (now->items[j].matched_orig >= 0) continue;
        OilOp op = {0};
        op.kind = OIL_OP_CREATE;
        op.to_rel = now->items[j].rel;
        op.to = now->items[j].full;
        op.is_dir = now->items[j].want_dir;
        TRY(ARRAY_PUSH(ed->scratch, ops, &op));
        (*out_creates)++;
    }
    return CX_OK;
}

static Status preflight_ops(Editor *ed, const OilOps *ops) {
    isize i, k;
    for (i = 0; i < ops->len; i++) {
        const OilOp *op = &ops->items[i];
        Str within = {0};
        if (op->kind == OIL_OP_DELETE && op->is_dir && !op->is_link) {
            if (ed->cwd.len > 0 && path_relative(ed->cwd, op->from, &within)) {
                editor_message(ed, true, "'%.*s' holds the working directory",
                               (int)op->from_rel.len, (const char *)op->from_rel.ptr);
                return CX_ERR_UNSUPPORTED;
            }
        }
        if (op->kind == OIL_OP_RENAME && op->is_dir && !op->is_link) {
            if (path_relative(op->to, op->from, &within) && !str_eq(within, S("."))) {
                editor_message(ed, true, "Cannot move directory '%.*s' into itself",
                               (int)op->from_rel.len, (const char *)op->from_rel.ptr);
                return CX_ERR_INVALID_ARG;
            }
        }
        if (op->kind == OIL_OP_CREATE || op->kind == OIL_OP_RENAME) {
            bool exists = file_exists(ed->scratch, op->to) || dir_exists(ed->scratch, op->to) ||
                          file_is_link(ed->scratch, op->to);
            bool vacated = false;
            if (!exists) continue;
            if (op->kind == OIL_OP_RENAME && file_same(ed->scratch, op->from, op->to)) continue;
            for (k = 0; k < ops->len; k++) {
                const OilOp *other = &ops->items[k];
                if (other->kind != OIL_OP_DELETE && other->kind != OIL_OP_RENAME) continue;
                if (name_eq(other->from, op->to) ||
                    file_same(ed->scratch, other->from, op->to) ||
                    (other->is_dir && !other->is_link &&
                     path_relative(op->to, other->from, &within))) {
                    vacated = true;
                    break;
                }
            }
            if (!vacated) {
                editor_message(ed, true, "'%.*s' already exists", (int)op->to_rel.len,
                               (const char *)op->to_rel.ptr);
                return CX_ERR_EXISTS;
            }
        }
    }
    return CX_OK;
}

static Status ask_confirmation(Editor *ed, const OilOps *ops, isize creates, isize renames,
                               isize deletes, const char *ask) {
    StrBuf question;
    PopupAnswer answer = {S("Apply"), str_from_cstr(ask ? ask : "write!")};
    strbuf_init(&question, ed->scratch);

    if (ops->len == 1) {
        const OilOp *op = &ops->items[0];
        switch (op->kind) {
        case OIL_OP_CREATE:
            if (op->is_dir) {
                TRY(strbuf_appendf(&question, "Create directory %.*s/?", (int)op->to_rel.len,
                                   (const char *)op->to_rel.ptr));
            } else {
                TRY(strbuf_appendf(&question, "Create file %.*s?", (int)op->to_rel.len,
                                   (const char *)op->to_rel.ptr));
            }
            break;
        case OIL_OP_RENAME:
            TRY(strbuf_appendf(&question, "Rename %.*s to %.*s?", (int)op->from_rel.len,
                               (const char *)op->from_rel.ptr, (int)op->to_rel.len,
                               (const char *)op->to_rel.ptr));
            break;
        case OIL_OP_DELETE:
            if (op->is_dir && !op->is_link) {
                isize inside = 0;
                bool capped = false;
                Err err = {0};
                Status st = dir_count_all(ed->scratch, op->from, OIL_DELETE_COUNT_MAX, &inside,
                                          &capped, &err);
                if (st != CX_OK) return said(ed, st, &err);
                if (inside > 0 && capped) {
                    TRY(strbuf_appendf(&question, "Delete directory %.*s/ (more than %d entries)?",
                                       (int)op->from_rel.len, (const char *)op->from_rel.ptr,
                                       OIL_DELETE_COUNT_MAX));
                } else if (inside > 0) {
                    TRY(strbuf_appendf(&question, "Delete directory %.*s/ (%d %s)?",
                                       (int)op->from_rel.len, (const char *)op->from_rel.ptr,
                                       (int)inside, inside == 1 ? "entry" : "entries"));
                } else {
                    TRY(strbuf_appendf(&question, "Delete directory %.*s/?", (int)op->from_rel.len,
                                       (const char *)op->from_rel.ptr));
                }
            } else {
                TRY(strbuf_appendf(&question, "Delete file %.*s?", (int)op->from_rel.len,
                                   (const char *)op->from_rel.ptr));
            }
            break;
        }
    } else {
        bool first = true;
        TRY(strbuf_append(&question, S("Apply oil changes: ")));
        if (creates > 0) {
            TRY(strbuf_appendf(&question, "create %d", (int)creates));
            first = false;
        }
        if (renames > 0) {
            TRY(strbuf_appendf(&question, "%srename %d", first ? "" : ", ", (int)renames));
            first = false;
        }
        if (deletes > 0) {
            TRY(strbuf_appendf(&question, "%sdelete %d", first ? "" : ", ", (int)deletes));
        }
        TRY(strbuf_append_byte(&question, '?'));
    }

    TRY(popup_ask(ed, strbuf_str(&question), &answer, 1));
    return CX_ERR_BUSY;
}

// Snapshots which open file buffers belong to each RENAME op before any files move.
static Status collect_buffer_moves(Editor *ed, const OilOps *ops, OilBufferMoves *out) {
    isize bi, i;
    *out = (OilBufferMoves){0};
    for (bi = 0; bi < ed->buffer_count; bi++) {
        Buffer *buf = ed->buffers[bi];
        Str path = buf->doc.path;
        if (path.len == 0) continue;
        if (!path_is_absolute(path) && ed->cwd.len > 0) {
            TRY(path_join(ed->scratch, ed->cwd, path, &path));
        }
        TRY(path_normalize(ed->scratch, path, &path));
        for (i = 0; i < ops->len; i++) {
            const OilOp *op = &ops->items[i];
            Str new_path = {0}, below = {0};
            if (op->kind != OIL_OP_RENAME) continue;
            if (!op->is_dir) {
                if (!name_eq(path, op->from) && !file_same(ed->scratch, path, op->from)) continue;
                new_path = op->to;
            } else {
                if (!path_relative(path, op->from, &below)) continue;
                if (str_eq(below, S("."))) continue;
                TRY(path_join(ed->scratch, op->to, below, &new_path));
                TRY(path_normalize(ed->scratch, new_path, &new_path));
            }
            {
                OilBufferMove mv = {buf, i, new_path};
                TRY(ARRAY_PUSH(ed->scratch, out, &mv));
            }
            break;
        }
    }
    return CX_OK;
}

static Status execute_ops(Editor *ed, Buffer *b, OilOps *ops) {
    OilBufferMoves moves = {0};
    isize i, j, m;
    isize done_create = 0, done_rename = 0, done_delete = 0;
    Status first_err = CX_OK;
    Err err = {0};
    Err reload_err = {0};
    Status rst;

    TRY(collect_buffer_moves(ed, ops, &moves));

    // Decide which renames need staging (case-only rename, or source collides with
    // another rename's destination or is an ancestor of one).
    for (i = 0; i < ops->len; i++) {
        OilOp *op = &ops->items[i];
        if (op->kind != OIL_OP_RENAME) continue;
        if (file_same(ed->scratch, op->from, op->to)) {
            op->stage = true;
            continue;
        }
        for (j = 0; j < ops->len; j++) {
            Str within = {0};
            if (j == i || ops->items[j].kind != OIL_OP_RENAME) continue;
            if (path_relative(ops->items[j].to, op->from, &within)) {
                op->stage = true;
                break;
            }
        }
    }

    // Phase 1: stage colliding renames to sibling temporary names.
    for (i = 0; i < ops->len; i++) {
        OilOp *op = &ops->items[i];
        Err step_err = {0};
        Status st;
        if (op->kind != OIL_OP_RENAME || !op->stage) continue;
        st = make_temp_path(ed->scratch, b->oil.dir, i, &op->temp);
        if (st == CX_OK) st = file_rename(ed->scratch, op->from, op->temp, &step_err);
        if (st != CX_OK) {
            op->temp = (Str){0};
            op->failed = true;
            if (first_err == CX_OK) {
                first_err = st;
                err = step_err;
            }
        }
    }

    // Phase 2: deletes (all direct children of b->oil.dir; frees names for renames/creates).
    for (i = 0; i < ops->len; i++) {
        OilOp *op = &ops->items[i];
        Err step_err = {0};
        Status st;
        if (op->kind != OIL_OP_DELETE) continue;
        if (op->is_dir && !op->is_link) {
            st = dir_remove_all(ed->scratch, op->from, &step_err);
        } else {
            st = file_remove(ed->scratch, op->from);
            if (st != CX_OK && op->is_dir && op->is_link) st = dir_remove(ed->scratch, op->from);
            if (st != CX_OK) {
                st = ERR(&step_err, st, "cannot delete '%.*s': %s", (int)op->from_rel.len,
                         (const char *)op->from_rel.ptr, status_name(st));
            }
        }
        if (st == CX_OK) {
            done_delete++;
        } else if (first_err == CX_OK) {
            first_err = st;
            err = step_err;
        }
    }

    // Phase 3: finish renames and update open buffers.
    for (i = 0; i < ops->len; i++) {
        OilOp *op = &ops->items[i];
        Str src, parent;
        Err step_err = {0};
        Status st;
        if (op->kind != OIL_OP_RENAME || op->failed) continue;
        src = op->temp.len > 0 ? op->temp : op->from;
        parent = path_dir(op->to);
        st = parent.len > 0 ? dir_create_all(ed->scratch, parent) : CX_OK;
        if (st != CX_OK) {
            st = ERR(&step_err, st, "cannot create directory for '%.*s': %s", (int)op->to_rel.len,
                     (const char *)op->to_rel.ptr, status_name(st));
        } else {
            st = file_rename(ed->scratch, src, op->to, &step_err);
        }
        if (st == CX_OK) {
            done_rename++;
            for (m = 0; m < moves.len; m++) {
                Status mst;
                if (moves.items[m].op_idx != i) continue;
                language_servers_closing(ed, moves.items[m].buf);
                mst = document_file_moved(&moves.items[m].buf->doc, ed->scratch,
                                          moves.items[m].new_path);
                if (mst != CX_OK && first_err == CX_OK) {
                    first_err = ERR(&err, mst, "renamed, but its buffer still has the old name: %s",
                                    status_name(mst));
                }
            }
        } else {
            if (op->temp.len > 0) {
                // Best effort rollback so the staged entry is not left under a temp name.
                Status rb = file_rename(ed->scratch, op->temp, op->from, NULL);
                (void)rb;
            }
            if (first_err == CX_OK) {
                first_err = st;
                err = step_err;
            }
        }
    }

    // Phase 4: creates.
    for (i = 0; i < ops->len; i++) {
        OilOp *op = &ops->items[i];
        Err step_err = {0};
        Status st;
        if (op->kind != OIL_OP_CREATE) continue;
        if (op->is_dir) {
            st = dir_create_all(ed->scratch, op->to);
            if (st != CX_OK) {
                st = ERR(&step_err, st, "cannot create '%.*s': %s", (int)op->to_rel.len,
                         (const char *)op->to_rel.ptr, status_name(st));
            }
        } else {
            Str parent = path_dir(op->to);
            st = parent.len > 0 ? dir_create_all(ed->scratch, parent) : CX_OK;
            if (st != CX_OK) {
                st = ERR(&step_err, st, "cannot create directory for '%.*s': %s",
                         (int)op->to_rel.len, (const char *)op->to_rel.ptr, status_name(st));
            } else {
                File f = {0};
                st = file_open(ed->scratch, op->to, FILE_CREATE_NEW, &f, &step_err);
                file_close(&f);
            }
        }
        if (st == CX_OK) {
            done_create++;
        } else if (first_err == CX_OK) {
            first_err = st;
            err = step_err;
        }
    }

    rst = oil_reload(ed, b, &reload_err);
    if (rst != CX_OK && first_err == CX_OK) {
        first_err = rst;
        err = reload_err;
    }
    if (ed->panel.shown) explorer_focus_gained(ed);

    if (first_err != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(first_err));
        return first_err;
    }

    if (ops->len == 1) {
        const OilOp *op = &ops->items[0];
        switch (op->kind) {
        case OIL_OP_CREATE:
            editor_message(ed, false, "Created '%.*s'", (int)op->to_rel.len,
                           (const char *)op->to_rel.ptr);
            break;
        case OIL_OP_RENAME:
            editor_message(ed, false, "Renamed '%.*s' to '%.*s'", (int)op->from_rel.len,
                           (const char *)op->from_rel.ptr, (int)op->to_rel.len,
                           (const char *)op->to_rel.ptr);
            break;
        case OIL_OP_DELETE:
            editor_message(ed, false, "Deleted '%.*s'", (int)op->from_rel.len,
                           (const char *)op->from_rel.ptr);
            break;
        }
    } else {
        StrBuf summary;
        bool first = true;
        strbuf_init(&summary, ed->scratch);
        TRY(strbuf_append(&summary, S("Applied: ")));
        if (done_create > 0) {
            TRY(strbuf_appendf(&summary, "created %d", (int)done_create));
            first = false;
        }
        if (done_rename > 0) {
            TRY(strbuf_appendf(&summary, "%srenamed %d", first ? "" : ", ", (int)done_rename));
            first = false;
        }
        if (done_delete > 0) {
            TRY(strbuf_appendf(&summary, "%sdeleted %d", first ? "" : ", ", (int)done_delete));
        }
        editor_message(ed, false, "%.*s", (int)summary.len, (const char *)summary.ptr);
    }
    return CX_OK;
}

Status oil_save(Editor *ed, Buffer *b, bool force, const char *ask) {
    ArenaMark mark = arena_mark(ed->scratch);
    OilParsedLines now = {0};
    OilOps ops = {0};
    isize creates = 0, renames = 0, deletes = 0;
    Status st;

    if (!oil_is_buffer(b)) {
        arena_rewind(mark);
        return CX_ERR_INVALID_ARG;
    }

    st = parse_oil_lines(ed, b, &now);
    if (st != CX_OK) goto done;

    st = reconcile_oil(ed, b, &now, &ops, &creates, &renames, &deletes);
    if (st != CX_OK) goto done;

    if (ops.len == 0) {
        Err err = {0};
        st = oil_reload(ed, b, &err);
        if (st != CX_OK) {
            st = said(ed, st, &err);
        } else {
            editor_message(ed, false, "No changes");
        }
        goto done;
    }

    st = preflight_ops(ed, &ops);
    if (st != CX_OK) goto done;

    if (!force) {
        st = ask_confirmation(ed, &ops, creates, renames, deletes, ask);
        goto done;
    }

    st = execute_ops(ed, b, &ops);

done:
    arena_rewind(mark);
    return st;
}

// ---------------------------------------------------------------------------
// Help popup and bottom keybind hints
// ---------------------------------------------------------------------------

Status oil_help(const CommandContext *cc) {
    Editor *ed = cc->ed;
    if (!oil_is_buffer(ed->buffer)) {
        editor_message(ed, true, "Not in an oil buffer");
        return CX_OK;
    }
    ed->which_key.oil_listed = !ed->which_key.oil_was_listed;
    return CX_OK;
}

typedef struct OilHint {
    Str key;
    Str label;
} OilHint;

// Formats the first key bound to `cmd_name`, preferring KEYMAP_OIL unless
// `fallback_mode` is MODE_INSERT, into `ed->scratch`.
static Status oil_cmd_key(Editor *ed, const char *cmd_name, Mode fallback_mode, Str *out) {
    isize id = command_find(str_from_cstr(cmd_name));
    StrBuf buf;
    *out = (Str){0};
    if (id < 0) return CX_OK;
    strbuf_init(&buf, ed->scratch);
    if (fallback_mode != MODE_INSERT) {
        TRY(keymap_keys_of(&ed->keymaps[KEYMAP_OIL], (i32)id, 1, &buf));
    }
    if (buf.len == 0) {
        TRY(keymap_keys_of(&ed->keymaps[fallback_mode], (i32)id, 1, &buf));
    }
    *out = strbuf_str(&buf);
    return CX_OK;
}

static i32 hint_width(const OilHint *h, bool wide) {
    if (h->key.len == 0) return 0;
    return (i32)(grapheme_str_width(h->key, wide) + 1 + grapheme_str_width(h->label, wide));
}

Status oil_render_bottom(Editor *ed, Grid *g, i32 y) {
    Style key_style = style_over(ed->theme.message, ed->theme.info_key);
    Style text_style = ed->theme.message;
    bool wide = ed->ambiguous_wide;
    bool modified = document_is_modified(&ed->buffer->doc);
    Str badge = (ed->mode != MODE_INSERT && modified) ? S("oil [+]") : S("oil");
    OilHint items[8];
    isize count = 0, i;
    i32 col = 0, badge_w = (i32)grapheme_str_width(badge, wide);

    if (badge_w > ed->width) return CX_OK;

    if (ed->mode == MODE_INSERT) {
        Str done_key = {0};
        TRY(oil_cmd_key(ed, "normal_mode", MODE_INSERT, &done_key));
        if (done_key.len > 0) items[count++] = (OilHint){done_key, S("done")};
        items[count++] = (OilHint){S(":w"), S("apply")};
        items[count++] = (OilHint){S("dir/"), S("new directory")};
    } else if (modified) {
        Str parent_key = {0}, help_key = {0};
        TRY(oil_cmd_key(ed, "oil_parent", MODE_NORMAL, &parent_key));
        TRY(oil_cmd_key(ed, "oil_help", MODE_NORMAL, &help_key));
        items[count++] = (OilHint){S(":w"), S("apply")};
        items[count++] = (OilHint){S(":w!"), S("force")};
        items[count++] = (OilHint){S(":rl!"), S("discard")};
        if (parent_key.len > 0) items[count++] = (OilHint){parent_key, S("up")};
        if (help_key.len > 0) items[count++] = (OilHint){help_key, S("help")};
    } else {
        Str open_key = {0}, parent_key = {0}, vsplit_key = {0}, hsplit_key = {0};
        Str hidden_key = {0}, help_key = {0};
        OilHint vsplit_hint, hsplit_hint;
        i32 base_w = badge_w, split_w = 0;

        TRY(oil_cmd_key(ed, "oil_select", MODE_NORMAL, &open_key));
        TRY(oil_cmd_key(ed, "oil_parent", MODE_NORMAL, &parent_key));
        TRY(oil_cmd_key(ed, "oil_select_vsplit", MODE_NORMAL, &vsplit_key));
        TRY(oil_cmd_key(ed, "oil_select_hsplit", MODE_NORMAL, &hsplit_key));
        TRY(oil_cmd_key(ed, "oil_toggle_hidden", MODE_NORMAL, &hidden_key));
        TRY(oil_cmd_key(ed, "oil_help", MODE_NORMAL, &help_key));

        vsplit_hint = (OilHint){vsplit_key, S("vsplit")};
        hsplit_hint = (OilHint){hsplit_key, S("hsplit")};
        if (open_key.len > 0) base_w += 2 + hint_width(&(OilHint){open_key, S("open")}, wide);
        if (parent_key.len > 0) base_w += 2 + hint_width(&(OilHint){parent_key, S("up")}, wide);
        if (hidden_key.len > 0) base_w += 2 + hint_width(&(OilHint){hidden_key, S("hidden")}, wide);
        base_w += 2 + hint_width(&(OilHint){S(":w"), S("apply")}, wide);
        if (help_key.len > 0) base_w += 2 + hint_width(&(OilHint){help_key, S("help")}, wide);
        if (vsplit_key.len > 0) split_w += 2 + hint_width(&vsplit_hint, wide);
        if (hsplit_key.len > 0) split_w += 2 + hint_width(&hsplit_hint, wide);

        if (open_key.len > 0) items[count++] = (OilHint){open_key, S("open")};
        if (parent_key.len > 0) items[count++] = (OilHint){parent_key, S("up")};
        if (split_w > 0 && base_w + split_w <= ed->width) {
            if (vsplit_key.len > 0) items[count++] = vsplit_hint;
            if (hsplit_key.len > 0) items[count++] = hsplit_hint;
        }
        if (hidden_key.len > 0) items[count++] = (OilHint){hidden_key, S("hidden")};
        items[count++] = (OilHint){S(":w"), S("apply")};
        if (help_key.len > 0) items[count++] = (OilHint){help_key, S("help")};
    }

    {
        i32 written = 0;
        TRY(grid_put_text(g, col, y, badge, key_style, &written));
        col += written;
        for (i = 0; i < count; i++) {
            i32 w = hint_width(&items[i], wide);
            if (w == 0 || col + 2 + w > ed->width) break;
            col += 2;
            TRY(grid_put_text(g, col, y, items[i].key, key_style, &written));
            col += written + 1;
            TRY(grid_put_text(g, col, y, items[i].label, text_style, &written));
            col += written;
        }
    }
    return CX_OK;
}
