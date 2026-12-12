// Jumps: places worth going back to.
//
// A jump is a buffer and the selection that was in it. Commands that move
// far (a search, going to a line, changing buffer) record where they left
// from; going backward and forward then walks that record, as a browser's
// back and forward buttons walk pages.
//
// The record is a list with a position in it. Recording adds at the
// position and discards what lay ahead of it. Going backward from the head
// first records the place being left, so that going forward returns there.
//
// A jump's places are spans parked in the buffer's document
// (document_park_spans), so every change to that text, whoever makes it,
// carries them along. A place whose text is deleted is left where the text
// was.
//
// This module is only the list. The editor decides which commands record,
// and turns a jump back into a shown buffer and a selection.
#ifndef CELIX_EDITOR_JUMPS_H
#define CELIX_EDITOR_JUMPS_H

#include "base/base.h"
#include "core/selection.h"
#include "editor/document.h"
#include "mem/arena.h"

// How many are kept; the oldest go first.
#define JUMPS_MAX 30

// The selection's ranges, as two empty spans each: the anchor, then the head.
// The jump is parked in `doc` while it is in a list.
typedef struct Jump {
    i32 buffer_id;
    Document *doc;
    DocumentSpans spans;
    isize primary;
} Jump;

typedef struct Jumps {
    Jump items[JUMPS_MAX];
    isize len;
    isize current; // == len when not in the middle of walking the list
    Arena arena;   // the spans
} Jumps;

// How many ranges the selection of `jump` had.
static inline isize jump_range_count(const Jump *jump) {
    return jump->spans.count / 2;
}

// Range `i` of the jump's selection, where its text is now.
static inline Range jump_range(const Jump *jump, isize i) {
    return range_new(jump->spans.items[2 * i].from, jump->spans.items[2 * i + 1].from);
}

MUST_CHECK Status jumps_init(Jumps *j);
// Takes every jump out of its document first, so the documents must be alive.
void jumps_destroy(Jumps *j);

// Records a place in `doc`, the document of buffer `buffer_id`, unless it is
// the same as the one before the position. `scratch` is working memory and is
// left as it was found.
MUST_CHECK Status jumps_record(Jumps *j, Arena *scratch, Document *doc, i32 buffer_id,
                               const Selection *selection);

// Steps `count` places back, as far as the list goes. `here` is where the
// caller is now, in `here_doc`, recorded first if the walk starts from the
// head. `*out_moved` is false, and nothing changes, at the oldest jump. The
// jump in `*out` is good until the list is next changed.
MUST_CHECK Status jumps_backward(Jumps *j, Arena *scratch, Document *here_doc, i32 here_buffer,
                                 const Selection *here, isize count, Jump *out, bool *out_moved);
// Steps `count` places forward. False, and nothing changes, at the newest.
bool jumps_forward(Jumps *j, isize count, Jump *out);

// Drops every jump into buffer `buffer_id`, which is being closed and whose
// document is still alive.
void jumps_forget_buffer(Jumps *j, i32 buffer_id);

#endif
