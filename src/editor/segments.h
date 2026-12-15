// Segments: parts of the status line that code sets at run time.
//
// The built-in parts of the status line (EditorStatusSegment) say what the
// editor knows. A segment here has a name, and says what its owner last told
// it to: a caller registers the name, sets and clears its text as that
// changes, and removes the segment when it is done with it. Nothing is asked
// of the owner when a frame is drawn.
//
// A segment is for the whole editor, with one text, or for one buffer at a
// time, with a text for each buffer it was given one for; each window's
// status line shows the text of the buffer it shows.
//
// The settings `statusline-left`, `statusline-center` and `statusline-right`
// place a segment by its name, among the built-in ones. They may name one
// that no one has registered yet: it shows nothing until someone does. A
// registered segment that no setting places is drawn first in the right
// part, in the order registered. When the row is short, segments give way
// whole, the last drawn first (render_status in editor/editor.c).
//
// There is room for SEGMENTS_MAX names, registered or placed by the settings.
// A place in a setting is the number EDITOR_STATUS_CUSTOM + the name's slot
// in `items`; a slot is free again once its name is neither registered nor
// in a setting.
#ifndef CELIX_EDITOR_SEGMENTS_H
#define CELIX_EDITOR_SEGMENTS_H

#include "base/base.h"
#include "mem/arena.h"
#include "mem/pool.h"

typedef struct Editor Editor;
typedef struct Buffer Buffer;

// The most names there can be, and the bytes a name, a text and the name of
// a style may take.
#define SEGMENTS_MAX 32
#define SEGMENTS_NAME_MAX 32
#define SEGMENTS_TEXT_MAX 96
#define SEGMENTS_STYLE_MAX 48

// What a segment says: for the buffer with id `buffer_id`, or for the whole
// editor (0). `style` is the name of one of the theme's styles, looked up
// when it is drawn; none (`style_len` 0) is the status line's own.
typedef struct SegmentsText {
    struct SegmentsText *next;
    i32 buffer_id;
    u8 len;
    u8 style_len;
    u8 text[SEGMENTS_TEXT_MAX];
    u8 style[SEGMENTS_STYLE_MAX];
} SegmentsText;

// A name (`name_len` 0 for a free slot), whether someone has registered it,
// and then whether it is for one buffer at a time and the texts it was given.
typedef struct SegmentsItem {
    u8 name[SEGMENTS_NAME_MAX];
    u8 name_len;
    bool registered;
    bool per_buffer;
    SegmentsText *texts;
} SegmentsItem;

typedef struct Segments {
    Pool texts;
    SegmentsItem items[SEGMENTS_MAX];
} Segments;

// Texts are kept in `a`, which must outlive `s`.
void segments_init(Segments *s, Arena *a);

// Registers a segment called `name`: 1 to SEGMENTS_NAME_MAX of a-z, 0-9,
// '.', '-' and '_', the first a letter (CX_ERR_INVALID_ARG otherwise). It
// has no text yet. CX_ERR_EXISTS if the name is registered already,
// CX_ERR_OVERFLOW if there are SEGMENTS_MAX names.
MUST_CHECK Status segments_register(Editor *ed, Str name, bool per_buffer);

// Makes the registered segment `name` say `text` in the theme's style
// `style` (empty for the status line's own; a name the theme does not have
// is drawn so too): for `buffer`, if the segment is for one buffer at a time,
// and otherwise `buffer` is NULL. An empty `text` clears it, and the segment
// takes no room. Text past SEGMENTS_TEXT_MAX bytes is cut off, between
// characters, and control characters are kept as spaces. A frame is asked
// for (editor_wake) only if the text or the style is not what it was.
// CX_ERR_NOT_FOUND if no such segment is registered; CX_ERR_INVALID_ARG for
// a buffer where none belongs or none where one does, or a style's name
// over SEGMENTS_STYLE_MAX bytes; CX_ERR_ENCODING for text that is not UTF-8.
MUST_CHECK Status segments_set(Editor *ed, Str name, const Buffer *buffer, Str text, Str style);

// Takes the registered segment `name` away, with its texts; the settings
// that place the name keep doing so, for whoever registers it next.
// CX_ERR_NOT_FOUND if no such segment is registered.
MUST_CHECK Status segments_remove(Editor *ed, Str name);

// Drops what was set for buffer `buffer_id`, which is being closed.
void segments_forget_buffer(Segments *s, i32 buffer_id);

// For the settings. `*out` is the number that stands for `name` in a status
// line setting, whether or not it is registered; its slot is taken until
// segments_sweep finds it in no setting. CX_ERR_INVALID_ARG for what cannot
// be a name and CX_ERR_OVERFLOW when there is no slot left, with the reason
// in `err`.
MUST_CHECK Status segments_place(Editor *ed, Str name, i64 *out, Err *err);
// The name that `value` of a status line setting stands for; empty if it
// stands for a built-in segment.
Str segments_placed_name(const Editor *ed, i64 value);
// True if one of the status line settings holds slot `slot`.
bool segments_is_placed(const Editor *ed, i32 slot);
// Frees the slots of names that are neither registered nor in a status line
// setting: called after such a setting has changed.
void segments_sweep(Editor *ed);

// What the registered segment in slot `slot` says of the buffer with id
// `buffer_id`: NULL if it says nothing, or no segment is registered there.
const SegmentsText *segments_text(const Segments *s, i32 slot, i32 buffer_id);

#endif
