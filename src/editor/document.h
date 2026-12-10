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
#include "core/text.h"
#include "core/transaction.h"
#include "editor/diagnostics.h"
#include "mem/arena.h"
#include "platform/file.h"
#include "syntax/syntax.h"

// A selection of a document's text other than its own: that of a window
// showing the document while another window is the one being edited. While
// it is parked in the document (document_park_selection), every change to
// the text carries it along as it does the document's own. Zeroed is empty;
// its memory is reserved the first time it is parked.
typedef struct DocumentSelection {
    Selection selection;
    Selection mapped; // built by a change still in progress, in the idle arena
    Arena arena[2];   // `selection` is in arena[slot]
    i32 slot;
    struct DocumentSelection *next_parked;
} DocumentSelection;

// A stretch of a document's text, [from, to), that every change carries
// along on its own: spans, unlike the ranges of a selection, may overlap,
// nest and touch, and are never merged. Text put in at an end of a span stays
// outside it, unless the span `grows`, when it goes inside it, as what is
// typed at a placeholder becomes the placeholder. A span whose text is all
// taken out is left empty where its text was.
typedef struct DocumentSpan {
    isize from;
    isize to;
    bool grows;
} DocumentSpan;

// Spans parked in a document (document_park_spans), whose owner keeps their
// memory and may change `grows` while they are parked.
typedef struct DocumentSpans {
    DocumentSpan *items;
    isize count;
    struct DocumentSpans *next_parked;
} DocumentSpans;

// How many of a document's latest changes say where they began.
#define DOCUMENT_CHANGES_KEPT 16

typedef struct Document {
    RopePool *ropes;
    Rope text;
    // The selection of the window being edited, if that window shows this
    // document; otherwise the one it was last left with. Undo and redo put
    // back the selection recorded with the change into this one only.
    Selection selection;
    DocumentSelection *parked; // the other windows' selections, carried along
    DocumentSpans *spans;      // spans parked here, carried along
    History history;
    // How many times the history has been dropped to make room for a new
    // step (document_commit). A revision index taken before a drop means
    // nothing after it, so whoever keeps one keeps this count beside it.
    isize history_drops;
    // The text is only to be read (a log): document_apply refuses changes
    // to it with CX_ERR_READ_ONLY. Set by whoever makes the document.
    bool read_only;
    Str path;             // empty for a document with no file yet
    Str uri;              // path as a file: URI, in `meta`; empty until document_uri builds it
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
    // The unit of indentation the file was written with, as
    // text_detect_indent judged it when the file was read: 0 for a tab,
    // else that many spaces. `indent_known` is false when the file gave no
    // evidence, or there is no file.
    bool indent_known;
    i32 indent;
    // The line break every command writes into the text: that of the file's
    // first line break when it was read (text_detect_line_ending), or
    // TEXT_LINE_ENDING_NATIVE for a text that had none; :line-ending changes it.
    TextLineEnding line_ending;
    // The syntax tree, if the text is in a language the editor knows. It
    // is told of every change here; whoever wants to read it brings it up
    // to date first (syntax_update).
    Syntax syntax;
    // The language the user chose for this text (:set-language), which
    // holds whatever the file's name says; NULL to go by the name.
    Language *language_chosen;
    // What document_detect_language found, kept until the file's name or
    // text is replaced.
    Language *language_detected;
    bool language_detected_known;

    // What a language server has said is wrong with the text, carried
    // along with every change.
    Diagnostics diagnostics;
    // How many times the text has changed, and where each of the latest
    // DOCUMENT_CHANGES_KEPT changes began (change n at n % the count): for
    // whoever keeps what it worked out of the text, to tell whether a
    // change has reached it since (document_unchanged_before).
    u64 changes;
    isize change_from[DOCUMENT_CHANGES_KEPT];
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

// Replaces the content of a freshly initialised document with a file's, and
// judges the file's unit of indentation (`indent`, `indent_known`) and its
// `line_ending`; reloading judges them again. The path is remembered either
// way; if the file does not exist the result is CX_ERR_NOT_FOUND and the
// document stays empty, ready to be saved as a new file.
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

// The language the document's file name and first line say it is in
// (languages_for_path), NULL for none. Worked out the first time it is asked
// and kept until the path is changed or the file is read again, so it is
// cheap to ask every frame; a "#!" typed into a scratch buffer counts once
// it has a name.
Language *document_detect_language(Document *d, Languages *l);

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

// Spells the name of the document's file another way (a full path in place
// of a relative one) without changing which file it is: what is known of
// the file on disk, and which revision is saved, are kept.
MUST_CHECK Status document_respell_path(Document *d, Str path);

// The name language servers know the document's file by: its full path as
// a file: URI. Built on first use, kept until the path changes; `scratch`
// holds the temporaries. A view into the document. `out` is empty on failure.
MUST_CHECK Status document_uri(Document *d, Arena *scratch, Str *out);

// Applies an edit. On failure the document is unchanged; CX_ERR_READ_ONLY
// if it is a read-only document and the edit changes the text.
MUST_CHECK Status document_apply(Document *d, const Transaction *t);

// How much of the text, from its start, is as it was when `changes` was
// `since`: the first byte any change since then touched; the text's length
// if there has been none; 0 if that is more changes ago than are kept.
isize document_unchanged_before(const Document *d, u64 since);

// Moves the cursors without changing the text. The selection must fit the
// text; CX_ERR_INVALID_ARG otherwise.
MUST_CHECK Status document_set_selection(Document *d, const Selection *selection);

// Puts a copy of the document's selection in `s`, which must not be parked
// anywhere, and carries `s` through every change from now on (document_apply,
// undo and redo, reload) until document_unpark_selection. On failure `s` is
// not parked.
MUST_CHECK Status document_park_selection(Document *d, DocumentSelection *s);
// Makes the selection parked in `s` the document's own again, and stops
// carrying `s`. On failure nothing changes and `s` stays parked.
MUST_CHECK Status document_unpark_selection(Document *d, DocumentSelection *s);
// Stops carrying the selection parked in `s`, leaving the document's own as
// it is: for a window that stops showing the document.
void document_forget_selection(Document *d, DocumentSelection *s);
// Gives back the memory of `s`, which is not parked. Safe on a zeroed one.
void document_selection_destroy(DocumentSelection *s);

// Carries the spans of `s`, which fit the text and are not parked anywhere,
// through every change from now on (document_apply, undo and redo, reload)
// until document_forget_spans.
void document_park_spans(Document *d, DocumentSpans *s);
// Stops carrying the spans of `s`, which are parked in `d`.
void document_forget_spans(Document *d, DocumentSpans *s);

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
