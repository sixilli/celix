// Inlay hints: what a language server says of the text that is drawn among
// it without being part of it (the name of the parameter an argument is
// for, the type a variable was given), kept as virtual text
// (core/virtual_text.h) for the view to draw.
//
// A document holds the hints of one answer at a time, and each answer
// replaces the hints before it. In between, every edit carries them along
// with the text, but for those on the lines the edit touched, which are
// dropped: what they said of those lines may no longer hold, and the next
// answer says what does.
#ifndef CELIX_EDITOR_INLAY_HINTS_H
#define CELIX_EDITOR_INLAY_HINTS_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "core/virtual_text.h"
#include "mem/arena.h"

// The most hints a document holds: those of an answer past this many, in
// the order of their places, are left out.
#define INLAY_HINTS_MAX 4096
// The most columns a hint's label takes, its padding aside: a longer one is
// cut, and ends in "…".
#define INLAY_HINT_COLUMNS_MAX 48

// What a hint says, which chooses its style (ui.virtual.inlay-hint, and
// .type or .parameter laid over it): VirtualText.kind.
typedef enum InlayHintKind {
    INLAY_HINT_OTHER,
    INLAY_HINT_TYPE,
    INLAY_HINT_PARAMETER
} InlayHintKind;

// A hint as a server gives it, at a byte offset of the document.
typedef struct InlayHint {
    isize pos;
    Str label; // the parts of the server's label, joined
    InlayHintKind kind;
    bool pad_left; // a space before the label
    bool pad_right;
} InlayHint;

typedef struct InlayHints {
    Arena arena; // the items and their labels; reserved when first needed
    // The hints, in order of place, as the view draws them: a VirtualTexts
    // of these two.
    VirtualText *items;
    isize count;
    // Grows whenever the hints change other than by being carried through an
    // edit (not when none are replaced by none): whoever keeps what it worked
    // out of them (View) keeps this with it.
    u64 generation;
    // The labels' columns count East Asian ambiguous characters two wide
    // (grapheme_width): hints counted otherwise are to be asked for again.
    bool ambiguous_wide;
} InlayHints;

// Replaces the hints with those of `hints` (in any order) for the text
// `text`: a place past its end is its end, and one inside a character is
// that character's start; they are kept in order of place, those at one
// place in the order given, and no more than INLAY_HINTS_MAX. A label's line
// breaks and control characters become spaces, and its characters with no
// width of their own are left out; a hint whose label is then empty is left
// out. Its columns are counted with `ambiguous_wide`. `scratch` holds the
// temporaries. On failure there are none.
MUST_CHECK Status inlay_hints_set(InlayHints *h, Arena *scratch, const InlayHint *hints,
                                  isize count, Rope text, bool ambiguous_wide);
// No hints. Keeps the memory for the next.
void inlay_hints_clear(InlayHints *h);
// Safe on a zeroed one.
void inlay_hints_destroy(InlayHints *h);

// Carries the hints through `changes`, made to the text `before`: those on
// a line a change touched (in `before`, from the start of the line where it
// begins to the end of the line where its deletion ends) are dropped, the
// others move with their text. Returns the first place in `before` whose
// hints were dropped, or `before.len` if none were.
isize inlay_hints_edit(InlayHints *h, Rope before, const ChangeSet *changes);

#endif
