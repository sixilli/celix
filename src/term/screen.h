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

typedef struct Screen {
    Arena grids; // both grids; reset on resize
    Arena out;   // the bytes of the frame being sent; reset every frame
    Grid frames[2];
    i32 drawing;      // index of the grid being drawn into
    bool shown_valid; // the other grid holds what the terminal is showing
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
// Terminal. Pass empty strings for variables that are not set.
TermCaps term_caps_from_environment(Str colorterm, Str term, bool windows_terminal);

MUST_CHECK Status screen_init(Screen *s, TermCaps caps, TermModes modes, bool dry_run);
void screen_destroy(Screen *s);

// Sets the size, discarding both frames: the next present redraws everything.
MUST_CHECK Status screen_resize(Screen *s, i32 width, i32 height);

// Switches the terminal to the editor's screen and reporting modes, and
// back. screen_leave does nothing unless screen_enter succeeded.
MUST_CHECK Status screen_enter(Screen *s);
void screen_leave(Screen *s);

// Says what colour lies behind everything the frames draw, so that the
// parts of the window no frame can reach (the terminal's margin, a strip
// at the edge) are that colour too and not the terminal's own. Takes
// effect with the next frame. Only an RGB colour can be asked for; any
// other gives the terminal its own background back. Whatever is set is
// undone on leaving, and if the program dies.
void screen_set_background(Screen *s, Color background);

// The grid to draw the next frame into.
Grid *screen_grid(Screen *s);

// Shows what was drawn, with the cursor at (x, y) in the given shape, or
// hidden.
MUST_CHECK Status screen_present(Screen *s, i32 cursor_x, i32 cursor_y, CursorShape shape,
                                 bool cursor_visible);

#endif
