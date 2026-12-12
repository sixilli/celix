#include "core/markdown.h"

#include "core/strbuf.h"

Status markdown_append_cell(StrBuf *out, Str text) {
    isize i;
    for (i = 0; i < text.len; i++) {
        if (text.ptr[i] == '|') TRY(strbuf_append_byte(out, '\\'));
        TRY(strbuf_append_byte(out, text.ptr[i]));
    }
    return CX_OK;
}

Status markdown_to_text(Arena *a, Str text, Str *out) {
    StrBuf buf;
    bool copying = false;
    isize at = 0;

    *out = (Str){0};
    while (at < text.len) {
        isize end = at, lead = at, run;
        u8 mark;
        while (end < text.len && text.ptr[end] != '\n') end++;
        if (end < text.len) end++;
        while (lead < end && lead - at < 3 && text.ptr[lead] == ' ') lead++;
        mark = text.ptr[lead < end ? lead : at];
        for (run = lead; run < end && text.ptr[run] == mark; run++) {}
        if ((mark == '`' || mark == '~') && run - lead >= 3) {
            // A fence: the text before it is copied, and from here on only
            // what is kept.
            if (!copying) {
                strbuf_init(&buf, a);
                TRY(strbuf_append(&buf, (Str){text.ptr, at}));
                copying = true;
            }
        } else if (copying) {
            TRY(strbuf_append(&buf, (Str){text.ptr + at, end - at}));
        }
        at = end;
    }
    *out = copying ? strbuf_str(&buf) : text;
    return CX_OK;
}
