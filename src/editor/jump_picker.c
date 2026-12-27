#include "editor/jump_picker.h"

#include "core/strbuf.h"
#include "core/text.h"
#include "editor/command.h"
#include "editor/cursor.h"
#include "editor/editor.h"

// How much of a line is shown.
#define JUMP_TEXT_MAX 200

// The item's number holds the buffer's id above, and the byte offset below,
// clamped to what 32 bits hold. The place is held, not the jump's index,
// because the list may change before a reopened picker is used.
static Status go_to_jump(Editor *ed, const PickerItem *item) {
    i32 id = (i32)((u64)item->data >> 32);
    isize pos = (isize)((u64)item->data & UINT32_MAX);
    Buffer *target = editor_buffer_by_id(ed, id);
    Range where;

    if (!target) {
        editor_message(ed, true, "That buffer has been closed");
        return CX_OK;
    }
    TRY(editor_record_jump(ed));
    TRY(editor_show_buffer(ed, target));
    if (pos > ed->doc->text.len) pos = ed->doc->text.len;
    where = cursor_widen(ed->doc->text, range_point(text_cluster_start(ed->doc->text, pos)));
    return editor_select(ed, &where, 1, 0);
}

// The buffer of a jump and the line of its place; nowhere if it has closed.
static Status place_of_jump(Editor *ed, const PickerItem *item, PickerPlace *out) {
    const Buffer *b = editor_buffer_by_id(ed, (i32)((u64)item->data >> 32));
    isize pos = (isize)((u64)item->data & UINT32_MAX);
    *out = (PickerPlace){0, {0}, -1, 0};
    if (!b) return CX_OK;
    out->buffer_id = b->id;
    out->line = rope_byte_to_line(b->doc.text, pos < b->doc.text.len ? pos : b->doc.text.len);
    return CX_OK;
}

Status jump_picker_open(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Jumps *jumps = &cc->window->jumps;
    isize i, k;

    TRY(picker_begin(&ed->picker, "Jumps", go_to_jump));
    ed->picker.place = place_of_jump;
    for (i = jumps->len - 1; i >= 0; i--) {
        const Jump *jump = &jumps->items[i];
        const Buffer *b = editor_buffer_by_id(ed, jump->buffer_id);
        Rope text;
        Str name, shown;
        u8 buf[JUMP_TEXT_MAX];
        isize pos, row, from, end;
        StrBuf line;

        text = b->doc.text;
        pos = range_from(jump_range(jump, jump->primary));
        if (pos > text.len) pos = text.len;
        row = rope_byte_to_line(text, pos);
        end = text_line_end(text, pos);
        from = text_indent_end(text, pos);
        shown = text_slice(text, from < end ? from : end, end, buf, JUMP_TEXT_MAX);
        name = editor_display_path(ed, editor_buffer_name(b));
        strbuf_init(&line, ed->scratch);
        TRY(strbuf_appendf(&line, "%.*s:%d  ", (int)name.len, (const char *)name.ptr, (int)row + 1));
        for (k = 0; k < shown.len; k++) {
            TRY(strbuf_append_byte(&line, shown.ptr[k] < ' ' ? (u8)' ' : shown.ptr[k]));
        }
        if (pos > (isize)UINT32_MAX) pos = (isize)UINT32_MAX;
        TRY(picker_add(&ed->picker, strbuf_str(&line), (i64)(((u64)b->id << 32) | (u64)pos)));
    }
    return editor_open_picker(ed, "No jumps recorded");
}
