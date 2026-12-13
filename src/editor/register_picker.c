#include "editor/register_picker.h"

#include "core/strbuf.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/registers.h"
#include "editor/which_key.h"

// The item's number is the register's name.
static Status select_picked_register(Editor *ed, const PickerItem *item) {
    ed->register_name = (u32)item->data;
    ed->register_fresh = true;
    return CX_OK;
}

Status register_picker_open(const CommandContext *cc) {
    Editor *ed = cc->ed;
    InfoRow rows[REGISTERS_MAX];
    isize count, i;

    TRY(which_key_register_rows(ed, rows, &count));
    TRY(picker_begin(&ed->picker, "Registers", select_picked_register));
    for (i = 0; i < count; i++) {
        StrBuf line;
        strbuf_init(&line, ed->scratch);
        TRY(strbuf_appendf(&line, "%.*s  %.*s", (int)rows[i].key.len, (const char *)rows[i].key.ptr,
                           (int)rows[i].text.len, (const char *)rows[i].text.ptr));
        TRY(picker_add(&ed->picker, strbuf_str(&line), (i64)utf8_decode(rows[i].key, 0).codepoint));
    }
    return editor_open_picker(ed, "No registers hold anything");
}

static Status paste_picked_yank(Editor *ed, const PickerItem *item) {
    return command_paste_history(ed, (isize)item->data);
}

Status yank_picker_open(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Str *values;
    isize count, i;

    TRY(picker_begin(&ed->picker, "Yanks", paste_picked_yank));
    for (i = 0; registers_history_get(&ed->registers, i, &values, &count); i++) {
        Str preview;
        TRY(which_key_value_preview(ed->scratch, values, count, &preview));
        TRY(picker_add(&ed->picker, preview, (i64)i));
    }
    return editor_open_picker(ed, "Nothing has been yanked");
}
