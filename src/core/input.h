// Input: turns the bytes a terminal sends into events.
//
// A terminal reports keys, pasted text, mouse actions and answers to our
// questions as one byte stream of characters and escape sequences. This
// parser is pure: bytes in, events out. It never reads the terminal itself,
// which makes it testable, and fuzzable, without one.
//
// Understood: plain and UTF-8 characters; control characters; Alt as an ESC
// prefix; CSI and SS3 function and cursor keys with xterm modifiers; the
// kitty keyboard protocol (CSI u); bracketed paste; SGR mouse reports; focus
// reports; and replies to terminal queries, as CSI, OSC and DCS sequences.
// Sequences it does not recognise
// are reported as INPUT_UNKNOWN and otherwise ignored, never mistaken for
// typing.
//
// Sequences may arrive split across reads; the parser keeps what it needs.
#ifndef CELIX_CORE_INPUT_H
#define CELIX_CORE_INPUT_H

#include "base/base.h"
#include "core/key.h"

typedef enum InputKind {
    INPUT_KEY,
    INPUT_PASTE,     // a piece of pasted text; `paste_end` marks the last
    INPUT_MOUSE,
    INPUT_FOCUS_IN,
    INPUT_FOCUS_OUT,
    INPUT_REPLY,     // the terminal's answer to a query we sent
    INPUT_UNKNOWN    // a well-formed sequence we have no meaning for
} InputKind;

typedef enum MouseButton {
    MOUSE_NONE, // movement with no button held
    MOUSE_LEFT,
    MOUSE_MIDDLE,
    MOUSE_RIGHT,
    MOUSE_WHEEL_UP,
    MOUSE_WHEEL_DOWN,
    MOUSE_WHEEL_LEFT,
    MOUSE_WHEEL_RIGHT
} MouseButton;

typedef enum MouseAction {
    MOUSE_PRESS, // wheel steps are reported as presses
    MOUSE_RELEASE,
    MOUSE_DRAG,  // moved with a button held
    MOUSE_MOVE
} MouseAction;

typedef struct InputEvent {
    InputKind kind;

    Key key; // INPUT_KEY

    // INPUT_PASTE: the text. INPUT_REPLY (a string reply: see below) and
    // INPUT_UNKNOWN: the whole sequence as received. Valid until the next
    // call on the parser.
    Str text;
    bool paste_end;

    // INPUT_MOUSE. Column and row count from 0 at the top left.
    MouseButton button;
    MouseAction action;
    i32 column;
    i32 row;
    u32 mods; // KEY_MOD_* bits held during the mouse action

    // INPUT_REPLY: the byte that identifies the kind of reply ('c' for
    // device attributes, 'u' for keyboard protocol flags, 'y' for a mode
    // report, ...) and whether it carried the private marker '?'; its first
    // two parameters, 0 where absent. A reply that is a string has ']' (OSC)
    // or 'P' (DCS) for `reply_final`, and `text` is what lies between its
    // start and its end: for an OSC, what follows its number and ';', and
    // `reply_param[0]` is that number.
    u8 reply_final;
    bool reply_private;
    i32 reply_param[2];
} InputEvent;

typedef struct InputParser {
    u8 pending[256]; // an incomplete sequence, carried between calls
    i32 pending_len;
    bool in_paste;
} InputParser;

void input_parser_init(InputParser *p);

// Takes bytes from the front of `*input` until one event is complete.
// Returns true with the event in `*out`; call again for the next. Returns
// false when `*input` is used up without completing an event.
bool input_parser_next(InputParser *p, Str *input, InputEvent *out);

// An ESC byte on its own is ambiguous: the Escape key, or the start of a
// sequence whose remainder has not arrived yet. The caller decides by
// waiting: if nothing further arrives within a few milliseconds, call this
// to have whatever is pending treated as typed keys. Returns true with an
// event while there is one; call until it returns false.
//
// Inside a paste there is nothing to decide: no key can be part of it, and
// the end marker always comes. What may be the start of that marker is
// kept until the bytes after it show whether it is.
bool input_parser_flush(InputParser *p, InputEvent *out);

// True if bytes are being held that a flush would turn into keys. A string
// (OSC, DCS) that has begun is not one of them, however long it takes: it is
// dropped when a byte that cannot be in it comes, or when it grows too long;
// but an Escape typed in the middle of it, with nothing after, is.
bool input_parser_has_pending(const InputParser *p);

#endif
