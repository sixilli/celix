// Diagnostic text: what a language server says is wrong with a line, and the
// titles of its code lenses there (editor/code_lens.h), drawn after the end of
// the line as virtual text (core/virtual_text.h), with the inlay hints
// (editor/inlay_hints.h) they are merged among, as the one list the view
// draws from.
//
// The text of a line is the first line of the message of the most severe
// diagnostic that starts on it, and then the titles of the lenses that start
// on it, in order, between " | ". Each is a piece with no columns, which takes
// no room in the layout: the view draws them where the line's text ends, one
// after the other, as far as the row allows. A piece's kind is the
// diagnostic's severity, or DIAGNOSTIC_TEXT_LENS.
#ifndef CELIX_EDITOR_DIAGNOSTIC_TEXT_H
#define CELIX_EDITOR_DIAGNOSTIC_TEXT_H

#include "base/base.h"
#include "core/rope.h"
#include "core/virtual_text.h"
#include "editor/code_lens.h"
#include "editor/diagnostics.h"
#include "editor/inlay_hints.h"
#include "mem/arena.h"

// The most columns of a message, and of a lens's title, that are kept: the
// view cuts them again to the room it finds. Counted with East Asian
// ambiguous characters two wide, so that it bounds them however the terminal
// draws them.
#define DIAGNOSTIC_TEXT_COLUMNS_MAX 256

// The kind of the piece of a line's code lenses.
#define DIAGNOSTIC_TEXT_LENS DIAGNOSTIC_SEVERITY_COUNT

typedef struct DiagnosticText {
    Arena arena; // holds this struct, and after it the merged list
    usize floor; // what `arena` has used for this struct
    VirtualText *items;
    isize count;
    // What the list was made from; it is made again when any differs.
    bool made;
    u64 changes;
    u64 diagnostics;
    u64 hints;
    u64 lenses;
    i32 shown;
} DiagnosticText;

// Makes the cache of a document's merged list, in a reservation of its own.
MUST_CHECK Status diagnostic_text_create(DiagnosticText **out);
// Frees it; safe on NULL. Leaves NULL in `*c`.
void diagnostic_text_destroy(DiagnosticText **c);

// The virtual text to draw for a document whose text is `text`, which has
// changed `changes` times: its inlay hints, and with `shown` severities
// (the most severe first, as DiagnosticSeverity counts them; 0 for none),
// the text of its diagnostics, and the titles of its `lenses`, merged among
// them in order of place, after a hint at the same place. Made again only
// when the text, the diagnostics, the hints, the lenses or `shown` differ
// from last time. Out of memory, it is the hints alone, until something
// changes.
VirtualTexts diagnostic_text_merge(DiagnosticText *c, Rope text, u64 changes,
                                   const Diagnostics *diagnostics, const InlayHints *hints,
                                   const CodeLenses *lenses, i32 shown);

#endif
