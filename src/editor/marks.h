// Marks: named places in the text, kept for as long as their buffer is open.
//
// A mark is a name (one printable ASCII character), a buffer and the range
// that was selected when it was set. Setting a name again moves it. The
// range is parked in the buffer's document (document_park_spans), as the
// jump list's places are, so every change to that text, whoever makes it,
// carries it along; a place whose text is deleted is left where the text
// was.
//
// This module is only the table. The editor's commands set marks, go to
// them and list them (editor/mark_picker).
#ifndef CELIX_EDITOR_MARKS_H
#define CELIX_EDITOR_MARKS_H

#include "base/base.h"
#include "core/selection.h"
#include "editor/document.h"

// The names a mark may have: '!' to '~'.
#define MARKS_NAME_FIRST '!'
#define MARKS_NAME_LAST '~'
#define MARKS_MAX (MARKS_NAME_LAST - MARKS_NAME_FIRST + 1)

typedef struct Mark {
    bool used;
    i32 buffer_id;
    Document *doc;
    DocumentSpan spans[2]; // the anchor, then the head
    DocumentSpans parked;
} Mark;

// Marks sit where they are in `items`, which must not move while they are
// parked: the slot of a name is `name - MARKS_NAME_FIRST`.
typedef struct Marks {
    Mark items[MARKS_MAX];
} Marks;

static inline bool marks_name_ok(u32 name) {
    return name >= MARKS_NAME_FIRST && name <= MARKS_NAME_LAST;
}

// Sets mark `name` (marks_name_ok) to `range` of `doc`, the document of
// buffer `buffer_id`, in place of what it was.
void marks_set(Marks *m, u32 name, Document *doc, i32 buffer_id, Range range);

// The mark `name`: false if it is not set. Otherwise `*out_buffer_id` is its
// buffer and `*out` where its text is now.
bool marks_get(const Marks *m, u32 name, i32 *out_buffer_id, Range *out);

// Drops every mark in buffer `buffer_id`, which is being closed and whose
// document is still alive.
void marks_forget_buffer(Marks *m, i32 buffer_id);

#endif
