#include "editor/workspace_diagnostics.h"

#include "core/path.h"
#include "core/str.h"

// Each arena holds the list of files and, past it, up to the bound in bytes.
#define FILES_BYTES ((usize)WORKSPACE_DIAGNOSTICS_FILES_MAX * sizeof(WorkspaceFile))
#define RESERVE (FILES_BYTES + WORKSPACE_DIAGNOSTICS_BYTES)

// The index of the file at `path`, or -1.
static isize index_of(const WorkspaceDiagnostics *w, Str path) {
    isize i;
    Str rest;
    for (i = 0; i < w->count; i++) {
        if (path_relative(w->files[i].path, path, &rest) && str_eq(rest, S("."))) return i;
    }
    return -1;
}

// Gives `file`, whose items are `items`, in `a`, copies in `a` of its path and
// of its items' text, in place of the views they hold.
static Status own_text(Arena *a, WorkspaceFile *file, WorkspaceDiagnostic *items) {
    isize i;
    TRY(str_copy(a, file->path, &file->path));
    for (i = 0; i < file->count; i++) {
        TRY(str_copy(a, items[i].message, &items[i].message));
        TRY(str_copy(a, items[i].code, &items[i].code));
    }
    file->items = items;
    return CX_OK;
}

// What is kept of the file at `path`, made in `a` from `items`.
static Status keep(Arena *a, Str path, const LspDiagnostic *items, isize count,
                   WorkspaceFile *out) {
    WorkspaceDiagnostic *copies = ARENA_ARRAY(a, WorkspaceDiagnostic, count);
    isize i;
    *out = (WorkspaceFile){path, NULL, count};
    if (!copies) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        copies[i] = (WorkspaceDiagnostic){items[i].range, items[i].severity, items[i].message,
                                          items[i].code};
    }
    return own_text(a, out, copies);
}

// Copies every file into the other arena, leaving behind what is no longer
// kept, and makes it the one in use; or with none yet, makes the first. On
// failure the arena in use is as it was.
static Status move_over(WorkspaceDiagnostics *w) {
    Arena *next = &w->arenas[w->files ? 1 - w->current : w->current];
    WorkspaceFile *files;
    isize i;
    if (!next->base) TRY(arena_init(next, RESERVE));
    arena_reset(next);
    files = ARENA_ARRAY(next, WorkspaceFile, WORKSPACE_DIAGNOSTICS_FILES_MAX);
    if (!files) return CX_ERR_OOM;
    ASSERT(w->files || w->count == 0);
    for (i = 0; i < w->count; i++) {
        WorkspaceDiagnostic *items = ARENA_ARRAY(next, WorkspaceDiagnostic, w->files[i].count);
        if (!items) return CX_ERR_OOM;
        memcpy(items, w->files[i].items, (usize)w->files[i].count * sizeof *items);
        files[i] = w->files[i];
        TRY(own_text(next, &files[i], items));
    }
    w->current = (i32)(next - w->arenas);
    w->files = files;
    return CX_OK;
}

Status workspace_diagnostics_set(WorkspaceDiagnostics *w, Str path, const LspDiagnostic *items,
                                 isize count) {
    isize at = index_of(w, path);
    ArenaMark mark;
    Status st;
    if (at >= 0) {
        w->count--;
        memmove(&w->files[at], &w->files[at + 1], (usize)(w->count - at) * sizeof *w->files);
    }
    if (count == 0) return CX_OK;
    if (w->count == WORKSPACE_DIAGNOSTICS_FILES_MAX) return CX_ERR_BUSY;
    if (!w->files) TRY(move_over(w));
    ASSERT(w->files);
    mark = arena_mark(&w->arenas[w->current]);
    st = keep(&w->arenas[w->current], path, items, count, &w->files[w->count]);
    if (st != CX_OK) {
        // No room left: what was replaced or dropped is left behind, and it
        // is tried again with what that frees.
        arena_rewind(mark);
        TRY(move_over(w));
        mark = arena_mark(&w->arenas[w->current]);
        st = keep(&w->arenas[w->current], path, items, count, &w->files[w->count]);
        if (st != CX_OK) {
            arena_rewind(mark);
            return CX_ERR_BUSY;
        }
    }
    w->count++;
    return CX_OK;
}

const WorkspaceFile *workspace_diagnostics_find(const WorkspaceDiagnostics *w, Str path) {
    isize at = index_of(w, path);
    return at >= 0 ? &w->files[at] : NULL;
}

void workspace_diagnostics_clear(WorkspaceDiagnostics *w) {
    w->files = NULL;
    w->count = 0;
}

void workspace_diagnostics_destroy(WorkspaceDiagnostics *w) {
    isize i;
    for (i = 0; i < 2; i++) {
        if (w->arenas[i].base) arena_destroy(&w->arenas[i]);
    }
    *w = (WorkspaceDiagnostics){0};
}
