// Position: where something is in a text, as a language server says it.
//
// A server gives a place as a line and a distance along it, both counted
// from zero. The distance is in the units server and editor agreed on when
// they started: bytes of UTF-8, or (the protocol's default, and all that
// older servers know) units of UTF-16, in which a character outside the
// basic plane counts two. The editor's own places are byte offsets.
#ifndef CELIX_LSP_POSITION_H
#define CELIX_LSP_POSITION_H

#include "base/base.h"
#include "core/rope.h"

typedef enum LspEncoding {
    LSP_ENCODING_UTF16, // what a server uses unless it says otherwise
    LSP_ENCODING_UTF8
} LspEncoding;

typedef struct LspPosition {
    isize line;
    isize character;
} LspPosition;

typedef struct LspRange {
    LspPosition start;
    LspPosition end;
} LspRange;

// The server's name for the byte offset `pos`. Requires 0 <= pos <= r.len.
LspPosition lsp_position_at(Rope r, isize pos, LspEncoding encoding);

// The byte offset a server's position means. A line past the last is the
// end of the text; a distance past the end of its line is the end of the
// line (before its line break), as the protocol asks; a distance that
// falls inside a character is the start of that character.
isize lsp_position_offset(Rope r, LspPosition position, LspEncoding encoding);

// A walk over a text to many of a server's positions, each found as
// lsp_position_offset finds it: one on the line of the one before and not
// before it costs only the distance between them, not a walk from the line's
// start, and a run of ASCII costs no lookup in the rope per character. Made
// by lsp_position_walk; for one rope, which must not change while it is
// walked.
typedef struct LspPositionWalk {
    Rope r;
    LspEncoding encoding;
    isize line; // the line it is on, -1 before the first position
    isize line_start;
    isize line_end;
    isize at;    // where it is on that line
    isize units; // and how far along it that is
    Str chunk;   // the rope's chunk it last read, from `chunk_start`
    isize chunk_start;
} LspPositionWalk;

static inline LspPositionWalk lsp_position_walk(Rope r, LspEncoding encoding) {
    LspPositionWalk w = {r, encoding, -1, 0, 0, 0, 0, {0}, 0};
    return w;
}

// The byte offset `position` means, as lsp_position_offset says.
isize lsp_position_walk_to(LspPositionWalk *w, LspPosition position);

// The byte offset in `s`, a text of one line, at the distance `units` along
// it; the end of `s` if that is past it, and the start of a character if it
// falls inside one. For what a server counts along a string of its own
// (the label of a signature).
isize lsp_units_to_bytes(Str s, isize units, LspEncoding encoding);

#endif
