// ChangeSet: one edit to a document, as data.
//
// A change set walks the old text from start to end with three kinds of
// step: retain n bytes (keep them), delete n bytes (drop them), or insert
// some new text. Any edit, however many places it touches, is one such walk.
//
// Because an edit is data rather than an action, it can be:
//   - applied to a rope to get the new text;
//   - inverted, giving the edit that undoes it (this is how undo works);
//   - composed with a following edit into a single equivalent one;
//   - used to map positions and selections from the old text to the new.
//
// A change set, including the text of its inserts, lives in the arena it
// was built in.
#ifndef CELIX_CORE_CHANGESET_H
#define CELIX_CORE_CHANGESET_H

#include "base/base.h"
#include "core/array.h"
#include "core/rope.h"
#include "core/selection.h"
#include "mem/arena.h"

typedef enum ChangeKind {
    CHANGE_RETAIN,
    CHANGE_DELETE,
    CHANGE_INSERT
} ChangeKind;

typedef struct ChangeOp {
    ChangeKind kind;
    isize len; // bytes retained, deleted or inserted
    u8 *text;  // CHANGE_INSERT only; owned by the change set's arena
} ChangeOp;

typedef struct ChangeSet {
    ChangeOp *items;
    isize len;
    isize cap;
    isize len_before; // length of the text this applies to
    isize len_after;  // length of the text it produces
} ChangeSet;

// --- Building --------------------------------------------------------------

// Start from an empty change set (`ChangeSet cs = {0};`) and append steps in
// document order. The steps must account for the whole of the old text.
// Zero-length steps are ignored and adjacent steps of a kind are merged
// (inserts whenever the arena allows the text to be extended in place).
MUST_CHECK Status changeset_retain(Arena *a, ChangeSet *cs, isize n);
MUST_CHECK Status changeset_delete(Arena *a, ChangeSet *cs, isize n);
// Copies `text` into `a`.
MUST_CHECK Status changeset_insert(Arena *a, ChangeSet *cs, Str text);

// One replacement: the text in [from, to) becomes `text`. An insertion has
// from == to; a deletion has empty text.
typedef struct TextEdit {
    isize from;
    isize to;
    Str text;
} TextEdit;

typedef ARRAY_OF(TextEdit) TextEdits;

// A change set for a document of `doc_len` bytes from a list of
// replacements, which must be in ascending order and not overlap.
// CX_ERR_INVALID_ARG otherwise.
MUST_CHECK Status changeset_from_edits(Arena *a, isize doc_len, const TextEdit *edits,
                                       isize count, ChangeSet *out);

// A change set that keeps a document of `doc_len` bytes as it is.
MUST_CHECK Status changeset_identity(Arena *a, isize doc_len, ChangeSet *out);

// A deep copy, including inserted text, in `a`.
MUST_CHECK Status changeset_copy(Arena *a, const ChangeSet *cs, ChangeSet *out);

// True if the change set changes nothing.
bool changeset_is_identity(const ChangeSet *cs);

// Where the last of the places `cs` changes lies in the text it produces:
// [*out_from, *out_to) is the text inserted there, empty where text was
// only deleted. False, with both 0, if it changes nothing.
bool changeset_last_change(const ChangeSet *cs, isize *out_from, isize *out_to);

// Where the first of the places `cs` changes lies: the bytes before it are
// the same in the old text and the new. `cs->len_before` if it changes
// nothing.
isize changeset_first_change(const ChangeSet *cs);

// --- Using -----------------------------------------------------------------

// The new text. `text` is unchanged; the caller owns `*out`.
// CX_ERR_INVALID_ARG if the change set was built for a different length.
MUST_CHECK Status changeset_apply(const ChangeSet *cs, Rope text, Rope *out);

// The change set that undoes `cs`. `original` is the text `cs` applies to
// (needed to recover what it deletes).
MUST_CHECK Status changeset_invert(Arena *a, const ChangeSet *cs, Rope original, ChangeSet *out);

// A single change set equivalent to `first` followed by `second`.
// CX_ERR_INVALID_ARG if `second` does not apply to the result of `first`.
MUST_CHECK Status changeset_compose(Arena *a, const ChangeSet *first, const ChangeSet *second,
                                    ChangeSet *out);

// Which side of an insertion a position sticks to when text is inserted
// exactly at it.
typedef enum Assoc {
    ASSOC_BEFORE, // stay in front of the inserted text
    ASSOC_AFTER   // move behind it
} Assoc;

// Where `pos` in the old text ends up in the new text. A position inside
// deleted text moves to where the deletion happened; if text was inserted
// there too (a replacement), it lands behind the new text.
// Requires 0 <= pos <= cs->len_before.
//
// Mapping through a composed change set is not always the same as mapping
// through its two parts in turn: composition forgets where, within a stretch
// that was both deleted and inserted, the intermediate position stood. Text
// that survives both edits always maps identically.
isize changeset_map_pos(const ChangeSet *cs, isize pos, Assoc assoc);

// Maps every range of `sel` and renormalises. A cursor (empty range) moves
// behind text inserted at it, as when typing. A non-empty range does not
// grow when text is inserted at either of its ends.
MUST_CHECK Status changeset_map_selection(Arena *a, const ChangeSet *cs, const Selection *sel,
                                          Selection *out);

#endif
