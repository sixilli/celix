// History: every state a document has been in, as a tree.
//
// Each committed change adds a revision whose parent is the revision it was
// made from. Undoing and then making a new change does not discard the
// undone work: it starts a new branch, and the old one stays reachable.
// Revisions are numbered in the order they were made, so "the state five
// changes ago" or "the state two minutes ago" is well defined across
// branches.
//
// History stores changes, not copies of the text. Moving to any revision
// yields one change set that takes the current text there.
//
// Everything lives in the arena given to history_init, which only grows,
// but for history_spill, which makes room in it.
// Time is supplied by the caller; this module reads no clock.
//
// A revision may be "spilled": the caller keeps its changes and selections
// somewhere of its own (an undo log on disk), and the history keeps only
// where it stands in the tree: its parent, its length and its time. Moving
// past spilled revisions takes them back from the caller (HistoryFetch).
#ifndef CELIX_CORE_HISTORY_H
#define CELIX_CORE_HISTORY_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "core/selection.h"
#include "mem/arena.h"

typedef struct Revision {
    isize parent;     // -1 for the root
    isize last_child; // the branch redo follows; -1 if there is none
    isize doc_len;    // length of the text at this revision
    i64 time_ms;
    ChangeSet forward; // parent's text -> this text
    ChangeSet inverse; // this text -> parent's text
    Selection before;  // selection just before the change (restored by undo)
    Selection after;   // selection just after it (restored by redo)
    // The four above are empty here and kept by the caller (see the top).
    bool spilled;
} Revision;

typedef struct History {
    Arena *arena;
    Revision *items; // items[0] is the root: the text as first loaded
    isize len;
    isize cap;
    isize current;
} History;

// `doc_len` is the length of the text as loaded.
MUST_CHECK Status history_init(History *h, Arena *a, isize doc_len, i64 time_ms);

// Records `changes`, which take `before` (the current text) to the new
// text, as a new revision and makes it current. The selections may be NULL.
// A change set that changes nothing is not recorded.
// CX_ERR_INVALID_ARG if `changes` does not apply to the current revision.
MUST_CHECK Status history_commit(History *h, const ChangeSet *changes, Rope before,
                                 const Selection *selection_before,
                                 const Selection *selection_after, i64 time_ms);

// --- Choosing a revision to move to ----------------------------------------
// Each returns a revision index, or -1 if there is nowhere to go.

isize history_undo_target(const History *h);
isize history_redo_target(const History *h);
// `steps` revisions back or forward in the order they were made, stopping
// at the first or last. -1 if already there.
isize history_earlier_target(const History *h, isize steps);
isize history_later_target(const History *h, isize steps);
// The latest revision made at or before `time_ms` (the root if none).
isize history_revision_at(const History *h, i64 time_ms);

// --- Spilled revisions ------------------------------------------------------

// Adds a spilled revision made from `parent` (a revision already here),
// leaving the text `doc_len` long, at `time_ms` (no earlier than the last
// revision's): for a history read back from where its revisions were kept.
// The current revision stays as it is; redo from `parent` leads to it.
MUST_CHECK Status history_add_spilled(History *h, isize parent, isize doc_len, i64 time_ms);

// Makes room: the oldest revisions among the first `stored` (those the
// caller keeps where it can fetch them back) are spilled, as many as make up
// half of what the changes and selections of the history take, and at least
// one if any can be. What is kept is copied into `temp`, an empty arena of
// the caller's as large as the history's own; the two arenas then trade
// places, so that the history's arena holds the copy and `temp` the old
// memory, which the caller lets go. Revision indexes, parents, lengths and
// times stay as they were. `*out_spilled` says how many were spilled (0 if
// none could be, and then nothing has changed). On failure the history is
// as it was.
MUST_CHECK Status history_spill(History *h, Arena *temp, isize stored, isize *out_spilled);

// The spilled revisions a move to `target` passes through, which the caller
// fetches before history_changes_to: `indexes` in ascending order, and as
// many `revisions` for the caller to fill with each one's `forward`,
// `inverse`, `before` and `after`, as they were before they were spilled.
typedef struct HistoryFetch {
    isize *indexes;
    Revision *revisions;
    isize count;
} HistoryFetch;

// Lists them in `a`; `out->count` is 0 when there are none.
MUST_CHECK Status history_fetch_wanted(const History *h, isize target, Arena *a,
                                       HistoryFetch *out);

// --- Moving -----------------------------------------------------------------

// Moving is two steps, so that a caller can apply the text change before
// committing to the move, and nothing is left half done if applying fails:
//
//   history_changes_to(h, target, fetched, scratch, &changes, &selection);  // can fail
//   ... apply `changes` to the document ...                                 // can fail
//   history_move_to(h, target);                                             // cannot
//
// `*out_changes` (in `a`) takes the text of the current revision to the
// text of `target`. `*out_selection` is the selection to restore, or NULL
// if none was recorded; it points into the history or `fetched`, and stays
// valid as long as both do. `fetched` is what history_fetch_wanted listed,
// filled in; NULL when the way passes no spilled revision.
MUST_CHECK Status history_changes_to(const History *h, isize target, const HistoryFetch *fetched,
                                     Arena *a, ChangeSet *out_changes,
                                     const Selection **out_selection);
// Makes `target` (a valid revision index) the current revision.
void history_move_to(History *h, isize target);

#endif
