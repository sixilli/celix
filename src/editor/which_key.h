// WhichKey: what the keys that can follow do, shown while a key sequence
// is half typed ("g", "space", "m a"): each key, and the description of the
// command it runs.
//
// Shown at once by default. The configuration can put it off for a while
// (so that someone who types the whole sequence quickly never sees it) or
// turn it off: `which-key` and `which-key-delay` under [editor].
#ifndef CELIX_EDITOR_WHICH_KEY_H
#define CELIX_EDITOR_WHICH_KEY_H

#include "base/base.h"
#include "core/grid.h"
#include "editor/info_box.h"
#include "editor/keymap.h"
#include "editor/view.h"
#include "mem/arena.h"
#include "platform/loop.h"

typedef struct Editor Editor;

#define WHICH_KEY_DELAY_MAX_MS 10000

typedef struct WhichKey {
    bool enabled;
    i32 delay_ms;     // how long a sequence must be left half typed first
    bool shown;       // the hints are on screen (or will be at the next frame)
    LoopTimer *timer; // waiting out the delay
    bool registers_listed; // `:reg` asked for the registers; until the next key
    bool oil_listed;       // `?` (`oil_help`) asked for oil's keys; until the next key
    bool oil_was_listed;   // oil_listed at key start, so `?` toggles it off
} WhichKey;

// After a key has been handled: shows the hints if it left a sequence half
// typed (at once, or once the delay is up, when there is an event loop to
// wait with), and hides them otherwise.
void which_key_after_key(Editor *ed);

// Draws the hints over the text area (the rows above the status line), if
// they are to be shown. While a command waits for the name of a register,
// the hints are the registers that hold something, each with the start of
// its first value; `:reg` shows the same list until the next key. `f` is not
// read.
MUST_CHECK Status which_key_render(Editor *ed, Grid *g, LayerFrame *f);

// Appends what the key of `node`, a node of `km`, does: the description its
// binding was given (the node's name), or else its command's, or for a
// command that was removed its name; for a binding of the configuration that
// runs several steps, the steps (a command's name, ":" and a typed line, "@"
// and a macro's keys), with ", " between them; for a key that leads to more
// keys, "+" and the name of the group they are (the node's name), or how many
// there are if it has none. Right for every id a node can hold.
MUST_CHECK Status which_key_describe(const Editor *ed, const Keymap *km, const KeymapNode *node,
                                     StrBuf *out);

// One line standing for a register's `count` values (at least one): the
// start of the first with control characters written out (\n, \t, ^X), and
// how many more values there are. The text is allocated in `a`.
MUST_CHECK Status which_key_value_preview(Arena *a, const Str *values, isize count, Str *out);

// The registers that hold something, by name, each as a row: the name, and
// the start of the first value with control characters written out (\n, \t,
// ^X) and how many more values there are. `rows` has room for REGISTERS_MAX
// rows; the text is in the scratch arena. The count is in `out_count`.
MUST_CHECK Status which_key_register_rows(Editor *ed, InfoRow *rows, isize *out_count);

// Lets go of the timer, if one is waiting. For the editor's teardown.
void which_key_stop(Editor *ed);

#endif
