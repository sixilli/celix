#include "editor/keymap.h"

#include "test.h"

// Feeds keys written in notation, space-separated, and returns what the last
// one did. `*out_command` is the command of the last match.
static KeymapStep feed(const Keymap *km, i32 *state, const char *keys, i32 *out_command) {
    KeymapStep step = KEYMAP_UNBOUND;
    const char *p = keys;
    while (*p) {
        const char *start;
        Key key;
        while (*p == ' ') p++;
        start = p;
        while (*p && *p != ' ') p++;
        if (p == start) break;
        if (key_parse((Str){(const u8 *)start, p - start}, &key) != CX_OK) return KEYMAP_UNBOUND;
        step = keymap_step(km, state, key, out_command);
    }
    return step;
}

void test_keymap(void) {
    Arena a;
    Keymap km;
    i32 state = 0, command = 0;
    const KeymapNode *children[8];
    Key keys[KEYMAP_MAX_SEQUENCE + 1] = {{0, 0}};

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(keymap_init(&km, &a) == CX_OK);

    // An empty keymap binds nothing.
    CHECK(feed(&km, &state, "x", &command) == KEYMAP_UNBOUND && state == 0);

    CHECK(keymap_bind_text(&km, &a, S("x"), 10) == CX_OK);
    CHECK(keymap_bind_text(&km, &a, S("g g"), 20) == CX_OK);
    CHECK(keymap_bind_text(&km, &a, S("g e"), 21) == CX_OK);
    CHECK(keymap_bind_text(&km, &a, S("C-w v"), 30) == CX_OK);
    CHECK(keymap_bind_text(&km, &a, S("space f f"), 40) == CX_OK);

    // Single keys match at once.
    CHECK(feed(&km, &state, "x", &command) == KEYMAP_MATCHED && command == 10 && state == 0);
    // Sequences wait, then match.
    CHECK(feed(&km, &state, "g", &command) == KEYMAP_PENDING && state != 0);
    CHECK(command == KEYMAP_NO_COMMAND);
    CHECK(feed(&km, &state, "g", &command) == KEYMAP_MATCHED && command == 20 && state == 0);
    CHECK(feed(&km, &state, "g e", &command) == KEYMAP_MATCHED && command == 21);
    CHECK(feed(&km, &state, "C-w v", &command) == KEYMAP_MATCHED && command == 30);
    CHECK(feed(&km, &state, "space f", &command) == KEYMAP_PENDING);
    CHECK(feed(&km, &state, "f", &command) == KEYMAP_MATCHED && command == 40);
    // A wrong key part-way abandons the sequence, and the next key starts afresh.
    CHECK(feed(&km, &state, "g z", &command) == KEYMAP_UNBOUND && state == 0);
    CHECK(feed(&km, &state, "x", &command) == KEYMAP_MATCHED && command == 10);
    // Modifiers are part of the key.
    CHECK(feed(&km, &state, "C-x", &command) == KEYMAP_UNBOUND);
    CHECK(feed(&km, &state, "X", &command) == KEYMAP_UNBOUND);

    // Shift + letter and the capital are the same key, however it arrives.
    CHECK(keymap_bind_text(&km, &a, S("S-q"), 50) == CX_OK);
    CHECK(keymap_step(&km, &state, key_new('Q', 0), &command) == KEYMAP_MATCHED && command == 50);
    CHECK(keymap_step(&km, &state, key_new('q', KEY_MOD_SHIFT), &command) == KEYMAP_MATCHED);

    // Which keys can follow.
    CHECK(feed(&km, &state, "g", &command) == KEYMAP_PENDING);
    CHECK(keymap_children(&km, state, children, 8) == 2);
    CHECK((children[0]->key.code == 'g' && children[1]->key.code == 'e') ||
          (children[0]->key.code == 'e' && children[1]->key.code == 'g'));
    state = 0;
    CHECK(keymap_children(&km, 0, children, 0) == 5); // x, g, C-w, space, Q; counts past the cap

    // Rebinding replaces.
    CHECK(keymap_bind_text(&km, &a, S("x"), 11) == CX_OK);
    CHECK(feed(&km, &state, "x", &command) == KEYMAP_MATCHED && command == 11);
    CHECK(keymap_bind_text(&km, &a, S("g g"), 22) == CX_OK);
    CHECK(feed(&km, &state, "g g", &command) == KEYMAP_MATCHED && command == 22);
    CHECK(feed(&km, &state, "g e", &command) == KEYMAP_MATCHED && command == 21); // untouched

    // Binding a key that led to sequences removes them; binding a sequence
    // through a key that ran a command takes the command off that key.
    // Each says what it made unreachable.
    {
        KeymapDisplaced lost;
        keys[0] = key_new('g', 0);
        CHECK(keymap_bind(&km, &a, keys, 1, 60, &lost) == CX_OK);
        CHECK(lost.below == 2 && lost.prefix == 0); // "g g" and "g e"
        CHECK(keymap_bind(&km, &a, keys, 1, 61, &lost) == CX_OK);
        CHECK(lost.below == 0 && lost.prefix == 0); // a plain rebinding
        CHECK(keymap_bind(&km, &a, keys, 1, 60, NULL) == CX_OK);
        keys[0] = key_new('x', 0);
        keys[1] = key_new('y', 0);
        CHECK(keymap_bind(&km, &a, keys, 2, 70, &lost) == CX_OK);
        CHECK(lost.below == 0 && lost.prefix == 1); // "x" ran a command
    }
    CHECK(feed(&km, &state, "g", &command) == KEYMAP_MATCHED && command == 60);
    CHECK(feed(&km, &state, "x", &command) == KEYMAP_PENDING);
    CHECK(feed(&km, &state, "y", &command) == KEYMAP_MATCHED && command == 70);

    // Unbinding.
    CHECK(keymap_bind_text(&km, &a, S("g"), KEYMAP_NO_COMMAND) == CX_OK);
    CHECK(feed(&km, &state, "g", &command) == KEYMAP_UNBOUND && state == 0);
    CHECK(keymap_bind_text(&km, &a, S("x y"), KEYMAP_NO_COMMAND) == CX_OK);
    CHECK(feed(&km, &state, "x", &command) == KEYMAP_PENDING);
    CHECK(feed(&km, &state, "y", &command) == KEYMAP_UNBOUND);

    // Malformed bindings are refused and change nothing.
    CHECK(keymap_bind_text(&km, &a, S(""), 1) == CX_ERR_INVALID_ARG);
    CHECK(keymap_bind_text(&km, &a, S("   "), 1) == CX_ERR_INVALID_ARG);
    CHECK(keymap_bind_text(&km, &a, S("g nosuchkey"), 1) == CX_ERR_INVALID_ARG);
    CHECK(keymap_bind_text(&km, &a, S("a b c d e f g h i"), 1) == CX_ERR_INVALID_ARG);
    CHECK(keymap_bind(&km, &a, keys, 0, 1, NULL) == CX_ERR_INVALID_ARG);
    CHECK(keymap_bind(&km, &a, keys, KEYMAP_MAX_SEQUENCE + 1, 1, NULL) == CX_ERR_INVALID_ARG);
    CHECK(feed(&km, &state, "C-w v", &command) == KEYMAP_MATCHED && command == 30);

    // A description goes on keys that run a command, a name on keys that
    // lead further, and neither outlasts what the keys were bound to.
    keys[0] = key_new('w', KEY_MOD_CTRL);
    keys[1] = key_new('v', 0);
    CHECK(keymap_set_description(&km, &a, keys, 2, S("Split")) == CX_OK);
    CHECK(keymap_set_description(&km, &a, keys, 1, S("Split")) == CX_ERR_NOT_FOUND);
    CHECK(keymap_set_name(&km, &a, keys, 2, S("Windows")) == CX_ERR_NOT_FOUND);
    CHECK(keymap_set_name(&km, &a, keys, 1, S("Windows")) == CX_OK);
    CHECK(feed(&km, &state, "C-w", &command) == KEYMAP_PENDING);
    CHECK(str_eq(km.items[state].name, S("Windows")));
    CHECK(keymap_children(&km, state, children, 8) == 1 && str_eq(children[0]->name, S("Split")));
    state = 0;
    CHECK(keymap_bind(&km, &a, keys, 2, 31, NULL) == CX_OK);
    CHECK(feed(&km, &state, "C-w", &command) == KEYMAP_PENDING);
    CHECK(keymap_children(&km, state, children, 8) == 1 && children[0]->name.len == 0);
    state = 0;
    CHECK(keymap_bind(&km, &a, keys, 1, 32, NULL) == CX_OK);
    CHECK(keymap_set_description(&km, &a, keys, 1, S("All of it")) == CX_OK);
    CHECK(keymap_bind(&km, &a, keys, 2, 31, NULL) == CX_OK);
    CHECK(feed(&km, &state, "C-w", &command) == KEYMAP_PENDING && km.items[state].name.len == 0);

    arena_destroy(&a);
}
