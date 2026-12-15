// Decoration: what code other than the editor's own puts on a document's text
// to be drawn with it, and the store of them a document keeps. The counterpart
// of Neovim's extmarks. Retained: whoever owns one adds it when something
// changes, and every frame draws what is there without asking anybody.
//
// A decoration is a stretch of the text, [from, to), and one thing to draw
// (DecorationKind). Each belongs to a namespace, a number its owner was given,
// so that an owner can take all of its own away at once and nobody else's.
//
// Every change to the text carries the decorations along (decoration_edit), as
// it does a selection that is not a cursor: text put in at either end of one
// stays outside it, text put in inside it becomes part of it, and one whose
// text is all taken out is left empty where its text was. An empty one is
// still there: its sign, its text after the line and its overlay are drawn
// where it is, and only a style has nothing left to cover. An owner that
// wants it gone instead says so with `drop_deleted`; it does not come back
// when the deletion is undone. One that was added empty is never dropped.
//
// Where several cover a cell, the one of the highest `priority` is drawn
// over the others; among those of one priority, that of the highest namespace
// (the one handed out last); among those, the one that starts last.
//
// What it costs: a look-up (decoration_collect) costs by what it finds and the
// logarithm of what the store holds, plus one step for each DECORATION_BLOCK
// of a namespace before the place asked about. A change costs by the
// decorations between its first and its last place, and by those between the
// change before it and this one: typing at one place moves the hundred
// thousand after it in one step. Adding costs by those of the namespace that
// start after the new one, so an owner with many adds them in order.
#ifndef CELIX_CORE_DECORATION_H
#define CELIX_CORE_DECORATION_H

#include "base/base.h"
#include "core/changeset.h"
#include "mem/arena.h"

typedef enum DecorationKind {
    DECORATION_STYLE,   // the text of [from, to) is drawn in `style`
    DECORATION_SIGN,    // `text`, one column, in the gutter of the line `from` is in
    DECORATION_EOL,     // `text` after the end of the line `from` is in
    DECORATION_OVERLAY, // `text` over the cells from that of the character at `from` on
    DECORATION_KIND_COUNT
} DecorationKind;

// The most columns of an end-of-line or overlay text that are kept, counted
// with East Asian ambiguous characters two wide.
#define DECORATION_TEXT_COLUMNS_MAX 256

typedef struct Decoration {
    isize from;
    isize to;
    // Of every kind but DECORATION_STYLE: what is drawn. Kept as
    // virtual_text_append_label makes it (one line, every cluster with a
    // width), a sign cut to one column.
    Str text;
    i32 ns;       // the namespace, 0 or more
    i32 seq;      // set by decoration_collect: where it comes among its namespace's
    i16 priority; // see the top of this file
    u8 kind;      // a DecorationKind
    // How it looks, for whoever draws it to read: nothing here does. The view
    // takes it for an index into the theme's styles of source text
    // (theme_scope_for), 0 for none.
    u8 style;
    bool drop_deleted; // taken out of the store when all of its text is deleted
} Decoration;

// How many decorations of a namespace share one entry of `longest`.
#define DECORATION_BLOCK 1024

// The decorations of one namespace in one document, in order of `from`, those
// that start at one place in the order they were added.
typedef struct DecorationSpace {
    i32 id;
    Arena items_arena; // `items` and nothing else, so that they grow in place
    Arena text_arena;  // `longest`, then the texts
    Decoration *items;
    isize count; // 0: the slot is free for any namespace
    // The items from index `shifted` on are `shift` bytes further on in the
    // text than their `from` and `to` say: what a change does to everything
    // after it is kept here and not written to each.
    isize shifted;
    isize shift;
    // For each DECORATION_BLOCK of items, a length none of them exceeds.
    isize *longest;
    isize signs; // how many are DECORATION_SIGN
} DecorationSpace;

// A document's store. Zeroed is empty; memory is reserved when first needed.
typedef struct Decorations {
    Arena arena; // `spaces`
    DecorationSpace *spaces;
    isize space_count;
    isize signs; // how many DECORATION_SIGN there are in all
} Decorations;

// Decorations that decoration_collect found, lowest first in the order they
// are drawn over each other. `from` and `to` are places in the text.
typedef struct DecorationList {
    const Decoration *items;
    isize count;
} DecorationList;

// Adds a copy of `d` (its `seq` is not read) to the store of a text
// `text_len` bytes long. CX_ERR_INVALID_ARG, and nothing added, if its
// stretch does not lie in the text, or it is of a kind that draws `text` and
// has none that can be drawn. On any failure the store is as it was.
MUST_CHECK Status decoration_add(Decorations *s, const Decoration *d, isize text_len);

// Takes out every decoration of namespace `ns`. Keeps the memory.
void decoration_clear(Decorations *s, i32 ns);
// Takes out every decoration: for a text that no change leads to.
void decoration_clear_all(Decorations *s);
// Safe on a zeroed store.
void decoration_destroy(Decorations *s);

// Carries every decoration through `changes`, as the top of this file says.
void decoration_edit(Decorations *s, const ChangeSet *changes);

// The decorations of `kind` that start in [from, to], `to` included; of
// DECORATION_STYLE, those that cover a byte and start there or reach past
// `from` from before it. The list is in `a`; empty on failure.
MUST_CHECK Status decoration_collect(const Decorations *s, Arena *a, DecorationKind kind,
                                     isize from, isize to, DecorationList *out);

#endif
