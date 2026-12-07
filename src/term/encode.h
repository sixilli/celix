// Encode: turns grids into the bytes a terminal understands.
//
// This is the only code that writes escape sequences. It is pure: it
// appends to a buffer and never touches the terminal, so everything here is
// tested by feeding its output to a terminal emulator and comparing screens.
//
// Sequences used are the common subset every modern terminal implements
// (ECMA-48 / xterm), chosen by the capabilities passed in rather than by
// looking anything up in a terminal database.
#ifndef CELIX_TERM_ENCODE_H
#define CELIX_TERM_ENCODE_H

#include "base/base.h"
#include "core/grid.h"
#include "core/strbuf.h"

// --- Capabilities ----------------------------------------------------------

typedef enum ColorLevel {
    COLOR_LEVEL_NONE, // no colour at all; attributes only
    COLOR_LEVEL_16,
    COLOR_LEVEL_256,
    COLOR_LEVEL_TRUE  // 24-bit
} ColorLevel;

// What the terminal can do. Filled in by capability detection; the encoder
// only reads it.
typedef struct TermCaps {
    ColorLevel colors;
    bool sync_output;    // frames can be bracketed so they appear all at once
    bool kitty_keyboard; // unambiguous key reporting is available
} TermCaps;

// The nearest colour the terminal can show.
Color term_color_downgrade(Color c, ColorLevel level);

// --- Frames ------------------------------------------------------------------

// Appends the bytes that make a screen showing `prev` show `next`. Only
// cells that differ are sent. `prev` may be NULL, or a different size, in
// which case the whole of `next` is sent. If nothing differs, nothing is
// appended.
//
// The cursor is left wherever the last write put it; set it afterwards with
// term_encode_cursor.
MUST_CHECK Status term_encode_frame(const Grid *prev, const Grid *next, const TermCaps *caps,
                                    StrBuf *out);

typedef enum CursorShape {
    CURSOR_BLOCK,
    CURSOR_UNDERLINE,
    CURSOR_BAR
} CursorShape;

// The terminal's own background: the colour of whatever the program cannot
// draw on, which is the margin a terminal keeps around its cells and the
// strip left over when the window is not a whole number of cells wide or
// high. An RGB colour makes that the terminal's background; any other
// (COLOR_DEFAULT, say) puts back the one the terminal was set up with.
// A terminal that does not know the request ignores it.
MUST_CHECK Status term_encode_background(Color background, StrBuf *out);

// Places the cursor at (x, y), counting from 0, with the given shape; or
// hides it.
MUST_CHECK Status term_encode_cursor(i32 x, i32 y, CursorShape shape, bool visible, StrBuf *out);

// --- Session -----------------------------------------------------------------

typedef struct TermModes {
    bool mouse;           // report clicks, drags and the wheel
    bool focus;           // report gaining and losing focus
    bool bracketed_paste; // mark pasted text so it is not read as typing
} TermModes;

// Switches to the alternate screen and turns on the requested reporting;
// and the reverse, which leaves the terminal as it was found. The two must
// be given the same `caps` and `modes`.
MUST_CHECK Status term_encode_enter(const TermCaps *caps, const TermModes *modes, StrBuf *out);
MUST_CHECK Status term_encode_leave(const TermCaps *caps, const TermModes *modes, StrBuf *out);

// Asks the terminal what it supports. The answers arrive as INPUT_REPLY
// events; the last one asked for (device attributes) is answered by every
// terminal, so its arrival means no more answers are coming.
MUST_CHECK Status term_encode_queries(StrBuf *out);

#endif
