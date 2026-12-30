#include "editor/palette.h"

#include "core/num.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/keymap.h"

static Status run_chosen(Editor *ed, const PickerItem *item) {
    return command_run(ed, item->data);
}

// More single keys in a keymap than this are not looked at.
#define PALETTE_SINGLE_KEYS_MAX 256

// What a command does and its keys are columns, matched apart: a word typed
// is then as good a match in a command with many keys as in one with few.
Status palette_open(const CommandContext *cc) {
    static const PickerColumn COLUMNS[] = {{"command", true, false}, {"keys", true, false}};
    Editor *ed = cc->ed;
    const Keymap *keymap = &ed->keymaps[ed->mode];
    const KeymapNode *single[PALETTE_SINGLE_KEYS_MAX];
    isize singles = num_min(keymap_children(keymap, 0, single, PALETTE_SINGLE_KEYS_MAX),
                            PALETTE_SINGLE_KEYS_MAX);
    isize i, k;

    TRY(picker_begin(&ed->picker, "Commands", run_chosen));
    picker_set_columns(&ed->picker, COLUMNS, (isize)ARRAY_COUNT(COLUMNS));
    ed->picker.no_place = true;
    for (i = 0; i < command_id_count(ed); i++) {
        CommandInfo c = command_info(ed, i);
        Str name = str_from_cstr(c.name);
        bool left_out = !c.available || str_eq(name, S("no_op")) ||
                        str_eq(name, S("not_implemented"));
        StrBuf keys;
        Str fields[2];

        for (k = 0; k < singles; k++) left_out = left_out || single[k]->command == (i32)i;
        if (left_out) continue;
        strbuf_init(&keys, ed->scratch);
        TRY(keymap_keys_of(keymap, (i32)i, 3, &keys));
        if (keys.len == 0 && ed->panel.shown) {
            TRY(keymap_keys_of(&ed->keymaps[KEYMAP_EXPLORER], (i32)i, 3, &keys));
        }
        if (keys.len == 0 && oil_focused(ed)) {
            TRY(keymap_keys_of(&ed->keymaps[KEYMAP_OIL], (i32)i, 3, &keys));
        }
        for (k = 0; k < KEYMAP_COUNT && keys.len == 0 && !left_out; k++) {
            StrBuf elsewhere;
            strbuf_init(&elsewhere, ed->scratch);
            TRY(keymap_keys_of(&ed->keymaps[k], (i32)i, 1, &elsewhere));
            left_out = elsewhere.len > 0;
        }
        if (left_out) continue;
        fields[0] = str_from_cstr(c.doc);
        fields[1] = strbuf_str(&keys);
        TRY(picker_add_fields(&ed->picker, fields, i));
    }
    return editor_open_picker(ed, "No commands");
}
