#include "editor/file_picker.h"

#include "core/path.h"
#include "core/str.h"
#include "editor/editor.h"
#include "editor/workspace.h"
#include "platform/os.h"

static Status open_picked_file(Editor *ed, const PickerItem *item) {
    Str path = item->text;
    Err err = {0};
    Status st;
    TRY(editor_record_jump(ed));
    if (ed->file_picker.root.len > 0) TRY(path_join(ed->scratch, ed->file_picker.root, path, &path));
    st = editor_open(ed, path, &err);
    if (st != CX_OK) editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    return st;
}

static bool picker_is_ours(const Editor *ed) {
    return ed->mode == MODE_PICKER && ed->picker.accept == open_picked_file;
}

// Puts what a walk found into the picker.
static Status fill(Editor *ed, const FileWalk *walk) {
    isize i;
    for (i = 0; i < walk->count; i++) TRY(picker_add(&ed->picker, walk->paths[i], i));
    return picker_set_note(&ed->picker, walk->truncated ? S("(there are more)") : S(""));
}

// --- In the background ----------------------------------------------------------

static bool walk_stopped(void *user) {
    return job_is_cancelled(user);
}

// On a worker thread: the listing's two arenas, and the file system.
static void walk_work(Job *job, void *user) {
    FileListing *l = user;
    l->status = file_walk(&l->arena, &l->scratch, l->root, l->max_files, walk_stopped, job,
                          &l->walk, NULL);
}

static void walk_done(void *user, bool cancelled) {
    FileListing *l = user;
    Editor *ed = l->editor;
    Status st = l->status;
    bool awaited = ed->file_picker.current == l;
    l->running = false;
    l->job = NULL;
    if (awaited) ed->file_picker.current = NULL;
    if (cancelled || !l->wanted || !awaited || !picker_is_ours(ed)) return;
    if (st == CX_OK) st = fill(ed, &l->walk);
    if (st != CX_OK) {
        editor_close_picker(ed);
        editor_message(ed, true, "cannot list the files: %s", status_name(st));
    } else if (l->walk.count == 0) {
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
    if (!l->arena.base) st = arena_init(&l->arena, GB(1));
    if (st == CX_OK && !l->scratch.base) st = arena_init(&l->scratch, GB(1));
    if (st != CX_OK) return st;
    arena_reset(&l->arena);
    arena_reset(&l->scratch);
    l->editor = ed;
    l->wanted = true;
    l->max_files = FILE_PICKER_MAX_FILES;
    l->walk = (FileWalk){0};
    l->status = CX_OK;
    TRY(str_copy(&l->arena, root, &l->root));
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
    if (!l) return;
    l->wanted = false;
    job_cancel(l->job);
    ed->file_picker.current = NULL;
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
    // Paths from the current directory open as they stand, and keep their
    // short names; from anywhere else they need the root in front.
    fp->root = (Str){0};
    if (!str_eq(root, cwd)) TRY(str_copy(&ed->picker.arena, root, &fp->root));

    if (ed->loop) {
        TRY(start_walk(ed, root));
        if (!fp->current) return CX_OK; // it could not be started, and has said why
        TRY(picker_set_note(&ed->picker, S("(listing)")));
        return editor_open_picker(ed, NULL);
    }
    {
        FileWalk walk;
        st = file_walk(&ed->picker.arena, ed->scratch, root, FILE_PICKER_MAX_FILES_ALONE, NULL,
                       NULL, &walk, &err);
        if (st != CX_OK) {
            editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
            return st;
        }
        TRY(fill(ed, &walk));
    }
    return editor_open_picker(ed, "No files here");
}
