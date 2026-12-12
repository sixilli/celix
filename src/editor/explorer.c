#include "editor/explorer.h"

#include "core/array.h"
#include "core/num.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/file_walk.h"
#include "editor/panel.h"
#include "platform/file.h"

// The rows of the tree as drawn, by node, top to bottom.
typedef ARRAY_OF(i32) Rows;

// A directory of the tree before it was read again, and the same one after.
typedef struct Pair {
    i32 before;
    i32 after;
} Pair;

void explorer_destroy(Explorer *x) {
    arena_destroy(&x->arenas[0]);
    arena_destroy(&x->arenas[1]);
    arena_destroy(&x->listing);
    *x = (Explorer){0};
}

bool explorer_focused(const Editor *ed) {
    LayoutRect panel;
    if (!ed->panel.focused || ed->mode != MODE_NORMAL) return false;
    panel_place(ed, &panel);
    return panel.width > 0;
}

// Says what `err` holds when `st` is a failure; returns `st`.
static Status said(Editor *ed, Status st, const Err *err) {
    if (st != CX_OK && err->msg[0]) editor_message(ed, true, "%s", err->msg);
    return st;
}

// The path of `node`, in `a`: if `full`, the root's with the names below it
// joined as the system joins them; otherwise the names from the root down,
// with '/' between them, as file_walk_dir takes it ("" for the root).
static Status node_path(const Explorer *x, Arena *a, i32 node, bool full, Str *out) {
    i32 chain[EXPLORER_DEPTH_MAX + 1];
    i32 n = 0, i;
    Str path = full ? x->root : (Str){0};
    *out = (Str){0};
    for (; node > 0; node = x->nodes.items[node].parent) chain[n++] = node;
    for (i = n - 1; i >= 0; i--) {
        Str name = x->nodes.items[chain[i]].name;
        if (full) {
            TRY(path_join(a, path, name, &path));
        } else if (path.len > 0) {
            Str parts[2] = {path, name};
            TRY(str_join(a, parts, 2, S("/"), &path));
        } else {
            path = name;
        }
    }
    *out = path;
    return CX_OK;
}

static int by_kind_and_name(const void *a, const void *b, void *ctx) {
    const DirEntry *x = a, *y = b;
    (void)ctx;
    if (x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
    return str_compare(x->name, y->name);
}

// Reads directory `node` into the tree, its entries going at the end of
// `nodes`. On failure the tree is as it was and `err` says why.
static Status read_dir(Editor *ed, i32 node, Err *err) {
    Explorer *x = &ed->explorer;
    Arena *a = &x->arenas[x->slot];
    isize first = x->nodes.len, i;
    Str rel, dir, shown;
    DirList list = {0};
    Err listing = {0};
    Status st;

    TRY(node_path(x, ed->scratch, node, false, &rel));
    TRY(node_path(x, ed->scratch, node, true, &dir));
    shown = editor_display_path(ed, dir);
    arena_reset(&x->listing);
    st = file_walk_dir(&x->listing, ed->scratch, x->root, rel, x->show_hidden, &list, &listing);
    if (st == CX_ERR_OOM) {
        return ERR(err, CX_ERR_OVERFLOW, "%.*s has more entries than the explorer lists",
                   (int)shown.len, (const char *)shown.ptr);
    }
    if (st != CX_OK) {
        if (err) *err = listing;
        return st;
    }
    for (i = 0; i < list.len; i++) {
        DirEntry *e = &list.items[i];
        FileStat stat;
        Str path;
        if (!e->is_link) continue;
        TRY(path_join(ed->scratch, dir, e->name, &path));
        e->is_dir = file_stat(ed->scratch, path, &stat) == CX_OK && stat.is_dir;
    }
    sort_array(list.items, list.len, sizeof list.items[0], by_kind_and_name, NULL);
    st = ARRAY_RESERVE(a, &x->nodes, first + list.len);
    for (i = 0; st == CX_OK && i < list.len; i++) {
        ExplorerNode n = {0};
        n.parent = node;
        n.depth = x->nodes.items[node].depth + 1;
        n.is_dir = list.items[i].is_dir;
        st = str_copy(a, list.items[i].name, &n.name);
        if (st == CX_OK) x->nodes.items[x->nodes.len++] = n;
    }
    arena_reset(&x->listing);
    if (st != CX_OK) {
        x->nodes.len = first;
        return ERR(err, st, "cannot list %.*s: %s", (int)shown.len, (const char *)shown.ptr,
                   status_name(st));
    }
    x->nodes.items[node].first = (i32)first;
    x->nodes.items[node].count = (i32)list.len;
    x->nodes.items[node].read = true;
    return CX_OK;
}

// The entry of directory `dir` called `name`, or -1.
static i32 find_child(const Explorer *x, i32 dir, Str name) {
    const ExplorerNode *d = &x->nodes.items[dir];
    i32 i;
    for (i = d->first; i < d->first + d->count; i++) {
        if (str_eq(x->nodes.items[i].name, name)) return i;
    }
    return -1;
}

// Opens directory `node`, reading it the first time.
static Status open_dir(Editor *ed, i32 node, Err *err) {
    Explorer *x = &ed->explorer;
    if (x->nodes.items[node].depth >= EXPLORER_DEPTH_MAX) {
        return ERR(err, CX_ERR_OVERFLOW, "directories more than %d deep are not opened",
                   EXPLORER_DEPTH_MAX);
    }
    if (!x->nodes.items[node].read) TRY(read_dir(ed, node, err));
    x->nodes.items[node].open = true;
    return CX_OK;
}

// Builds the tree of `root` afresh in the other arena. If `root` is the root
// already, each directory that was open is read again and opened, and the row
// chosen stays chosen, or failing that the nearest directory above it that is
// still there; one that cannot be read now is left closed. Reserves the arenas
// the first time. If the root cannot be read, the tree is left as it was.
static Status rebuild(Editor *ed, Str root, Err *err) {
    Explorer *x = &ed->explorer;
    ExplorerNodes before = x->nodes;
    Str root_before = x->root;
    i32 slot_before = x->slot, chosen = x->selected, way[EXPLORER_DEPTH_MAX + 1], way_len = 0, i;
    bool same = x->root.len > 0 && str_eq(root, x->root);
    ExplorerNode top = {0};
    ARRAY_OF(Pair) pairs = {0};
    Pair pair = {0, 0};
    isize q;
    Status st = CX_OK;

    if (!x->arenas[0].base) {
        st = arena_init(&x->arenas[0], EXPLORER_TREE_BYTES);
        if (st == CX_OK) st = arena_init(&x->arenas[1], EXPLORER_TREE_BYTES);
        if (st == CX_OK) st = arena_init(&x->listing, EXPLORER_LIST_BYTES);
        if (st != CX_OK) {
            arena_destroy(&x->arenas[0]);
            arena_destroy(&x->arenas[1]);
            arena_destroy(&x->listing);
            return ERR(err, st, "cannot reserve memory for the explorer");
        }
    }
    for (i = same ? chosen : 0; i > 0; i = before.items[i].parent) way[way_len++] = i;

    x->slot = 1 - x->slot;
    arena_reset(&x->arenas[x->slot]);
    x->nodes = (ExplorerNodes){0};
    x->selected = 0;
    top.parent = -1;
    top.is_dir = true;
    top.open = true;
    st = str_copy(&x->arenas[x->slot], root, &x->root);
    if (st == CX_OK) st = ARRAY_PUSH(&x->arenas[x->slot], &x->nodes, &top);
    if (st == CX_OK) st = read_dir(ed, 0, err);
    if (st != CX_OK) {
        x->slot = slot_before;
        x->nodes = before;
        x->root = root_before;
        x->selected = chosen;
        return err && err->msg[0] == 0 ? ERR(err, st, "cannot list the files: %s", status_name(st))
                                       : st;
    }

    if (same) st = ARRAY_PUSH(ed->scratch, &pairs, &pair);
    for (q = 0; st == CX_OK && q < pairs.len; q++) {
        const ExplorerNode *dir = &before.items[pairs.items[q].before];
        i32 k;
        for (k = dir->first; st == CX_OK && k < dir->first + dir->count; k++) {
            i32 now;
            if (!before.items[k].open && k != chosen) continue;
            now = find_child(x, pairs.items[q].after, before.items[k].name);
            if (now < 0) continue;
            for (i = 0; i < way_len; i++) {
                if (way[i] == k) x->selected = now;
            }
            if (!before.items[k].open || !x->nodes.items[now].is_dir ||
                read_dir(ed, now, NULL) != CX_OK) {
                continue;
            }
            x->nodes.items[now].open = true;
            pair = (Pair){k, now};
            st = ARRAY_PUSH(ed->scratch, &pairs, &pair);
        }
    }
    if (x->selected == 0 && x->nodes.items[0].count > 0) x->selected = x->nodes.items[0].first;
    arena_reset(&x->arenas[slot_before]);
    return st;
}

// The rows of the tree, top to bottom: the entries of the root, each open
// directory's below it.
static Status list_rows(const Explorer *x, Arena *a, Rows *out) {
    i32 dirs[EXPLORER_DEPTH_MAX + 1], at[EXPLORER_DEPTH_MAX + 1], top = 0;
    *out = (Rows){0};
    if (x->nodes.len == 0) return CX_OK;
    dirs[0] = 0;
    at[0] = 0;
    while (top >= 0) {
        const ExplorerNode *dir = &x->nodes.items[dirs[top]];
        i32 child;
        if (at[top] >= dir->count) {
            top--;
            continue;
        }
        child = dir->first + at[top]++;
        TRY(ARRAY_PUSH(a, out, &child));
        if (x->nodes.items[child].open) {
            top++;
            dirs[top] = child;
            at[top] = 0;
        }
    }
    return CX_OK;
}

// Where the row chosen is among `rows`, or -1.
static isize chosen_row(const Explorer *x, const Rows *rows) {
    isize i;
    for (i = 0; i < rows->len; i++) {
        if (rows->items[i] == x->selected) return i;
    }
    return -1;
}

// Chooses the entry at `path` (a full path, or one from the working
// directory), opening the directories on the way.
static Status choose_path(Editor *ed, Str path, Err *err) {
    Explorer *x = &ed->explorer;
    Str full = path, rel, shown;
    isize at = 0;
    i32 node = 0;

    if (!path_is_absolute(full)) TRY(path_join(ed->scratch, ed->cwd, full, &full));
    TRY(path_normalize(ed->scratch, full, &full));
    shown = editor_display_path(ed, full);
    if (!path_relative(full, x->root, &rel)) {
        return ERR(err, CX_ERR_NOT_FOUND, "%.*s is not below the explorer's root", (int)shown.len,
                   (const char *)shown.ptr);
    }
    while (at < rel.len) {
        isize end = at;
        Str step;
        while (end < rel.len && !path_is_sep(rel.ptr[end])) end++;
        step = (Str){rel.ptr + at, end - at};
        at = end + 1;
        if (step.len == 0 || str_eq(step, S("."))) continue;
        if (x->nodes.items[node].is_dir) TRY(open_dir(ed, node, err));
        node = x->nodes.items[node].is_dir ? find_child(x, node, step) : -1;
        if (node < 0) {
            return ERR(err, CX_ERR_NOT_FOUND, "%.*s is hidden or ignored in the explorer",
                       (int)shown.len, (const char *)shown.ptr);
        }
    }
    if (node > 0) x->selected = node;
    return CX_OK;
}

// Shows the explorer, reading its tree: from the working directory if that
// is not its root, else again from its root.
static Status show(Editor *ed, Err *err) {
    if (ed->cwd.len == 0) return ERR(err, CX_ERR_NOT_FOUND, "the working directory is not known");
    TRY(rebuild(ed, ed->cwd, err));
    ed->panel.shown = true;
    return CX_OK;
}

Status explorer_toggle(Editor *ed) {
    Err err = {0};
    if (ed->panel.shown) {
        ed->panel.shown = false;
        ed->panel.focused = false;
        return CX_OK;
    }
    TRY(said(ed, show(ed, &err), &err));
    ed->panel.focused = true;
    return CX_OK;
}

Status explorer_focus(Editor *ed) {
    Err err = {0};
    if (!ed->panel.shown) TRY(said(ed, show(ed, &err), &err));
    ed->panel.focused = true;
    return CX_OK;
}

Status explorer_reveal(Editor *ed) {
    Err err = {0};
    if (ed->doc->path.len == 0) {
        editor_message(ed, true, "This buffer has no file");
        return CX_ERR_NOT_FOUND;
    }
    TRY(explorer_focus(ed));
    return said(ed, choose_path(ed, ed->doc->path, &err), &err);
}

Status explorer_leave(Editor *ed) {
    ed->panel.focused = false;
    return CX_OK;
}

// Chooses the row `by` rows below the one chosen (above for a negative
// `by`), or the first or last there is.
static Status move(Editor *ed, isize by) {
    Explorer *x = &ed->explorer;
    Rows rows;
    isize at;
    TRY(list_rows(x, ed->scratch, &rows));
    if (rows.len == 0) return CX_OK;
    at = num_clamp(num_max(chosen_row(x, &rows), 0) + by, 0, rows.len - 1);
    x->selected = rows.items[at];
    return CX_OK;
}

Status explorer_next(Editor *ed) {
    return move(ed, 1);
}

Status explorer_previous(Editor *ed) {
    return move(ed, -1);
}

Status explorer_page_down(Editor *ed) {
    return move(ed, num_max(ed->explorer.rows_shown, 1));
}

Status explorer_page_up(Editor *ed) {
    return move(ed, -num_max(ed->explorer.rows_shown, 1));
}

Status explorer_first(Editor *ed) {
    return move(ed, -ed->explorer.nodes.len);
}

Status explorer_last(Editor *ed) {
    return move(ed, ed->explorer.nodes.len);
}

Status explorer_open(Editor *ed) {
    Explorer *x = &ed->explorer;
    Err err = {0};
    Str path;
    if (x->selected <= 0) return CX_OK;
    if (x->nodes.items[x->selected].is_dir) {
        if (x->nodes.items[x->selected].open) {
            x->nodes.items[x->selected].open = false;
            return CX_OK;
        }
        return said(ed, open_dir(ed, x->selected, &err), &err);
    }
    TRY(node_path(x, ed->scratch, x->selected, true, &path));
    TRY(editor_go_to_file(ed, path));
    ed->panel.focused = false;
    return CX_OK;
}

Status explorer_close_dir(Editor *ed) {
    Explorer *x = &ed->explorer;
    i32 node = x->selected;
    if (node <= 0) return CX_OK;
    if (!x->nodes.items[node].open) node = x->nodes.items[node].parent;
    if (node <= 0) return CX_OK;
    x->nodes.items[node].open = false;
    x->selected = node;
    return CX_OK;
}

// Opens the command line on `command` and the path of `node` from the root,
// with a separator after it if `as_dir`; the root's is empty.
static Status prompt_for(Editor *ed, const char *command, i32 node, bool as_dir) {
    Explorer *x = &ed->explorer;
    StrBuf line;
    Str full, rel;
    strbuf_init(&line, ed->scratch);
    TRY(strbuf_appendf(&line, "%s ", command));
    if (node > 0) {
        TRY(node_path(x, ed->scratch, node, true, &full));
        if (path_relative(full, x->root, &rel)) TRY(strbuf_append(&line, rel));
        if (as_dir) TRY(strbuf_append_byte(&line, CX_DIR_SEP));
    }
    return command_open_prompt(ed, PROMPT_COMMAND, strbuf_str(&line));
}

Status explorer_new(Editor *ed) {
    Explorer *x = &ed->explorer;
    i32 dir = x->selected;
    if (dir > 0 && !x->nodes.items[dir].is_dir) dir = x->nodes.items[dir].parent;
    return prompt_for(ed, "explorer-new", dir, true);
}

Status explorer_rename(Editor *ed) {
    if (ed->explorer.selected <= 0) return CX_OK;
    return prompt_for(ed, "explorer-rename", ed->explorer.selected, false);
}

Status explorer_delete(Editor *ed) {
    return explorer_typed_delete(ed, (Str){0});
}

Status explorer_refresh(Editor *ed) {
    Err err = {0};
    if (!ed->panel.shown) return CX_OK;
    return said(ed, rebuild(ed, ed->explorer.root, &err), &err);
}

Status explorer_toggle_hidden(Editor *ed) {
    ed->explorer.show_hidden = !ed->explorer.show_hidden;
    editor_message(ed, false, "Hidden files %s", ed->explorer.show_hidden ? "shown" : "left out");
    return explorer_refresh(ed);
}

// --- Changes to the disk -------------------------------------------------------

// `argument` as a full path: as it is if it is one (after a leading "~"),
// else below the root, or the working directory before the explorer was
// first shown.
static Status resolve(Editor *ed, Str argument, Str *out) {
    Str base = ed->explorer.root.len > 0 ? ed->explorer.root : ed->cwd;
    *out = (Str){0};
    TRY(path_expand_home(ed->scratch, argument, ed->home, &argument));
    if (!path_is_absolute(argument)) TRY(path_join(ed->scratch, base, argument, &argument));
    return path_normalize(ed->scratch, argument, out);
}

// Asks `question` in the dialog, with one answer, `label`: the typed command
// `command` with `argument`. CX_ERR_BUSY once asked.
static Status ask(Editor *ed, Str question, const char *command, Str argument, Str label) {
    PopupAnswer answer = {label, {0}};
    StrBuf line;
    strbuf_init(&line, ed->scratch);
    TRY(strbuf_appendf(&line, "%s %.*s", command, (int)argument.len, (const char *)argument.ptr));
    answer.line = strbuf_str(&line);
    TRY(popup_ask(ed, question, &answer, 1));
    return CX_ERR_BUSY;
}

// After a change to the disk, made or failed (`st`, `err`): says what went
// wrong, and reads the tree again if it is shown, choosing `chosen` if that is
// not empty. Where `chosen` is not listed (hidden or ignored), the row chosen
// is what reading the tree again left.
static Status after_change(Editor *ed, Status st, const Err *err, Str chosen) {
    Err tree = {0};
    if (st != CX_OK) editor_message(ed, true, "%s", err->msg);
    if (!ed->panel.shown) return st;
    if (rebuild(ed, ed->explorer.root, &tree) != CX_OK) {
        editor_message(ed, true, "%s", tree.msg);
    } else if (st == CX_OK && chosen.len > 0) {
        // Not listed (hidden or ignored): the row chosen stays as rebuild left it.
        Status ignored = choose_path(ed, chosen, NULL);
        (void)ignored;
    }
    return st;
}

static Status create(Editor *ed, Str argument, bool force) {
    bool is_dir = argument.len > 0 && path_is_sep(argument.ptr[argument.len - 1]);
    Err err = {0};
    StrBuf question;
    Str path, shown;
    File f;
    Status st;

    if (argument.len == 0) {
        editor_message(ed, true, "explorer-new needs a name");
        return CX_ERR_INVALID_ARG;
    }
    TRY(resolve(ed, argument, &path));
    shown = editor_display_path(ed, path);
    if (file_exists(ed->scratch, path) || dir_exists(ed->scratch, path)) {
        editor_message(ed, true, "%.*s already exists", (int)shown.len, (const char *)shown.ptr);
        return CX_ERR_EXISTS;
    }
    if (!force) {
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "Create the %s %.*s?", is_dir ? "directory" : "file",
                           (int)shown.len, (const char *)shown.ptr));
        return ask(ed, strbuf_str(&question), "explorer-new!", argument, S("Create"));
    }
    st = dir_create_all(ed->scratch, is_dir ? path : path_dir(path));
    if (st != CX_OK) {
        st = ERR(&err, st, "cannot create %.*s: %s", (int)shown.len, (const char *)shown.ptr,
                 status_name(st));
    } else if (!is_dir) {
        st = file_open(ed->scratch, path, FILE_CREATE_NEW, &f, &err);
        file_close(&f);
    }
    if (st == CX_OK) editor_message(ed, false, "Created %.*s", (int)shown.len, (const char *)shown.ptr);
    return after_change(ed, st, &err, path);
}

Status explorer_typed_new(Editor *ed, Str argument) {
    return create(ed, argument, false);
}

Status explorer_typed_new_force(Editor *ed, Str argument) {
    return create(ed, argument, true);
}

// Renames the entry chosen to `argument`. The buffers of the files that move
// (the file itself, by identity; or those below the directory, by their full
// paths) are given the new names.
static Status rename_entry(Editor *ed, Str argument, bool force) {
    Explorer *x = &ed->explorer;
    Err err = {0};
    StrBuf question;
    Str from, to, from_shown, to_shown, *new_paths;
    Buffer **moved;
    isize count = 0, i;
    bool is_dir;
    Status st;

    if (!ed->panel.shown || x->selected <= 0) {
        editor_message(ed, true, "Nothing is chosen in the explorer");
        return CX_ERR_NOT_FOUND;
    }
    if (argument.len == 0) {
        editor_message(ed, true, "explorer-rename needs a name");
        return CX_ERR_INVALID_ARG;
    }
    is_dir = x->nodes.items[x->selected].is_dir;
    TRY(node_path(x, ed->scratch, x->selected, true, &from));
    TRY(path_normalize(ed->scratch, from, &from));
    TRY(resolve(ed, argument, &to));
    from_shown = editor_display_path(ed, from);
    to_shown = editor_display_path(ed, to);
    if ((file_exists(ed->scratch, to) || dir_exists(ed->scratch, to)) &&
        !file_same(ed->scratch, from, to)) {
        editor_message(ed, true, "%.*s already exists", (int)to_shown.len, (const char *)to_shown.ptr);
        return CX_ERR_EXISTS;
    }
    if (!force) {
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "Rename %.*s to %.*s?", (int)from_shown.len,
                           (const char *)from_shown.ptr, (int)to_shown.len,
                           (const char *)to_shown.ptr));
        return ask(ed, strbuf_str(&question), "explorer-rename!", argument, S("Rename"));
    }

    moved = ARENA_ARRAY(ed->scratch, Buffer *, ed->buffer_count);
    new_paths = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
    if (!moved || !new_paths) return CX_ERR_OOM;
    if (!is_dir) {
        moved[0] = editor_buffer_for_path(ed, from);
        new_paths[0] = to;
        count = moved[0] ? 1 : 0;
    }
    for (i = 0; is_dir && i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        Str path = b->doc.path, below;
        if (path.len == 0) continue;
        if (!path_is_absolute(path)) TRY(path_join(ed->scratch, ed->cwd, path, &path));
        TRY(path_normalize(ed->scratch, path, &path));
        if (!path_relative(path, from, &below)) continue;
        TRY(path_join(ed->scratch, to, below, &new_paths[count]));
        moved[count++] = b;
    }
    st = file_rename(ed->scratch, from, to, &err);
    for (i = 0; st == CX_OK && i < count; i++) {
        language_servers_closing(ed, moved[i]);
        st = document_respell_path(&moved[i]->doc, new_paths[i]);
        if (st != CX_OK) {
            st = ERR(&err, st, "renamed, but its buffer still has the old name: %s",
                     status_name(st));
        }
    }
    if (st == CX_OK) {
        editor_message(ed, false, "Renamed %.*s to %.*s", (int)from_shown.len,
                       (const char *)from_shown.ptr, (int)to_shown.len, (const char *)to_shown.ptr);
    }
    return after_change(ed, st, &err, to);
}

Status explorer_typed_rename(Editor *ed, Str argument) {
    return rename_entry(ed, argument, false);
}

Status explorer_typed_rename_force(Editor *ed, Str argument) {
    return rename_entry(ed, argument, true);
}

// Deletes `argument`, or the entry chosen. A directory must be empty. A link
// is deleted, not what it leads to; one to a directory that the system will
// not delete as a file (Windows) is deleted as a directory.
static Status delete_entry(Editor *ed, Str argument, bool force) {
    Explorer *x = &ed->explorer;
    Err err = {0};
    StrBuf question;
    Str path, shown, target, rel = {0};
    bool is_dir, is_link;
    Status st;

    if (argument.len > 0) {
        TRY(resolve(ed, argument, &path));
    } else if (ed->panel.shown && x->selected > 0) {
        TRY(node_path(x, ed->scratch, x->selected, true, &path));
    } else {
        editor_message(ed, true, "Nothing is chosen in the explorer");
        return CX_ERR_NOT_FOUND;
    }
    shown = editor_display_path(ed, path);
    is_dir = dir_exists(ed->scratch, path);
    is_link = file_follow_links(ed->scratch, path, &target) == CX_OK && !str_eq(target, path);
    if (!is_dir && !is_link && !file_exists(ed->scratch, path)) {
        editor_message(ed, true, "%.*s does not exist", (int)shown.len, (const char *)shown.ptr);
        return CX_ERR_NOT_FOUND;
    }
    if (is_dir && !is_link) {
        ArenaMark mark = arena_mark(ed->scratch);
        DirList inside;
        bool empty;
        st = dir_read(ed->scratch, path, &inside, &err);
        empty = inside.len == 0;
        arena_rewind(mark);
        if (st != CX_OK) return said(ed, st, &err);
        if (!empty) {
            editor_message(ed, true, "%.*s is not empty: only empty directories are deleted",
                           (int)shown.len, (const char *)shown.ptr);
            return CX_ERR_UNSUPPORTED;
        }
    }
    if (!force) {
        if (argument.len == 0 && !path_relative(path, x->root, &rel)) rel = path;
        strbuf_init(&question, ed->scratch);
        TRY(strbuf_appendf(&question, "Delete the %s %.*s?", is_dir && !is_link ? "directory" : "file",
                           (int)shown.len, (const char *)shown.ptr));
        return ask(ed, strbuf_str(&question), "explorer-delete!", argument.len > 0 ? argument : rel,
                   S("Delete"));
    }
    st = is_dir && !is_link ? dir_remove(ed->scratch, path) : file_remove(ed->scratch, path);
    if (st != CX_OK && is_dir && is_link) st = dir_remove(ed->scratch, path);
    if (st != CX_OK) {
        st = ERR(&err, st, "cannot delete %.*s: %s", (int)shown.len, (const char *)shown.ptr,
                 status_name(st));
    } else {
        editor_message(ed, false, "Deleted %.*s", (int)shown.len, (const char *)shown.ptr);
    }
    return after_change(ed, st, &err, (Str){0});
}

Status explorer_typed_delete(Editor *ed, Str argument) {
    return delete_entry(ed, argument, false);
}

Status explorer_typed_delete_force(Editor *ed, Str argument) {
    return delete_entry(ed, argument, true);
}

// --- Drawing -------------------------------------------------------------------

Status explorer_render(Editor *ed, Grid *g, LayerFrame *f) {
    static const u8 SEPARATOR[1] = {CX_DIR_SEP};
    Explorer *x = &ed->explorer;
    bool focused = explorer_focused(ed);
    LayoutRect panel, in;
    Str title = path_base(x->root);
    Rows rows;
    isize at, i;
    i32 height;

    panel_place(ed, &panel);
    if (panel.width == 0) return CX_OK;
    grid_fill(g, panel.x, panel.y, panel.width, panel.height, ed->theme.text);
    TRY(panel_draw_edge(g, panel, ed->theme.status, &in));
    grid_fill(g, in.x, in.y, in.width, 1, ed->theme.status);
    TRY(grid_put_text_within(g, in.x + 1, in.y, in.width - 1, title.len > 0 ? title : x->root,
                             ed->theme.status, NULL));
    if (focused) f->cursor =(ViewCursor){0, 0, false};
    height = in.height - 1;
    x->rows_shown = height;
    TRY(list_rows(x, ed->scratch, &rows));
    at = chosen_row(x, &rows);
    if (at >= 0 && at < x->scroll) x->scroll = (i32)at;
    if (at >= 0 && at >= x->scroll + height) x->scroll = (i32)(at - height + 1);
    x->scroll = (i32)num_clamp(x->scroll, 0, num_max(rows.len - height, 0));
    for (i = 0; i < height && x->scroll + i < rows.len; i++) {
        i32 node = rows.items[x->scroll + i], y = in.y + 1 + (i32)i;
        const ExplorerNode *n = &x->nodes.items[node];
        i32 indent = (i32)num_min((isize)(n->depth - 1) * 2, in.width / 2);
        Style style = node != x->selected ? ed->theme.text
                      : focused           ? ed->theme.picker_selected
                                          : ed->theme.selection;
        Str marker = !n->is_dir             ? S(" ")
                     : g->ambiguous_wide    ? (n->open ? S("-") : S("+"))
                     : n->open              ? S("\xE2\x96\xBE")
                                            : S("\xE2\x96\xB8");
        Str name = n->name;
        if (n->is_dir) TRY(str_concat(ed->scratch, name, (Str){SEPARATOR, 1}, &name));
        if (node == x->selected) grid_fill(g, in.x, y, in.width, 1, style);
        TRY(grid_put_text_within(g, in.x + indent, y, in.width - indent, marker, style, NULL));
        TRY(grid_put_text_within(g, in.x + indent + 2, y, in.width - indent - 2, name, style, NULL));
    }
    return CX_OK;
}
