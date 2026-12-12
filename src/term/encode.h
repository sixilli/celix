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
// only reads it. Colour comes from the environment; the two below from the
// terminal's answers to term_encode_query, so they are false until then.
typedef struct TermCaps {
    ColorLevel colors;
    bool sync_output;    // frames can be bracketed so they appear all at once
    bool kitty_keyboard; // unambiguous key reporting is available
    // The colour behind everything, as the theme has it. A style whose
    // background is another colour, but which the palette cannot tell from
    // this one (no colour, or 16), is drawn reversed so that it still
    // stands out: the cursor, the selection and the status line.
    Color base_background;
    // Underlines of other shapes than a line, and in a colour of their own,
    // can be drawn (SGR 4:x and 58). Without, every underline is a plain
    // line in the text's colour.
    bool styled_underline;
    // The colour the terminal reported as its own background, asked for
    // before it was changed (term_encode_query_background); COLOR_DEFAULT
    // until it answers, and for ever if it does not.
    Color reported_background;
} TermCaps;

// The nearest colour the terminal can show.
Color term_color_downgrade(Color c, ColorLevel level);

// --- Frames ------------------------------------------------------------------

// Appends the bytes that make a screen showing `prev` show `next`. Only
// cells that differ are sent. `prev` may be NULL, or a different size, in
// which case the whole of `next` is sent. If nothing differs, nothing is
// appended.
//
// Output is kept short: a gap of up to three unchanged plain cells is
// rewritten instead of jumped over, a style change sends only what differs,
// and a blank tail of a row is erased with one sequence. Against that, the
// width terminals give anything but one printable ASCII byte cannot be
// relied on, so the cell after such a cell is always positioned absolutely.
// A blank tail is erased with the background of the cursor's style, which a
// terminal that does not erase in colour would get wrong.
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

// Asks the terminal to put `text` on the clipboard of the machine it is
// shown on (OSC 52): the system clipboard, or with `primary` the primary
// selection. Works through ssh, where no clipboard program can reach it. A
// terminal that does not allow it ignores the sequence. Writes nothing to
// the screen. Terminals limit its size (about 100 KB as sent); the caller
// decides what is too much.
MUST_CHECK Status term_encode_clipboard(bool primary, Str text, StrBuf *out);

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
// be given the same `caps` and `modes`. Leaving also ends a synchronised-
// output bracket that may be open, if `caps` has that capability.
MUST_CHECK Status term_encode_enter(const TermCaps *caps, const TermModes *modes, StrBuf *out);
MUST_CHECK Status term_encode_leave(const TermCaps *caps, const TermModes *modes, StrBuf *out);

// Turns mouse reporting on, or off again: what entering and leaving send for
// it, and what a change of the setting in mid-session sends.
MUST_CHECK Status term_encode_mouse(bool on, StrBuf *out);

// Turns the kitty keyboard protocol on, or off again: what entering and
// leaving send for it, for a terminal found to have it after entering.
MUST_CHECK Status term_encode_kitty_keyboard(bool on, StrBuf *out);

// Asks the terminal whether it has synchronised output and the kitty
// keyboard protocol, then for its device attributes. Every terminal answers
// the last, so its answer means no other is still to come; nothing waits
// for it. A terminal ignores a question it does not know.
MUST_CHECK Status term_encode_query(StrBuf *out);

// Asks the terminal for its background colour (OSC 11). It must be sent
// before anything that changes that colour (term_encode_background): the
// terminal answers with what it has when it reaches the question, so one sent
// ahead of the first frame is answered with the colour the user chose, and
// one sent after it with ours. A terminal ignores a question it does not know.
MUST_CHECK Status term_encode_query_background(StrBuf *out);

#endif
