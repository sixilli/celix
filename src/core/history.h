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
// Everything lives in the arena given to history_init, which only grows.
// Time is supplied by the caller; this module reads no clock.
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

// --- Moving -----------------------------------------------------------------

// Moving is two steps, so that a caller can apply the text change before
// committing to the move, and nothing is left half done if applying fails:
//
//   history_changes_to(h, target, scratch, &changes, &selection);  // can fail
//   ... apply `changes` to the document ...                        // can fail
//   history_move_to(h, target);                                    // cannot
//
// `*out_changes` (in `a`) takes the text of the current revision to the
// text of `target`. `*out_selection` is the selection to restore, or NULL
// if none was recorded; it points into the history and stays valid.
MUST_CHECK Status history_changes_to(const History *h, isize target, Arena *a,
                                     ChangeSet *out_changes, const Selection **out_selection);
// Makes `target` (a valid revision index) the current revision.
void history_move_to(History *h, isize target);

// Both steps at once, for callers with nothing to apply in between.
MUST_CHECK Status history_jump(History *h, isize target, Arena *a, ChangeSet *out_changes,
                               const Selection **out_selection);

#endif
