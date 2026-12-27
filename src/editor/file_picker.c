#include "editor/file_picker.h"

#include "core/path.h"
#include "core/str.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/workspace.h"
#include "platform/os.h"

// The file an item names, from its top.
static Status place_of_file(Editor *ed, const PickerItem *item, PickerPlace *out) {
    *out = (PickerPlace){0, {0}, -1, 0};
    if (ed->file_picker.root.len == 0) {
        out->path = item->text;
        return CX_OK;
    }
    return path_join(ed->scratch, ed->file_picker.root, item->text, &out->path);
}

static Status open_picked_file(Editor *ed, const PickerItem *item) {
    PickerPlace where;
    TRY(place_of_file(ed, item, &where));
    return editor_go_to_file(ed, where.path);
}

static bool picker_is_ours(const Editor *ed) {
    return ed->mode == MODE_PICKER && ed->picker.accept == open_picked_file;
}

// Puts the files open in a buffer below the picker's root first in the
// picker, with nothing yet known of whether the walk will find them.
static Status add_open_files(Editor *ed) {
    Str root = ed->file_picker.root.len > 0 ? ed->file_picker.root : ed->cwd;
    ArenaMark mark = arena_mark(ed->scratch);
    isize b, k;

    ed->file_picker.open_count = 0;
    for (b = 0; b < ed->buffer_count; b++) {
        Str path = ed->buffers[b]->doc.path, below;
        u8 *slashed;
        if (path.len == 0) continue;
        if (!path_is_absolute(path)) TRY(path_join(ed->scratch, ed->cwd, path, &path));
        if (!path_relative(path, root, &below)) continue;
        slashed = arena_push(ed->scratch, (usize)below.len, 1);
        if (!slashed) return CX_ERR_OOM;
        for (k = 0; k < below.len; k++) slashed[k] = path_is_sep(below.ptr[k]) ? '/' : below.ptr[k];
        TRY(picker_add(&ed->picker, (Str){slashed, below.len}, ed->picker.count));
    }
    arena_rewind(mark);
    ed->file_picker.open_count = ed->picker.count;
    return CX_OK;
}

// Adds what a walk found to the picker, but for the files open in a buffer,
// which are there already.
static Status add_batch(Editor *ed, const FileWalk *walk) {
    isize i, k;
    for (i = 0; i < walk->count; i++) {
        bool open = false;
        for (k = 0; k < ed->file_picker.open_count && !open; k++) {
            open = str_eq(ed->picker.items[k].text, walk->paths[i]);
        }
        if (!open) TRY(picker_add(&ed->picker, walk->paths[i], ed->picker.count));
    }
    return CX_OK;
}

// --- In the background ----------------------------------------------------------

// Asked by the walker, on the worker: whether the job now running for the
// listing has been cancelled.
static bool walk_stopped(void *user) {
    const FileListing *l = user;
    return job_is_cancelled(l->working);
}

// On a worker thread: finds the next batch, in the listing's two arenas
// and the file system. The first job also makes the walker.
static void walk_work(Job *job, void *user) {
    FileListing *l = user;
    l->working = job;
    l->status = l->walker ? CX_OK
                          : file_walker_begin(&l->scratch, l->root, 0, l->show_hidden,
                                              walk_stopped, l, &l->walker, NULL);
    if (l->status == CX_OK) {
        l->status = file_walker_next(l->walker, &l->arena, FILE_PICKER_BATCH, &l->batch,
                                     &l->finished, NULL);
    }
}

static void walk_done(void *user, bool cancelled) {
    FileListing *l = user;
    Editor *ed = l->editor;
    Status st = l->status;
    Err err = {0};
    bool awaited = ed->file_picker.current == l;

    l->job = NULL;
    if (cancelled || !awaited || !picker_is_ours(ed)) {
        l->running = false;
        if (awaited) ed->file_picker.current = NULL;
        return;
    }
    if (st == CX_OK) st = add_batch(ed, &l->batch);
    if (st == CX_ERR_OOM) {
        // The picker is full: it lists what it holds, and the walk is let go.
        l->batch.truncated = true;
        l->finished = true;
        st = CX_OK;
    }
    l->found += l->batch.count;
    if (st == CX_OK && l->finished) {
        st = picker_set_note(&ed->picker, l->batch.truncated ? S("(there are more)") : S(""));
        if (st == CX_ERR_OOM) {
            ed->picker.note = (Str){0};
            st = CX_OK;
        }
    } else if (st == CX_OK) {
        arena_reset(&l->arena);
        l->batch = (FileWalk){0};
        st = job_start(ed->loop, walk_work, walk_done, l, &l->job, &err);
        if (st == CX_OK) {
            editor_wake(ed);
            return;
        }
    }
    l->running = false;
    ed->file_picker.current = NULL;
    if (st != CX_OK) {
        editor_close_picker(ed);
        editor_message(ed, true, "cannot list the files: %s", err.msg[0] ? err.msg : status_name(st));
    } else if (l->found == 0 && ed->picker.count == 0) {
        editor_close_picker(ed);
        editor_message(ed, true, "No files here");
    }
    editor_wake(ed);
}

static Status start_walk(Editor *ed, Str root) {
    FilePicker *fp = &ed->file_picker;
    FileListing *l = NULL;
    Err err = {0};
    Status st = CX_OK;
    isize i;

    for (i = 0; i < FILE_PICKER_LISTINGS && !l; i++) {
        if (!fp->listings[i].running) l = &fp->listings[i];
    }
    if (!l) {
        // Every one is still coming to a stop, which takes them a moment.
        editor_close_picker(ed);
        editor_message(ed, true, "Still busy with the last file list; try again");
        return CX_OK;
    }
    if (!l->arena.base) st = arena_init(&l->arena, FILE_PICKER_WALK_BYTES);
    if (st == CX_OK && !l->scratch.base) st = arena_init(&l->scratch, FILE_PICKER_WALK_BYTES);
    if (st != CX_OK) return st;
    arena_reset(&l->arena);
    arena_reset(&l->scratch);
    l->editor = ed;
    l->show_hidden = fp->show_hidden;
    l->walker = NULL;
    l->batch = (FileWalk){0};
    l->finished = false;
    l->found = 0;
    l->status = CX_OK;
    TRY(str_copy(&l->scratch, root, &l->root));
    st = job_start(ed->loop, walk_work, walk_done, l, &l->job, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return st;
    }
    l->running = true;
    fp->current = l;
    return CX_OK;
}

void file_picker_stop(Editor *ed) {
    FileListing *l = ed->file_picker.current;
    Status st;
    if (!l) return;
    job_cancel(l->job);
    ed->file_picker.current = NULL;
    // The picker may be shown again as it was left (last_picker).
    if (picker_is_ours(ed)) {
        st = picker_set_note(&ed->picker, S("(not all listed)"));
        if (st != CX_OK) ed->picker.note = (Str){0};
    }
}

isize file_picker_running(const Editor *ed) {
    isize i, running = 0;
    for (i = 0; i < FILE_PICKER_LISTINGS; i++) running += ed->file_picker.listings[i].running;
    return running;
}

void file_picker_destroy(Editor *ed) {
    isize i;
    ASSERT(file_picker_running(ed) == 0);
    for (i = 0; i < FILE_PICKER_LISTINGS; i++) {
        FileListing *l = &ed->file_picker.listings[i];
        if (l->arena.base) arena_destroy(&l->arena);
        if (l->scratch.base) arena_destroy(&l->scratch);
    }
    ed->file_picker = (FilePicker){0};
}

// --- Opening --------------------------------------------------------------------

Status file_picker_open(Editor *ed, Str from, bool from_workspace_root) {
    FilePicker *fp = &ed->file_picker;
    Str cwd, start = from, root;
    Err err = {0};
    Status st;

    file_picker_stop(ed);
    TRY(os_cwd(ed->scratch, &cwd));
    if (start.len == 0) start = cwd;
    if (!path_is_absolute(start)) TRY(path_join(ed->scratch, cwd, start, &start));
    root = start;
    if (from_workspace_root) TRY(workspace_root(ed->scratch, ed->scratch, start, &root));

    TRY(picker_begin(&ed->picker, "Open file", open_picked_file));
    ed->picker.cut_left = true;
    ed->picker.glob_terms = true;
    ed->picker.place = place_of_file;
    // Paths from the current directory open as they stand, and keep their
    // short names; from anywhere else they need the root in front.
    fp->root = (Str){0};
    if (!str_eq(root, cwd)) TRY(str_copy(&ed->picker.arena, root, &fp->root));

    TRY(add_open_files(ed));
    if (ed->loop) {
        TRY(start_walk(ed, root));
        if (!fp->current) return CX_OK; // it could not be started, and has said why
        TRY(picker_set_note(&ed->picker, S("(listing)")));
        return editor_open_picker(ed, NULL);
    }
    {
        FileWalk walk;
        st = file_walk(&ed->picker.arena, ed->scratch, root, FILE_PICKER_MAX_FILES_ALONE,
                       fp->show_hidden, NULL, NULL, &walk, &err);
        if (st != CX_OK) {
            editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
            return st;
        }
        TRY(add_batch(ed, &walk));
        TRY(picker_set_note(&ed->picker, walk.truncated ? S("(there are more)") : S("")));
    }
    return editor_open_picker(ed, "No files here");
}

Status file_picker_toggle_hidden(const CommandContext *cc) {
    Editor *ed = cc->ed;
    FilePicker *fp = &ed->file_picker;
    Str root = fp->root.len > 0 ? fp->root : ed->cwd, query;

    if (!picker_is_ours(ed)) {
        editor_message(ed, true, "Only the file list can show hidden files");
        return CX_OK;
    }
    TRY(str_copy(ed->scratch, root, &root));
    TRY(str_copy(ed->scratch, line_edit_text(&ed->picker.query), &query));
    fp->show_hidden = !fp->show_hidden;
    TRY(file_picker_open(ed, root, false));
    if (ed->mode != MODE_PICKER) return CX_OK;
    TRY(line_edit_insert(&ed->picker.query, query));
    return picker_filter(&ed->picker);
}
