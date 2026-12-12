// Diagnostics: what is said to be wrong with a document, and where.
//
// A language server sends the whole list for a document at once, and each
// list replaces the one before from that server; the lists of the servers a
// document is open in are kept apart, and are one list to everything that
// draws, counts or goes through them. In between, the text is edited, and each
// diagnostic is carried along with the text it is about (diagnostics_map),
// so that it stays on the right words until the server sends a new list.
//
// Places are byte offsets into the document. Items are kept in order of
// where they start.
#ifndef CELIX_EDITOR_DIAGNOSTICS_H
#define CELIX_EDITOR_DIAGNOSTICS_H

#include "base/base.h"
#include "core/changeset.h"
#include "lsp/client.h"
#include "mem/arena.h"

typedef enum DiagnosticSeverity {
    DIAGNOSTIC_ERROR,
    DIAGNOSTIC_WARNING,
    DIAGNOSTIC_INFO,
    DIAGNOSTIC_HINT,
    DIAGNOSTIC_SEVERITY_COUNT
} DiagnosticSeverity;

// What else a server says of the text a diagnostic is about, the bits of
// `Diagnostic.tags`.
enum {
    DIAGNOSTIC_TAG_UNNECESSARY = 1 << 0, // unused or unreachable
    DIAGNOSTIC_TAG_DEPRECATED = 1 << 1
};

typedef struct Diagnostic {
    isize from; // the stretch of text it is about; may be empty
    isize to;
    DiagnosticSeverity severity;
    Str message; // with the server's code for it after, in brackets, if it gave one
    Str source;  // who says so ("clang"); may be empty
    u8 tags;
    // What the server sent, for sending it back when asked about the text
    // (code actions): its message alone, its code as text (a number if
    // `code_number`; may be empty), and its data as JSON (may be empty).
    Str said;
    Str code;
    bool code_number;
    Str data;
    // Other places the server says it is about, with a note on each, as the
    // client reads them (at most LSP_RELATED_MAX); in the list's arena.
    const LspRelated *related;
    isize related_count;
    i32 owner; // whose list it is in (diagnostics_set)
} Diagnostic;

typedef struct Diagnostics {
    // The items and their text, in `arenas[current]`; the other is where the
    // next list is made. Each is reserved when first needed.
    Arena arenas[2];
    i32 current;
    Diagnostic *items;
    isize count;
    // Grows whenever the list is replaced or emptied, though not as the
    // items are carried through an edit: for whoever keeps what it worked
    // out of the list.
    u64 generation;
    isize by_severity[DIAGNOSTIC_SEVERITY_COUNT];
    isize longest; // the most bytes any item covers, at least 1 if there are any
} Diagnostics;

// Replaces the items of `owner` (a number the caller gives each source of
// them) with a copy of `items`, which need not be in order and are given that
// owner, for a text `text_len` bytes long: places past its end are moved to
// it, and an end before its start is moved to the start. The items of other
// owners are kept. With no items it cannot fail. On failure (out of memory)
// the items of `owner` are gone and the others kept.
MUST_CHECK Status diagnostics_set(Diagnostics *d, i32 owner, const Diagnostic *items,
                                  isize count, isize text_len);
// What a severity is called in a list of diagnostics: "error", "warning",
// "info", "hint".
const char *diagnostics_severity_name(DiagnosticSeverity severity);

// Empties the list, of every owner. Keeps the memory for the next.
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
// The index of the first item that may reach `pos`, one that starts before
// it and covers it included; every item before it ends at or before `pos`
// (an empty one covers its own byte). Binary search, from where the
// longest item could start: the count if none can.
isize diagnostics_first_reaching(const Diagnostics *d, isize pos);

#endif
