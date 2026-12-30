// Screen: the terminal as a place to show frames.
//
// It owns two grids: the frame being drawn and the frame last shown.
// Presenting sends the difference to the terminal in one write and swaps
// them. Everything is direct terminal calls, so the first frame can be
// shown before the event loop exists.
#ifndef CELIX_TERM_SCREEN_H
#define CELIX_TERM_SCREEN_H

#include "base/base.h"
#include "core/grid.h"
#include "mem/arena.h"
#include "term/encode.h"

typedef struct InputEvent InputEvent;

typedef struct Screen {
    Arena grids; // both grids; reset on resize
    Arena out;   // the bytes of the frame being sent; reset every frame
    Grid frames[2];
    i32 drawing;      // index of the grid being drawn into
    bool shown_valid; // the other grid holds what the terminal is showing
    // The cursor as the terminal has it, once a present has set it.
    bool cursor_shown_valid;
    i32 cursor_shown_x;
    i32 cursor_shown_y;
    CursorShape cursor_shown_shape;
    bool cursor_shown_visible;
    i32 width;
    i32 height;
    TermCaps caps;
    TermModes modes;
    bool entered;
    // Build every frame but send nothing: for measuring, and for running
    // with no terminal attached.
    bool dry_run;
    isize bytes_last_frame;
    // The terminal's own background (screen_set_background): what is
    // wanted, what the terminal has been told, and whether it has ever
    // been told anything, which is what decides if leaving must undo it.
    Color background;
    Color background_sent;
    bool background_touched;
} Screen;

// What can be told about the terminal without asking it: colour depth from
// the COLORTERM and TERM environment variables, and whether this is Windows
// Terminal. Pass empty strings for variables that are not set. Terminals
// known to draw 24-bit colour by name count as such, "dumb" has none, a few
// old console types have 16, and any other name is taken to have 256. Those
// named, and Windows Terminal, draw styled underlines and support
// synchronised output (which is turned off again if the mode 2026 query
// reports otherwise); others are taken not to until their query answers
// arrive.
TermCaps term_caps_from_environment(Str colorterm, Str term, bool windows_terminal);

MUST_CHECK Status screen_init(Screen *s, TermCaps caps, TermModes modes, bool dry_run);
void screen_destroy(Screen *s);

// Sets the size, discarding both frames: the next present redraws everything.
MUST_CHECK Status screen_resize(Screen *s, i32 width, i32 height);

// Switches the terminal to the editor's screen and reporting modes, and
// back. screen_leave does nothing unless the screen has been entered (by
// screen_enter or by screen_present). Entering also asks the terminal for
// its background colour (term_encode_query_background), unless it has no
// colour, ahead of the first frame, which changes that colour; the answer
// comes as input.
MUST_CHECK Status screen_enter(Screen *s);
void screen_leave(Screen *s);

// Asks the terminal what it can do (term_encode_query). Meant for once the
// first frame is up; the answers arrive as input, for screen_take_reply.
// Nothing waits for them: until one comes, frames are sent as before.
MUST_CHECK Status screen_query(Screen *s);

// Takes the terminal's answer to a query: a report that it has synchronised
// output brackets every frame from the next on; a report of keyboard flags
// switches the kitty keyboard protocol on at once (if the screen is
// entered), and off again on leaving or if the program dies, and says the
// terminal draws styled underlines (the next present redraws everything for
// it, if it was not known before); a bracket left
// open by a crash in mid-frame is closed too. A report of the background
// colour (OSC 11) that reads as a colour is kept in `caps.reported_background`;
// one that does not changes nothing. Any other reply changes nothing. An
// answer may come at any time, more than once.
//
// `*out_stale` is set when the answer makes what the terminal is showing
// wrong: a frame is up that was sent for a terminal without styled
// underlines, where its curls, dots, dashes and underline colours went out
// as plain lines. The caller then presents a frame at once; nothing else
// would until the next key, and a diagnostic's underline would stay a plain
// line that long. It is not set when no frame is up yet.
MUST_CHECK Status screen_take_reply(Screen *s, const InputEvent *reply, bool *out_stale);

// Says what colour lies behind everything the frames draw, so that the
// parts of the window no frame can reach (the terminal's margin, a strip
// at the edge) are that colour too and not the terminal's own. Takes
// effect with the next frame. Only an RGB colour can be asked for; any
// other gives the terminal its own background back. Whatever is set is
// undone on leaving, and if the program dies.
void screen_set_background(Screen *s, Color background);

// Changes the colour depth frames are encoded at. A different depth makes
// the next present redraw everything, as what the terminal shows was sent
// in the old one; the same depth changes nothing.
void screen_set_color_level(Screen *s, ColorLevel level);

// Turns mouse reporting on or off. Before the screen is entered it only
// sets what entering will do; after, the terminal is told at once, and what a
// crash must undo follows. The same setting changes nothing.
MUST_CHECK Status screen_set_mouse(Screen *s, bool on);

// The grid to draw the next frame into.
Grid *screen_grid(Screen *s);

// Shows what was drawn, with the cursor at (x, y) in the given shape, or
// hidden. If the screen has not been entered yet, enters it in the same
// write as the first frame so the terminal never shows an empty alternate
// screen before the frame is ready. Only what differs from the last present
// is sent: a present of an unchanged grid and cursor writes nothing, so a
// blinking cursor is not restarted.
MUST_CHECK Status screen_present(Screen *s, i32 cursor_x, i32 cursor_y, CursorShape shape,
                                 bool cursor_visible);

#endif
