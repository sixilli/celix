// Diagnostics: what is said to be wrong with a document, and where.
//
// A language server sends the whole list for a document at once, and each
// list replaces the one before. In between, the text is edited, and each
// diagnostic is carried along with the text it is about (diagnostics_map),
// so that it stays on the right words until the server sends a new list.
//
// Places are byte offsets into the document. Items are kept in order of
// where they start.
#ifndef CELIX_EDITOR_DIAGNOSTICS_H
#define CELIX_EDITOR_DIAGNOSTICS_H

#include "base/base.h"
#include "core/changeset.h"
#include "mem/arena.h"

typedef enum DiagnosticSeverity {
    DIAGNOSTIC_ERROR,
    DIAGNOSTIC_WARNING,
    DIAGNOSTIC_INFO,
    DIAGNOSTIC_HINT,
    DIAGNOSTIC_SEVERITY_COUNT
} DiagnosticSeverity;

typedef struct Diagnostic {
    isize from; // the stretch of text it is about; may be empty
    isize to;
    DiagnosticSeverity severity;
    Str message;
    Str source; // who says so ("clang"); may be empty
} Diagnostic;

typedef struct Diagnostics {
    Arena arena; // the items and their text; reserved when first needed
    Diagnostic *items;
    isize count;
    isize by_severity[DIAGNOSTIC_SEVERITY_COUNT];
} Diagnostics;

// Replaces the list with a copy of `items`, which need not be in order,
// for a text `text_len` bytes long: places past its end are moved to it,
// and an end before its start is moved to the start.
MUST_CHECK Status diagnostics_set(Diagnostics *d, const Diagnostic *items, isize count,
                                  isize text_len);
// Empties the list. Keeps the memory for the next.
void diagnostics_clear(Diagnostics *d);
void diagnostics_destroy(Diagnostics *d);

// Carries every item along with the text through an edit.
void diagnostics_map(Diagnostics *d, const ChangeSet *changes);

// The most severe diagnostic touching `pos` (the first of those, if there
// are several): one whose stretch holds it, or an empty one exactly at it.
// NULL if there is none.
const Diagnostic *diagnostics_at(const Diagnostics *d, isize pos);
// The first diagnostic starting after `pos`, going round to the first of
// all past the last; with `backward`, the last one starting before `pos`,
// going round the other way. NULL if there are none.
const Diagnostic *diagnostics_next(const Diagnostics *d, isize pos, bool backward);
// The most severe of the diagnostics on the lines from `from` to `to` (byte
// offsets of the starts of the first and of the line after the last):
// those that start there. DIAGNOSTIC_SEVERITY_COUNT if none do. Binary
// search over the items, which are kept sorted by start (diagnostics_set
// sorts them, diagnostics_map preserves the order).
DiagnosticSeverity diagnostics_worst_in(const Diagnostics *d, isize from, isize to);

#endif
