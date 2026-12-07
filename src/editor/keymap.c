#include "editor/keymap.h"

#include "core/array.h"

Status keymap_init(Keymap *km, Arena *a) {
    KeymapNode root = {{0, 0}, KEYMAP_NO_COMMAND, 0, 0};
    *km = (Keymap){0};
    return ARRAY_PUSH(a, km, &root);
}

// The child of `parent` for `key`, or 0.
static i32 find_child(const Keymap *km, i32 parent, Key key) {
    i32 n = km->items[parent].first_child;
    while (n != 0 && !key_eq(km->items[n].key, key)) n = km->items[n].next_sibling;
    return n;
}

Status keymap_bind(Keymap *km, Arena *a, const Key *keys, isize count, i32 command) {
    i32 node = 0;
    isize i;
    if (count < 1 || count > KEYMAP_MAX_SEQUENCE) return CX_ERR_INVALID_ARG;

    for (i = 0; i < count; i++) {
        Key key = key_normalize(keys[i]);
        i32 child = find_child(km, node, key);
        if (child == 0) {
            KeymapNode fresh = {key, KEYMAP_NO_COMMAND, 0, km->items[node].first_child};
            TRY(ARRAY_PUSH(a, km, &fresh));
            child = (i32)(km->len - 1);
            km->items[node].first_child = child;
        }
        // A key on the way to a longer sequence cannot also run a command.
        if (i + 1 < count) km->items[child].command = KEYMAP_NO_COMMAND;
        node = child;
    }
    km->items[node].command = command;
    // And a key that runs a command leads nowhere further. The nodes cut
    // loose stay in the arena, unreachable.
    km->items[node].first_child = 0;
    return CX_OK;
}

Status keymap_bind_text(Keymap *km, Arena *a, Str keys, i32 command) {
    Key sequence[KEYMAP_MAX_SEQUENCE];
    isize count = 0, i = 0;

    while (i < keys.len) {
        isize start;
        while (i < keys.len && keys.ptr[i] == ' ') i++;
        start = i;
        while (i < keys.len && keys.ptr[i] != ' ') i++;
        if (i == start) break;
        if (count == KEYMAP_MAX_SEQUENCE) return CX_ERR_INVALID_ARG;
        TRY(key_parse((Str){keys.ptr + start, i - start}, &sequence[count]));
        count++;
    }
    return keymap_bind(km, a, sequence, count, command);
}

KeymapStep keymap_step(const Keymap *km, i32 *state, Key key, i32 *out_command) {
    i32 child = find_child(km, *state, key_normalize(key));
    *out_command = KEYMAP_NO_COMMAND;
    if (child == 0) {
        *state = 0;
        return KEYMAP_UNBOUND;
    }
    if (km->items[child].first_child != 0) {
        *state = child;
        return KEYMAP_PENDING;
    }
    *state = 0;
    if (km->items[child].command == KEYMAP_NO_COMMAND) return KEYMAP_UNBOUND; // unbound on purpose
    *out_command = km->items[child].command;
    return KEYMAP_MATCHED;
}

isize keymap_children(const Keymap *km, i32 state, const KeymapNode **out, isize cap) {
    isize count = 0;
    i32 n;
    for (n = km->items[state].first_child; n != 0; n = km->items[n].next_sibling) {
        if (count < cap) out[count] = &km->items[n];
        count++;
    }
    return count;
}
