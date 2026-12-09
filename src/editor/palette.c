#include "editor/palette.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/keymap.h"

static Status run_chosen(Editor *ed, const PickerItem *item) {
    return command_at(item->data)->fn(ed);
}

Status palette_open(Editor *ed) {
    static const char *const LEFT_OUT[] = {"prompt_", "picker_", "input_", "no_op", "not_implemented"};
    const Keymap *keymap = &ed->keymaps[ed->mode];
    isize i, k;

    TRY(picker_begin(&ed->picker, "Commands", run_chosen));
    ed->picker.no_place = true;
    for (i = 0; i < command_count(); i++) {
        const Command *c = command_at(i);
        Str name = str_from_cstr(c->name);
        bool left_out = false;
        StrBuf line, keys;

        for (k = 0; k < (isize)ARRAY_COUNT(LEFT_OUT); k++) {
            left_out = left_out || str_starts_with(name, str_from_cstr(LEFT_OUT[k]));
        }
        if (left_out) continue;
        strbuf_init(&keys, ed->scratch);
        TRY(keymap_keys_of(keymap, (i32)i, 3, &keys));
        strbuf_init(&line, ed->scratch);
        if (keys.len > 0) {
            TRY(strbuf_appendf(&line, "%s  [%.*s]  %s", c->name, (int)keys.len,
                               (const char *)keys.ptr, c->doc));
        } else {
            TRY(strbuf_appendf(&line, "%s  %s", c->name, c->doc));
        }
        TRY(picker_add(&ed->picker, strbuf_str(&line), i));
    }
    return editor_open_picker(ed, "No commands");
}
