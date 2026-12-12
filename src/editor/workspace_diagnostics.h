// WorkspaceDiagnostics: what one language server has said is wrong with
// files that are not open in it, for the picker of every diagnostic.
//
// A file open in the server has its diagnostics in its document
// (editor/diagnostics.h), as byte offsets that move with the text. A file
// that is not open has no text here to give offsets in: what is said of it is
// kept as the server said it, places in its own counting along a line, until
// the file is read. A server's report on a file replaces what was kept of it;
// an empty one drops it.
//
// What is kept is bounded, in files and in bytes: a report past either bound
// is not kept. Places and text are in two arenas; a report goes in the one in
// use while it has room, and when it has not, what is kept is copied into the
// other, leaving behind what was replaced or dropped, and the two change
// places.
#ifndef CELIX_EDITOR_WORKSPACE_DIAGNOSTICS_H
#define CELIX_EDITOR_WORKSPACE_DIAGNOSTICS_H

#include "base/base.h"
#include "lsp/client.h"
#include "mem/arena.h"

// The most files kept, and about the most bytes their names and diagnostics
// take.
#define WORKSPACE_DIAGNOSTICS_FILES_MAX 2000
#define WORKSPACE_DIAGNOSTICS_BYTES MB(2)

// One thing said to be wrong with a file.
typedef struct WorkspaceDiagnostic {
    LspRange range; // as the server gave it: in its counting, in the file as it was read
    LspSeverity severity;
    Str message;
    Str code; // the server's name for the kind of problem; may be empty
} WorkspaceDiagnostic;

typedef struct WorkspaceFile {
    Str path; // a full path, made plain (path_normalize)
    const WorkspaceDiagnostic *items;
    isize count; // at least 1
} WorkspaceFile;

typedef struct WorkspaceDiagnostics {
    // The files, and all they hold, in `arenas[current]`; each arena is
    // reserved when first needed.
    Arena arenas[2];
    i32 current;
    WorkspaceFile *files; // room for WORKSPACE_DIAGNOSTICS_FILES_MAX
    isize count;
} WorkspaceDiagnostics;

// Replaces what is kept of the file at `path` (a full path, made plain) with a
// copy of `items`; with none, drops it. Paths are compared as path_relative
// compares them. CX_ERR_BUSY if they do not fit within the bounds, and
// CX_ERR_OOM if memory cannot be had for them: either way nothing is kept of
// the file, and the others are kept. With no items it cannot fail.
MUST_CHECK Status workspace_diagnostics_set(WorkspaceDiagnostics *w, Str path,
                                            const LspDiagnostic *items, isize count);
// What is kept of the file at `path`, compared as above, or NULL.
const WorkspaceFile *workspace_diagnostics_find(const WorkspaceDiagnostics *w, Str path);
// Drops every file. Keeps the memory for the next.
void workspace_diagnostics_clear(WorkspaceDiagnostics *w);
void workspace_diagnostics_destroy(WorkspaceDiagnostics *w);

#endif
