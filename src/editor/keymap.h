// Keymap: which command a key, or a sequence of keys, runs.
//
// A keymap is a tree. Each key pressed takes one step down it; reaching a
// node that names a command runs it, reaching a node with further keys
// below it waits for the next key, and falling off the tree means the keys
// pressed so far are not bound.
//
// A keymap knows commands only as small integers (a command's id, or the
// number that stands for an action of the configuration), so this module
// has no idea what any command does.
// Building a keymap from the default table and from config.toml is the same
// operation: keymap_bind, once per binding, later bindings replacing
// earlier ones.
#ifndef CELIX_EDITOR_KEYMAP_H
#define CELIX_EDITOR_KEYMAP_H

#include "base/base.h"
#include "core/key.h"
#include "core/strbuf.h"
#include "mem/arena.h"

#define KEYMAP_NO_COMMAND (-1)
// A sequence longer than this is refused; nobody types one.
#define KEYMAP_MAX_SEQUENCE 8

typedef struct KeymapNode {
    Key key;
    i32 command;      // KEYMAP_NO_COMMAND if this node only leads further
    i32 first_child;  // index into the node array, 0 if none
    i32 next_sibling; // 0 if none
    // For the hints. On a node that leads further, what the keys below it
    // are; on one that runs a command, a description that stands in place of
    // the command's own. Empty if there is none.
    Str name;
} KeymapNode;

typedef struct Keymap {
    KeymapNode *items; // items[0] is the root, which has no key
    isize len;
    isize cap;
} Keymap;

MUST_CHECK Status keymap_init(Keymap *km, Arena *a);

// What binding a sequence made unreachable. `below` is how many bindings of
// longer sequences starting with it are gone. `prefix` is the length of a
// shorter sequence that ran a command and now only leads on to the new one,
// or 0 if there was none. Both are 0 when nothing was in the way.
typedef struct KeymapDisplaced {
    isize below;
    isize prefix;
} KeymapDisplaced;

// Binds a sequence of keys to a command, replacing what it was bound to.
// Binding a sequence removes anything bound to a longer sequence that
// starts with it, and binding a longer sequence unbinds its shorter
// prefixes: a key either runs a command or leads somewhere, never both.
// Pass KEYMAP_NO_COMMAND to unbind. A name or description the keys had goes
// with what they were bound to.
// CX_ERR_INVALID_ARG if the sequence is empty or too long.
// `out`, which may be NULL, says what the binding made unreachable.
MUST_CHECK Status keymap_bind(Keymap *km, Arena *a, const Key *keys, isize count, i32 command,
                              KeymapDisplaced *out);

// The same, with the keys written in key notation and separated by spaces:
// "g g", "C-w v", "space f", and without a report of what was displaced.
// CX_ERR_INVALID_ARG if any key is malformed.
MUST_CHECK Status keymap_bind_text(Keymap *km, Arena *a, Str keys, i32 command);

// Names the group of keys that follow the sequence, copying `name` into `a`:
// "Window" for "space w". The sequence must already lead to further keys, so
// name a group after binding what is in it. CX_ERR_INVALID_ARG if the
// sequence is empty or too long, CX_ERR_NOT_FOUND if no keys follow it.
MUST_CHECK Status keymap_set_name(Keymap *km, Arena *a, const Key *keys, isize count, Str name);

// The same, with the keys written in key notation and separated by spaces.
// CX_ERR_INVALID_ARG if any key is malformed.
MUST_CHECK Status keymap_set_name_text(Keymap *km, Arena *a, Str keys, Str name);

// Describes what the sequence runs, copying `text` into `a`: the hints show
// it in place of the command's own description. The sequence must already
// run a command, so describe a binding after making it. CX_ERR_INVALID_ARG
// if the sequence is empty or too long, CX_ERR_NOT_FOUND if it runs nothing.
MUST_CHECK Status keymap_set_description(Keymap *km, Arena *a, const Key *keys, isize count,
                                         Str text);

typedef enum KeymapStep {
    KEYMAP_UNBOUND, // no binding starts this way; the state is reset
    KEYMAP_PENDING, // more keys are needed
    KEYMAP_MATCHED  // *out_command is the command; the state is reset
} KeymapStep;

// Feeds one key. `*state` holds the position in the tree between calls:
// start it at 0, and it is reset to 0 whenever a sequence ends.
KeymapStep keymap_step(const Keymap *km, i32 *state, Key key, i32 *out_command);

// The keys that can follow from `state`, for which-key hints. Fills up to
// `cap` nodes and returns how many there are.
isize keymap_children(const Keymap *km, i32 state, const KeymapNode **out, isize cap);

// Writes to `out` the sequences bound to `command`, in key notation and
// separated by ", ", at most `max` of them. Nothing is written for a command
// with no key.
MUST_CHECK Status keymap_keys_of(const Keymap *km, i32 command, isize max, StrBuf *out);

#endif
