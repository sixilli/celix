// Document: a text being edited. Its content, where the cursors are, its
// undo history, and the file it belongs to.
//
// All changes to the text go through document_apply. Commands build a
// Transaction and hand it over; this is the one place that updates the
// text, carries the selection along and records history.
//
// Undo steps: edits are gathered until document_commit is called, and
// everything since the previous commit becomes one undo step. The editor
// commits after each normal-mode command and on leaving insert mode, so
// that a burst of typing is undone as a whole.
#ifndef CELIX_EDITOR_DOCUMENT_H
#define CELIX_EDITOR_DOCUMENT_H

#include "base/base.h"
#include "core/history.h"
#include "core/rope.h"
#include "core/selection.h"
#include "core/transaction.h"
#include "editor/diagnostics.h"
#include "mem/arena.h"
#include "syntax/syntax.h"

typedef struct Document {
    RopePool *ropes;
    Rope text;
    Selection selection;
    History history;
    Str path;             // empty for a document with no file yet
    isize saved_revision; // the revision that matches the file on disk
    // The syntax tree, if the text is in a language the editor knows. It
    // is told of every change here; whoever wants to read it brings it up
    // to date first (syntax_update).
    Syntax syntax;

    // What a language server has said is wrong with the text, carried
    // along with every change.
    Diagnostics diagnostics;
    // The changes a language server has not been told of yet, composed
    // into one against `untold_base`, the text it was last told of.
    // Gathered only while `untold_tracking` is on (document_track_changes).
    // `untold_lost`: a change could not be kept, and the server must be
    // sent the whole text instead.
    bool untold_tracking;
    bool has_untold;
    bool untold_lost;
    ChangeSet untold;
    Rope untold_base;
    Arena untold_arena[2];
    i32 untold_slot;

    // Edits since the last commit, composed into one change.
    bool has_pending;
    ChangeSet pending;
    Rope pending_base;        // the text before the first of them
    Selection pending_before; // and the selection then

    // Each kind of data has its own lifetime, hence its own arena. Those in
    // pairs hold a value that is rebuilt on every edit: the new one is made
    // in the idle arena, which then becomes the live one.
    Arena meta;           // path
    Arena history_arena;  // grows for the life of the document
    Arena selection_arena[2];
    Arena pending_arena[2];
    Arena pending_before_arena;
    i32 selection_slot;
    i32 pending_slot;
} Document;

// An empty document with no path. `now_ms` stamps the initial revision.
MUST_CHECK Status document_init(Document *d, RopePool *ropes, i64 now_ms);
// Releases the text and all memory. Safe on a zeroed Document.
void document_destroy(Document *d);

// Replaces the content of a freshly initialised document with a file's.
// The path is remembered either way; if the file does not exist the result
// is CX_ERR_NOT_FOUND and the document stays empty, ready to be saved as a
// new file.
MUST_CHECK Status document_load(Document *d, Arena *scratch, Str path, i64 now_ms, Err *err);

// Says what language the text is in; NULL for none. If that is a change,
// the syntax tree is dropped and will be made again when next wanted.
void document_set_language(Document *d, Language *language);

// Starts gathering the changes made from now on, for a language server
// that has just been told of the text as it stands: the text becomes
// `untold_base`, and nothing is untold. Called again each time the server
// has been told of the changes.
MUST_CHECK Status document_track_changes(Document *d);
// Stops gathering them, and lets go of what was gathered.
void document_untrack_changes(Document *d);

// Changes the file the document belongs to. Nothing is written; the
// document counts as modified until it is saved there.
MUST_CHECK Status document_set_path(Document *d, Str path);

// Applies an edit. On failure the document is unchanged.
MUST_CHECK Status document_apply(Document *d, const Transaction *t);

// Moves the cursors without changing the text. The selection must fit the
// text; CX_ERR_INVALID_ARG otherwise.
MUST_CHECK Status document_set_selection(Document *d, const Selection *selection);

// Ends the current undo step. Does nothing if there are no edits to record.
MUST_CHECK Status document_commit(Document *d, i64 now_ms);

// `*out_moved` is false if there was nothing to undo or redo.
MUST_CHECK Status document_undo(Document *d, Arena *scratch, i64 now_ms, bool *out_moved);
MUST_CHECK Status document_redo(Document *d, Arena *scratch, i64 now_ms, bool *out_moved);

// Back or forward through the history in the order changes were made,
// across branches: `steps` revisions earlier or later than the current one.
MUST_CHECK Status document_earlier(Document *d, Arena *scratch, i64 now_ms, isize steps,
                                   bool *out_moved);
MUST_CHECK Status document_later(Document *d, Arena *scratch, i64 now_ms, isize steps,
                                 bool *out_moved);

// True if the text differs from what was last loaded or saved.
bool document_is_modified(const Document *d);

// Writes the text to the document's path, replacing the file in one step so
// that a failure part-way cannot damage what was there.
// CX_ERR_INVALID_ARG if the document has no path.
MUST_CHECK Status document_save(Document *d, Arena *scratch, i64 now_ms, Err *err);

#endif
