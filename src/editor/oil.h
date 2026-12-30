// Oil: editable directory buffers, in the style of oil.nvim.
//
// An oil buffer lists the entries of one directory as ordinary editable text
// (directories ending in "/", files without). Moving through directories
// reuses an unmodified oil buffer; editing lines and saving reconciles the
// buffer against the snapshot last read from disk to create, rename and
// delete entries after asking in the dialog.
#ifndef CELIX_EDITOR_OIL_H
#define CELIX_EDITOR_OIL_H

#include "base/base.h"
#include "editor/document.h"
#include "mem/arena.h"

typedef struct Editor Editor;
typedef struct Buffer Buffer;
typedef struct CommandContext CommandContext;
typedef struct Grid Grid;

typedef struct OilEntry {
    Str name;    // base name without trailing '/', in OilBuffer.arena
    bool is_dir; // true for directories and links to directories
    bool is_link;
} OilEntry;

typedef struct OilBuffer {
    Arena arena;         // reserved on first use (MB(16)), reset on reload
    Str dir;             // normalized full path of directory; empty if not an oil buffer
    Str display_dir;     // dir with trailing '/' (or system sep) for display
    OilEntry *entries;   // snapshot of entries as last loaded from disk
    isize entry_count;
    DocumentSpans spans; // parked in Buffer.doc: [line_start, line_end) per entry, grows = false
    bool spans_parked;
    bool show_hidden;    // false by default; toggled by oil_toggle_hidden
} OilBuffer;

bool oil_is_buffer(const Buffer *b);
bool oil_focused(const Editor *ed);
void oil_buffer_destroy(Document *doc, OilBuffer *oil);
void oil_theme_changed(Editor *ed);
void oil_focus_gained(Editor *ed);
MUST_CHECK Status oil_render_bottom(Editor *ed, Grid *g, i32 y);

MUST_CHECK Status oil_open_dir(Editor *ed, Str dir, Str focus_name, Err *err);
MUST_CHECK Status oil_reload(Editor *ed, Buffer *b, Err *err);
MUST_CHECK Status oil_save(Editor *ed, Buffer *b, bool force, const char *ask);

// Built-in commands
MUST_CHECK Status oil_parent(const CommandContext *cc);
MUST_CHECK Status oil_select(const CommandContext *cc);
MUST_CHECK Status oil_select_vsplit(const CommandContext *cc);
MUST_CHECK Status oil_select_hsplit(const CommandContext *cc);
MUST_CHECK Status oil_toggle_hidden(const CommandContext *cc);
MUST_CHECK Status oil_help(const CommandContext *cc);

// Typed command: :oil [dir]
MUST_CHECK Status oil_typed(const CommandContext *cc, Str argument);

#endif
