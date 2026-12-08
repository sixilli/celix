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
#include "platform/file.h"
#include "syntax/syntax.h"

typedef struct Document {
    RopePool *ropes;
    Rope text;
    Selection selection;
    History history;
    // How many times the history has been dropped to make room for a new
    // step (document_commit). A revision index taken before a drop means
    // nothing after it, so whoever keeps one keeps this count beside it.
    isize history_drops;
    Str path;             // empty for a document with no file yet
    isize saved_revision; // the revision that matches the file on disk; -1 if none
    // The file as it was when last read or written, to tell whether another
    // program has changed it since. `disk_known` is false when there is
    // nothing to go by (no file name, or a new one not yet written);
    // `disk_exists` is false for a file that was not there.
    bool disk_known;
    bool disk_exists;
    FileStat disk;
    // The last save wrote into the file itself, because a new file could
    // not be put in its place.
    bool saved_in_place;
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
    Arena history_arena;  // grows until full, then starts again (document_commit)
    Arena selection_arena[2];
    Arena pending_arena[2];
    Arena pending_before_arena;
    i32 selection_slot;
    i32 pending_slot;
} Document;

// What the undo history of an editor's document may take up.
#define DOCUMENT_HISTORY_SIZE GB(1)

// An empty document with no path, whose undo history may take up
// `history_size` bytes (DOCUMENT_HISTORY_SIZE but in tests). `now_ms` stamps
// the initial revision.
MUST_CHECK Status document_init(Document *d, RopePool *ropes, usize history_size, i64 now_ms);
// Releases the text and all memory. Safe on a zeroed Document.
void document_destroy(Document *d);

// Replaces the content of a freshly initialised document with a file's.
// The path is remembered either way; if the file does not exist the result
// is CX_ERR_NOT_FOUND and the document stays empty, ready to be saved as a
// new file.
MUST_CHECK Status document_load(Document *d, Arena *scratch, Str path, i64 now_ms, Err *err);

// Reads the document's file again and makes its text the document's, as one
// undo step (edits not yet recorded become a step of their own first, so
// even unsaved changes can be got back by undoing). The document then
// counts as saved, and what is known of the file is what was just read. The
// cursor stays at its line and byte column where the new text has them and
// is moved to the nearest place that exists otherwise; other selections are
// dropped. The syntax tree, diagnostics and language-server changes follow
// the edit like any other. If the file reads the same as the text, nothing
// is changed but the record of the file.
// CX_ERR_INVALID_ARG if the document has no path; CX_ERR_NOT_FOUND and the
// other errors of reading a file. On failure the document is unchanged.
MUST_CHECK Status document_reload(Document *d, Arena *scratch, i64 now_ms, Err *err);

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
// document counts as modified until it is saved there, and nothing is known
// of the file at the new path until then. An empty path makes it a scratch
// document again.
MUST_CHECK Status document_set_path(Document *d, Str path);

// Applies an edit. On failure the document is unchanged.
MUST_CHECK Status document_apply(Document *d, const Transaction *t);

// Moves the cursors without changing the text. The selection must fit the
// text; CX_ERR_INVALID_ARG otherwise.
MUST_CHECK Status document_set_selection(Document *d, const Selection *selection);

// Ends the current undo step. Does nothing if there are no edits to record.
// When the history is full, the steps before this one are dropped to make
// room (counted in `history_drops`); running out of room is not a failure.
MUST_CHECK Status document_commit(Document *d, i64 now_ms);

// The ways of choosing a revision to move to: one step back or forward along the current
// branch, or `steps` revisions earlier or later in the order changes were made, across
// branches.
typedef enum HistoryMove { HISTORY_UNDO, HISTORY_REDO, HISTORY_EARLIER, HISTORY_LATER } HistoryMove;

// `steps` is used by HISTORY_EARLIER and HISTORY_LATER only. `*out_moved` is false if there
// was nowhere to go.
MUST_CHECK Status document_history_move(Document *d, Arena *scratch, i64 now_ms, HistoryMove move,
                                        isize steps, bool *out_moved);

// True if the text differs from what was last loaded or saved.
bool document_is_modified(const Document *d);

// Writes the text to the document's path, replacing the file in one step so
// that a failure part-way cannot damage what was there, and keeping the
// file's permissions.
// CX_ERR_INVALID_ARG if the document has no path. CX_ERR_CHANGED, unless
// `force`, if another program has written the file since the document read
// or last wrote it, or has made one where there was none; then nothing is
// written. A file that has been deleted since is written again.
// CX_ERR_READ_ONLY, unless `force`, if the file exists and may not be
// written; then nothing is written.
// If a new file cannot be put in the old one's place (the directory takes no
// new files, or another program holds the file) but the file itself may be
// written, the text is written into the file: that is not atomic, and
// `saved_in_place` says so. A failure of the write itself never leads to that.
MUST_CHECK Status document_save(Document *d, Arena *scratch, i64 now_ms, bool force, Err *err);

#endif
