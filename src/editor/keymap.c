#include "editor/keymap.h"

#include "core/array.h"
#include "core/str.h"

Status keymap_init(Keymap *km, Arena *a) {
    KeymapNode root = {{0, 0}, KEYMAP_NO_COMMAND, 0, 0, {0}};
    *km = (Keymap){0};
    return ARRAY_PUSH(a, km, &root);
}

// The child of `parent` for `key`, or 0.
static i32 find_child(const Keymap *km, i32 parent, Key key) {
    i32 n = km->items[parent].first_child;
    while (n != 0 && !key_eq(km->items[n].key, key)) n = km->items[n].next_sibling;
    return n;
}

// How many nodes at and below the siblings starting at `first` run a command.
static isize count_bound(const Keymap *km, i32 first) {
    isize bound = 0;
    i32 n;
    for (n = first; n != 0; n = km->items[n].next_sibling) {
        if (km->items[n].command != KEYMAP_NO_COMMAND) bound++;
        bound += count_bound(km, km->items[n].first_child);
    }
    return bound;
}

Status keymap_bind(Keymap *km, Arena *a, const Key *keys, isize count, i32 command,
                   KeymapDisplaced *out) {
    KeymapDisplaced lost = {0, 0};
    i32 node = 0;
    isize i;
    if (out) *out = lost;
    if (count < 1 || count > KEYMAP_MAX_SEQUENCE) return CX_ERR_INVALID_ARG;

    for (i = 0; i < count; i++) {
        Key key = key_normalize(keys[i]);
        i32 child = find_child(km, node, key);
        if (child == 0) {
            KeymapNode fresh = {key, KEYMAP_NO_COMMAND, 0, km->items[node].first_child, {0}};
            TRY(ARRAY_PUSH(a, km, &fresh));
            child = (i32)(km->len - 1);
            km->items[node].first_child = child;
        }
        if (i + 1 < count && km->items[child].command != KEYMAP_NO_COMMAND) {
            lost.prefix = i + 1;
            km->items[child].command = KEYMAP_NO_COMMAND;
            km->items[child].name = (Str){0};
        }
        node = child;
    }
    lost.below = count_bound(km, km->items[node].first_child);
    km->items[node].command = command;
    km->items[node].name = (Str){0};
    // A key that runs a command leads nowhere further. The nodes cut loose
    // stay in the arena, unreachable.
    km->items[node].first_child = 0;
    if (out) *out = lost;
    return CX_OK;
}

Status keymap_bind_text(Keymap *km, Arena *a, Str keys, i32 command) {
    Key sequence[KEYMAP_MAX_SEQUENCE];
    isize count;
    Str bad;
    Status st = key_parse_sequence(keys, 0, sequence, KEYMAP_MAX_SEQUENCE, &count, &bad);

    if (st == CX_ERR_OVERFLOW) return CX_ERR_INVALID_ARG;
    TRY(st);
    return keymap_bind(km, a, sequence, count, command, NULL);
}

// Sets the name of the node the sequence leads to, which must lead further
// if `group` and run a command if not: keymap_set_name and
// keymap_set_description.
static Status set_label(Keymap *km, Arena *a, const Key *keys, isize count, Str text, bool group) {
    i32 node = 0;
    isize i;
    if (count < 1 || count > KEYMAP_MAX_SEQUENCE) return CX_ERR_INVALID_ARG;
    for (i = 0; i < count; i++) {
        node = find_child(km, node, key_normalize(keys[i]));
        if (node == 0) return CX_ERR_NOT_FOUND;
    }
    if (group ? km->items[node].first_child == 0 : km->items[node].command == KEYMAP_NO_COMMAND) {
        return CX_ERR_NOT_FOUND;
    }
    return str_copy(a, text, &km->items[node].name);
}

Status keymap_set_name(Keymap *km, Arena *a, const Key *keys, isize count, Str name) {
    return set_label(km, a, keys, count, name, true);
}

Status keymap_set_description(Keymap *km, Arena *a, const Key *keys, isize count, Str text) {
    return set_label(km, a, keys, count, text, false);
}

Status keymap_set_name_text(Keymap *km, Arena *a, Str keys, Str name) {
    Key sequence[KEYMAP_MAX_SEQUENCE];
    isize count;
    Str bad;
    Status st = key_parse_sequence(keys, 0, sequence, KEYMAP_MAX_SEQUENCE, &count, &bad);

    if (st == CX_ERR_OVERFLOW) return CX_ERR_INVALID_ARG;
    TRY(st);
    return keymap_set_name(km, a, sequence, count, name);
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

Status keymap_keys_of(const Keymap *km, i32 command, isize max, StrBuf *out) {
    Key path[KEYMAP_MAX_SEQUENCE];
    i32 at[KEYMAP_MAX_SEQUENCE]; // the node being looked at, at each depth
    isize depth = 0, found = 0;

    at[0] = km->items[0].first_child;
    while (depth >= 0 && found < max) {
        i32 n = at[depth];
        const KeymapNode *node = &km->items[n];
        if (n == 0) {
            depth--;
            if (depth >= 0) at[depth] = km->items[at[depth]].next_sibling;
            continue;
        }
        path[depth] = node->key;
        if (node->command == command) {
            if (found++ > 0) TRY(strbuf_append(out, S(", ")));
            TRY(key_format_sequence(path, depth + 1, out));
            at[depth] = node->next_sibling;
        } else if (node->first_child != 0 && depth + 1 < KEYMAP_MAX_SEQUENCE) {
            at[++depth] = node->first_child;
        } else {
            at[depth] = node->next_sibling;
        }
    }
    return CX_OK;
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
