#include "editor/mark_picker.h"

#include "core/strbuf.h"
#include "core/text.h"
#include "editor/command.h"
#include "editor/editor.h"

// How much of a line is shown.
#define MARK_TEXT_MAX 200

static Status set_mark_key(const CommandContext *cc, Key key) {
    u32 name = command_key_char(key);
    const Selection *sel = &cc->doc->selection;
    if (name == 0) return CX_OK; // cancelled
    if (!marks_name_ok(name)) {
        editor_message(cc->ed, true, "A mark is named by one printable ASCII character");
        return CX_OK;
    }
    marks_set(&cc->ed->marks, name, cc->doc, cc->buffer->id, sel->items[sel->primary]);
    editor_message(cc->ed, false, "Mark %c set", (int)name);
    return CX_OK;
}

// Goes to mark `name`, as a jump. A mark whose buffer has closed has been
// forgotten with it, so a mark that is set always has its buffer.
static Status go_to_mark(Editor *ed, u32 name) {
    Range where;
    i32 id;
    Buffer *target;
    if (!marks_get(&ed->marks, name, &id, &where)) {
        editor_message(ed, true, "Mark %c is not set", (int)name);
        return CX_OK;
    }
    target = editor_buffer_by_id(ed, id);
    ASSERT(target != NULL);
    TRY(editor_record_jump(ed));
    TRY(editor_show_buffer(ed, target));
    return editor_select(ed, &where, 1, 0);
}

static Status go_to_mark_key(const CommandContext *cc, Key key) {
    u32 name = command_key_char(key);
    if (name == 0) return CX_OK; // cancelled
    return go_to_mark(cc->ed, name);
}

static Status go_to_picked_mark(Editor *ed, const PickerItem *item) {
    return go_to_mark(ed, (u32)item->data);
}

Status mark_picker_set(const CommandContext *cc) {
    cc->ed->next_key = set_mark_key;
    return CX_OK;
}

Status mark_picker_go(const CommandContext *cc) {
    cc->ed->next_key = go_to_mark_key;
    return CX_OK;
}

Status mark_picker_open(const CommandContext *cc) {
    Editor *ed = cc->ed;
    u32 name;
    isize k;

    TRY(picker_begin(&ed->picker, "Marks", go_to_picked_mark));
    for (name = MARKS_NAME_FIRST; name <= MARKS_NAME_LAST; name++) {
        const Buffer *b;
        Range where;
        Rope text;
        Str shown, file;
        u8 buf[MARK_TEXT_MAX];
        isize pos, row, from, end;
        StrBuf line;
        i32 id;

        if (!marks_get(&ed->marks, name, &id, &where)) continue;
        b = editor_buffer_by_id(ed, id);
        text = b->doc.text;
        pos = range_from(where) < text.len ? range_from(where) : text.len;
        row = rope_byte_to_line(text, pos);
        end = text_line_end(text, pos);
        from = text_indent_end(text, pos);
        shown = text_slice(text, from < end ? from : end, end, buf, MARK_TEXT_MAX);
        file = editor_display_path(ed, editor_buffer_name(b));
        strbuf_init(&line, ed->scratch);
        TRY(strbuf_appendf(&line, "%c  %.*s:%d  ", (int)name, (int)file.len,
                           (const char *)file.ptr, (int)row + 1));
        for (k = 0; k < shown.len; k++) {
            TRY(strbuf_append_byte(&line, shown.ptr[k] < ' ' ? (u8)' ' : shown.ptr[k]));
        }
        TRY(picker_add(&ed->picker, strbuf_str(&line), (i64)name));
    }
    return editor_open_picker(ed, "No marks set");
}
