// Auto-save: writing buffers with changes without being asked, off by
// default.
//
// Two settings turn it on. `auto-save-focus-lost` writes every buffer with
// changes when the terminal reports that it lost focus. `auto-save-delay`
// writes a buffer once it has been left unchanged for that many milliseconds;
// it needs the event loop, and with none nothing is written. Both go through
// command_write_buffer, which is what `:write-all` uses, so a buffer with no
// file, one still being read in the background, one whose file changed on
// disk and a read-only one are not written. Such a refusal is said once per
// buffer, until a write of it succeeds, and is not retried until the text
// changes again.
#ifndef CELIX_EDITOR_AUTO_SAVE_H
#define CELIX_EDITOR_AUTO_SAVE_H

#include "base/base.h"

typedef struct Editor Editor;

// What auto-save has seen of one buffer.
typedef struct AutoSaveState {
    u64 changes;        // the document's `changes` when last looked at
    u64 changed_ms;     // the loop's time when it was first seen at that count
    u64 failed_changes; // the `changes` at which the last write failed; 0 if none
    bool told;          // a failure has been said, and no write has worked since
} AutoSaveState;

// Starts, restarts or stops the timer that looks for idle buffers, from the
// `auto-save-delay` setting. Does nothing without an event loop; the
// editor calls it again when the loop is attached.
void auto_save_update(Editor *ed);

// Cancels the timer, as the editor ends.
void auto_save_stop(Editor *ed);

// The terminal lost focus: with `auto-save-focus-lost`, writes the buffers
// with changes. Returns whether anything on screen may have changed.
bool auto_save_focus_lost(Editor *ed);

#endif
