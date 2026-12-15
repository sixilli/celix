// Code lenses: commands a language server attaches to stretches of a document
// ("3 references", "Run test"), kept with the document for the view to draw
// after the end of the line each starts on (editor/diagnostic_text.h merges
// them into the virtual text), and for commands to run.
//
// A document holds the lenses of one answer at a time, and each answer
// replaces those before it. In between, every edit carries them along with
// the text, but for those on the lines the edit touched, which are dropped,
// as inlay hints are. A server may give a lens without its command, to be
// asked for when it is wanted (resolved): such a lens has no title, and is
// not drawn until it has. One that can never have a command, because its
// server does not resolve lenses, is not given to this module at all.
#ifndef CELIX_EDITOR_CODE_LENS_H
#define CELIX_EDITOR_CODE_LENS_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "mem/arena.h"

// The most lenses a document holds: those of an answer past this many, in
// the order of their places, are left out.
#define CODE_LENS_MAX 4096

typedef struct CodeLens {
    isize pos; // where its stretch starts
    u32 id;    // names it while it is kept (code_lens_find); given by code_lens_set
    Str title; // its command's title; empty while it has no command
    Str json;  // the lens as the server sent it, or as it gave it back resolved
    bool resolving; // its command has been asked for and not given yet
    bool failed;    // its command was asked for and could not be had: it is not asked again
} CodeLens;

typedef struct CodeLenses {
    Arena arena; // the items and their text; reserved when first needed
    CodeLens *items; // in order of place, those at one place in the order given
    isize count;
    u32 next_id;
    // Grows whenever what is drawn of them changes other than by being carried
    // through an edit: whoever keeps what it made of them keeps this with it.
    u64 generation;
} CodeLenses;

// Replaces the lenses with `lenses` (in any order; `id` and the flags are not
// read), their text copied. `scratch` holds the temporaries. On failure there
// are none.
MUST_CHECK Status code_lens_set(CodeLenses *l, Arena *scratch, const CodeLens *lenses,
                                isize count);
// No lenses. Keeps the memory for the next.
void code_lens_clear(CodeLenses *l);
// Safe on a zeroed one.
void code_lens_destroy(CodeLenses *l);

// The lens kept under `id`, or NULL if it has gone.
CodeLens *code_lens_find(const CodeLenses *l, u32 id);
// `lens`, one of `l`'s, now has a command: its title becomes `title` and its
// text `json` (both copied). On failure it is as it was, but no longer
// `resolving`.
MUST_CHECK Status code_lens_resolved(CodeLenses *l, CodeLens *lens, Str title, Str json);

// Carries the lenses through `changes`, made to the text `before`: those on a
// line a change touched (changeset_lines) are dropped, the others move with
// their text.
void code_lens_edit(CodeLenses *l, Rope before, const ChangeSet *changes);

#endif
