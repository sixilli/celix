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
#include "core/column_index.h"
#include "core/decoration.h"
#include "core/encoding.h"
#include "core/history.h"
#include "core/rope.h"
#include "core/selection.h"
#include "core/text.h"
#include "core/transaction.h"
#include "editor/code_lens.h"
#include "editor/diagnostic_text.h"
#include "editor/diagnostics.h"
#include "editor/file_load.h"
#include "editor/inlay_hints.h"
#include "editor/semantic_tokens.h"
#include "editor/undo_log.h"
#include "editor/vcs_diff.h"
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

// How a document's file stands against what the document last read or
// wrote of it, when the user has been told (document_disk_state).
typedef enum DocumentDiskState {
    DOCUMENT_DISK_SAME,    // as it was, or nothing has been said about it
    DOCUMENT_DISK_CHANGED, // another program has written it
    DOCUMENT_DISK_GONE,    // it has been removed
} DocumentDiskState;

// How many of a document's latest changes say where they began.
#define DOCUMENT_CHANGES_KEPT 16

// The columns of the line of a document asked about last (document_column),
// found in its text as it was at the document's change `changes`.
typedef struct DocumentColumns {
    ColumnIndex index;
    u64 changes;
} DocumentColumns;

// A selection that document_grow_selection replaced, and where its arena
// stood before it was kept.
typedef struct DocumentGrown {
    Selection from;
    ArenaMark mark;
    struct DocumentGrown *before;
} DocumentGrown;

typedef struct Document {
    RopePool *ropes;
    Rope text;
    // The selection of the window being edited, if that window shows this
    // document; otherwise the one it was last left with. Undo and redo put
    // back the selection recorded with the change into this one only.
    Selection selection;
    DocumentSelection *parked; // the other windows' selections, carried along
    DocumentSpans *spans;      // spans parked here, carried along
    // Counts every change to `selection`, which every change to the text is.
    u64 selection_changes;
    // The selections document_grow_selection replaced, the latest first, in
    // `grown_arena` (reserved when first needed). They hold only while the
    // selection is the one the latest grew to: while `selection_changes` is
    // `grown_at`.
    DocumentGrown *grown;
    u64 grown_at;
    Arena grown_arena;
    History history;
    // How many times the history has been dropped to make room for a new
    // step (document_commit). A revision index taken before a drop means
    // nothing after it, so whoever keeps one keeps this count beside it.
    isize history_drops;
    // The history kept in a file (editor/undo_log), once
    // document_open_undo_log has given it one. A full history spills its
    // oldest revisions there rather than dropping them, while the log holds
    // them, and moving back to them reads them from there.
    UndoLog undo_log;
    // Where the document's undo log goes when it has a file: the log is
    // opened there (document_open_undo_log) and, at a save under a name it
    // is not of, begun there (undo_log_follow). Empty for a document whose
    // history is not kept. A view, set by whoever makes the document
    // (undo_log_attach, undo_log_keep).
    Str undo_dir;
    // The text is only to be read (a log): document_apply refuses changes
    // to it with CX_ERR_READ_ONLY. Set by whoever makes the document.
    bool read_only;
    // The text is not the whole of the file: the rest is still being read
    // in the background, by `load` (editor/file_load), or reading it failed
    // part of the way (`load` is NULL then). document_apply and
    // document_save refuse to change or write such a text (CX_ERR_BUSY);
    // document_reload, once nothing is being read, reads the file whole.
    bool partial;
    FileLoad *load;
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
    FileId disk_id;
    bool disk_id_known;
    u64 disk_hash;
    bool disk_hash_known;
    // What the user was last told about the file changing on disk
    // (editor/disk_watch), with `disk` as it was then: a save or a reload
    // changes `disk`, and the telling no longer holds (document_disk_state).
    DocumentDiskState disk_alert;
    FileStat disk_alert_seen; // the file as it was found then
    u64 disk_alert_seen_hash;
    bool disk_alert_seen_hash_known;
    FileStat disk_alert_base;
    bool disk_alert_base_exists;
    // The last check could not look at the file (anything but "not there"),
    // and said so: not said again until a check succeeds.
    bool disk_stat_failed;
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
    // The file begins with a byte order mark, in its encoding (Windows-1252
    // has none). It is not part of the text: document_load takes it out,
    // document_save puts it back, and :bom changes whether it is.
    bool bom;
    // The encoding of the file. The text is UTF-8 whatever it is:
    // document_load converts from it and document_save back to it.
    // `encoding_chosen`: the user named it (:encoding), and reading the file
    // again keeps to it rather than judging it anew.
    Encoding encoding;
    bool encoding_chosen;
    // What an .editorconfig file asked of this document (file_style_apply),
    // over what the file was found to use, the language's defaults and the
    // editor's settings, but not over :indent-style. `style_indent_known` says
    // `style_indent` is to be used as `indent` is; a `style_tab_width` of 0
    // asks nothing. Switches that are LANGUAGE_SWITCH_UNSET leave the
    // decision to the language and the settings.
    bool style_indent_known;
    i32 style_indent;
    i32 style_tab_width;
    LanguageSwitch style_final_newline;
    LanguageSwitch style_trim_whitespace;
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
    // What a language server says of the text that is drawn among it
    // (editor/inlay_hints.h): the virtual text the view draws. Every change
    // carries it along, but for the hints on the lines it touched.
    InlayHints inlay_hints;
    // What a language server says each name of the text is
    // (editor/semantic_tokens.h), drawn over the syntax tree's colours. Every
    // change carries them along, but for the tokens it touched.
    SemanticTokens semantic_tokens;
    // The commands a language server attaches to stretches of the text
    // (editor/code_lens.h), drawn after their lines. Every change carries them
    // along, but for the lenses on the lines it touched.
    CodeLenses code_lenses;
    // What other code has put on the text to be drawn with it
    // (core/decoration.h): added and cleared there by whoever owns a
    // namespace of them, for a text `text.len` bytes long. Every change
    // carries them along; a text that no change leads to has none.
    Decorations decorations;
    // The hints merged with the text of the diagnostics and the lenses (document_virtual),
    // as many severities of them as `inline_diagnostics` says, none if 0.
    // The cache is behind a pointer so that it can be brought up to date
    // for a document that is only read.
    DiagnosticText *diagnostic_text;
    i32 inline_diagnostics;
    // How the text differs from the file at git's HEAD (editor/vcs_diff.h).
    // Asked for again whenever the file is read or written here.
    VcsDiff diff;
    // Coalesced byte span of changes not yet delivered as a buffer_changed
    // event to plugins. Cleared on load and when the plugin layer drains it.
    bool dirty_for_events;
    isize dirty_from;
    isize dirty_to;
    // How many times the text has changed, and where each of the latest
    // DOCUMENT_CHANGES_KEPT changes began (change n at n % the count): for
    // whoever keeps what it worked out of the text, to tell whether a
    // change has reached it since (document_unchanged_before).
    u64 changes;
    u64 loaded_changes; // `changes` as it was when the file was last read in
    isize change_from[DOCUMENT_CHANGES_KEPT];
    // Behind a pointer, in `columns_arena`, so that it can be brought up to
    // date for a document that is only read.
    DocumentColumns *columns;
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
    Arena untold_text_arena; // the text `untold` inserts (changeset_compose)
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
    Arena pending_arena[2]; // the steps of `pending`
    // What lasts as long as the undo step being gathered: `pending_before`,
    // then the text `pending` inserts, which each edit's text is added to
    // and is not copied again (changeset_compose).
    Arena pending_step_arena;
    Arena columns_arena;
    i32 selection_slot;
    i32 pending_slot;
} Document;

// What the undo history of a document may take up where no setting decides:
// the editor has its `history-size`.
#define DOCUMENT_HISTORY_SIZE GB(1)

// An empty document with no path, whose undo history may take up
// `history_size` bytes (the editor's `history-size`; DOCUMENT_HISTORY_SIZE in tests). `now_ms` stamps
// the initial revision.
MUST_CHECK Status document_init(Document *d, RopePool *ropes, usize history_size, i64 now_ms);
// Releases the text and all memory. Safe on a zeroed Document.
void document_destroy(Document *d);

// Replaces the content of a freshly initialised document with a file's, and
// judges the file's unit of indentation (`indent`, `indent_known`) and its
// `line_ending`; reloading judges them again. The file's `encoding` is
// judged too (encoding_detect) and the text converted from it to UTF-8; a
// byte order mark at the start of the file is taken out of the text and
// kept in `bom`, which document_save writes back. The path is remembered either
// way; if the file does not exist the result is CX_ERR_NOT_FOUND and the
// document stays empty, ready to be saved as a new file.
MUST_CHECK Status document_load(Document *d, Arena *scratch, Str path, i64 now_ms, Err *err);

// The pieces of document_load for a file read in the background
// (editor/file_load). document_load_begin makes the freshly initialised
// document that of the file at `path`, whose text `load` brings: the path is
// remembered, the text is empty and `partial`, and nothing is known of the
// file on disk yet.
MUST_CHECK Status document_load_begin(Document *d, Str path, FileLoad *load, Err *err);
// Adds `*piece`, the next of the file's text, which the document takes over:
// `*piece` is empty afterwards, whatever happens. With `again` the text so far
// is dropped first (the file is being read again from its start), and every
// selection and parked span goes back to the start.
MUST_CHECK Status document_load_piece(Document *d, Rope *piece, bool again);
// The reading has ended. With `whole`, all of the text has come, from a file
// in `encoding`, after a byte order mark if `bom`, which was as `disk` says
// when the reading began: the document then stands as document_load leaves it,
// but for its selections. Without, the text stays partial. Either way `load`
// is NULL afterwards. On failure the text stays partial.
MUST_CHECK Status document_load_end(Document *d, bool whole, Encoding encoding, bool bom,
                                    const FileStat *disk, i64 now_ms);

// Gives a document whose file was just read, and whose history is still as
// reading left it, its undo log in `undo_dir` (undo_log_open, which says
// what `*out` is): the history of an earlier session comes back if the log
// may be trusted, with the file's text as its current and saved revision,
// and the selection goes where the change that made that text left it, if
// it is still at the start of the text and that can be read back. Does
// nothing to a document with no `undo_dir`, no file on disk, a partial or
// read-only one, or one changed since it was read. On failure, with `err`
// filled, the document has no log and is otherwise as it was.
MUST_CHECK Status document_open_undo_log(Document *d, Arena *scratch, i64 now_ms,
                                         UndoLogFound *out, Err *err);

// Starts the history again from the text as it is, edits not yet recorded
// included: nothing is left to undo. The document stays saved if it was,
// and its undo log is told what the file is, as after a drop of the history
// (`history_drops` counts this as one). On failure nothing has changed but
// that pending edits may have been recorded.
MUST_CHECK Status document_forget_history(Document *d, i64 now_ms);

// Reads the document's file again and makes its text the document's, as one
// undo step (edits not yet recorded become a step of their own first, so
// even unsaved changes can be got back by undoing). The document then
// counts as saved, and what is known of the file is what was just read. The
// cursor stays at its line and byte column where the new text has them and
// is moved to the nearest place that exists otherwise; other selections are
// dropped. The syntax tree, diagnostics and language-server changes follow
// the edit like any other. If the file reads the same as the text, nothing
// is changed but the record of the file. The file is read in the document's
// encoding if `encoding_chosen`, and its encoding judged anew if not;
// CX_ERR_ENCODING if it is not in the chosen one.
// CX_ERR_INVALID_ARG if the document has no path; CX_ERR_NOT_FOUND and the
// other errors of reading a file; CX_ERR_BUSY if the file's size or time
// changed while it was read (another program is writing it), so that what
// was read may be half of it, or if the file is still being read in the
// background. A partial document is whole afterwards. On failure the
// document is unchanged.
MUST_CHECK Status document_reload(Document *d, Arena *scratch, i64 now_ms, Err *err);

// What the user has been told about the file changing on disk, if that
// still holds: DOCUMENT_DISK_SAME once the document has been saved or
// reloaded since.
DocumentDiskState document_disk_state(const Document *d);

// Tells whether the file on disk (described by `now`) differs from what `d`
// last read or wrote: first by existence, size and modification time, then by
// file identity (atomic replace within one clock tick) and, for files up to
// DOCUMENT_DISK_HASH_MAX bytes, by a hash of the raw bytes (in-place overwrite
// of the same length within one tick). Sets `*out_hash` and `*out_hash_known`
// whenever the file was hashed.
MUST_CHECK Status document_check_disk(const Document *d, Arena *scratch, const FileStat *now,
                                      bool *out_changed, u64 *out_hash, bool *out_hash_known);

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
// document again. The undo log stays that of the old file until the save
// (document_save), which is when the document becomes the new file's; a
// file that was itself renamed is document_file_moved's.
MUST_CHECK Status document_set_path(Document *d, Str path);

// Spells the name of the document's file another way (a full path in place
// of a relative one) without changing which file it is: what is known of
// the file on disk, and which revision is saved, are kept.
MUST_CHECK Status document_respell_path(Document *d, Str path);

// The document's file has been given the name `path` (or, never written,
// is to be written there): the document is of that name from now on, as
// document_respell_path leaves it, and its undo log, if it has one, becomes
// that of the new name at once (undo_log_follow). A log that cannot follow
// is frozen and the failure kept with it, which the editor tells of; the
// document has its new name all the same.
MUST_CHECK Status document_file_moved(Document *d, Arena *scratch, Str path);

// The name language servers know the document's file by: its full path as
// a file: URI. Built on first use, kept until the path changes; `scratch`
// holds the temporaries. A view into the document. `out` is empty on failure.
MUST_CHECK Status document_uri(Document *d, Arena *scratch, Str *out);

// Applies an edit. On failure the document is unchanged; CX_ERR_READ_ONLY
// if it is a read-only document and the edit changes the text, CX_ERR_BUSY
// if it is a partial one.
MUST_CHECK Status document_apply(Document *d, const Transaction *t);

// How much of the text, from its start, is as it was when `changes` was
// `since`, inlay hints and all: the first byte any change since then touched
// or dropped a hint at; the text's length if there has been none; 0 if that
// is more changes ago than are kept.
isize document_unchanged_before(const Document *d, u64 since);

// text_column_at for the document's text, from what the document has found
// of the line's columns (core/column_index) before: in proportion to the
// distance from a point a few kilobytes back, once the line has been walked
// that far, and not from the line's start.
isize document_column(const Document *d, isize pos, TextColumns cols);

// The virtual text to draw among the lines of `d`: its inlay hints, the text
// of its diagnostics and the titles of its code lenses
// (editor/diagnostic_text.h). The one list the view works from.
VirtualTexts document_virtual(const Document *d);

// Moves the cursors without changing the text. The selection must fit the
// text; CX_ERR_INVALID_ARG otherwise.
MUST_CHECK Status document_set_selection(Document *d, const Selection *selection);

// Sets the selection to `grown`, one that covers more, and keeps the one it
// replaces for document_retrace_selection. What was kept before is kept too
// if the selection is still what the last grow or retrace left; if anything
// else has changed it since, or changed the text, that is forgotten first.
// Nothing happens if `grown` is the selection already. On failure nothing
// changes. The selection must fit the text, as for document_set_selection.
MUST_CHECK Status document_grow_selection(Document *d, const Selection *grown);
// Puts back the selection the current one was grown from, if it was grown
// (document_grow_selection) and nothing has changed it or the text since.
// `*out_done` says whether it did. On failure nothing changes.
MUST_CHECK Status document_retrace_selection(Document *d, bool *out_done);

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
// When the history is full, its oldest revisions that the undo log holds are
// spilled to make room (history_spill); if that is not enough, the steps
// before this one are dropped (counted in `history_drops`). Running out of
// room is not a failure.
MUST_CHECK Status document_commit(Document *d, i64 now_ms);

// The ways of choosing a revision to move to: one step back or forward along the current
// branch, `steps` revisions earlier or later in the order changes were made, across
// branches, or to one revision by its number, wherever in the tree it is.
typedef enum HistoryMove {
    HISTORY_UNDO,
    HISTORY_REDO,
    HISTORY_EARLIER,
    HISTORY_LATER,
    HISTORY_REVISION
} HistoryMove;

// `steps` is used by HISTORY_EARLIER and HISTORY_LATER, and is the revision's number (0 or
// more) for HISTORY_REVISION. `*out_moved` is false if there was nowhere to go: no such
// revision, or the document is at it.
MUST_CHECK Status document_history_move(Document *d, Arena *scratch, i64 now_ms, HistoryMove move,
                                        isize steps, bool *out_moved);

// True if the text differs from what was last loaded or saved.
bool document_is_modified(const Document *d);

// Tidies the text for saving, as one undo step of its own (edits not yet
// recorded become a step first), with the selections carried through: with
// `trim`, spaces and tabs at the ends of lines are taken out; with
// `final_newline`, a line break in the document's line ending is added to a
// text that lacks one (text_tidy_changes). Does nothing to a read-only or
// partial document, or when there is nothing to change.
MUST_CHECK Status document_tidy(Document *d, Arena *scratch, i64 now_ms, bool trim,
                                bool final_newline);

// Writes the text to the document's path, replacing the file in one step so
// that a failure part-way cannot damage what was there, and keeping the
// file's permissions. A partial document is never written, even with `force`:
// CX_ERR_BUSY. The text is written in `encoding`, after its byte
// order mark if `bom` is set. A path that is a symbolic link is followed:
// the file it leads to is written, and the link is left as it is.
// CX_ERR_ENCODING, even with `force`, if the encoding cannot hold a character
// of the text; the message names its line, and nothing is written.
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

// The refusals of document_save, without writing or changing anything, so
// that a caller can ask them before touching the text (tidying it for the
// save): CX_ERR_BUSY for a partial document, CX_ERR_INVALID_ARG for one with
// no path, CX_ERR_ENCODING, CX_ERR_CHANGED, CX_ERR_READ_ONLY and the errors
// of looking at the file. Only the first three if `force`.
MUST_CHECK Status document_save_check(const Document *d, Arena *scratch, bool force, Err *err);

#endif
