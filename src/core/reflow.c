#include "core/reflow.h"

#include "core/grapheme.h"
#include "core/strbuf.h"

static bool is_blank_byte(u8 c) {
    return c == ' ' || c == '\t';
}

Status reflow_text(Arena *a, Str text, isize width, TextColumns cols, Str eol, Str *out) {
    StrBuf buf;
    Str indent = {0};
    isize at = 0, column = 0, indent_columns = 0;
    i32 tab_width = cols.tab_width;
    bool first = true, in_paragraph = false, has_word = false;

    ASSERT(width >= 1 && tab_width >= 1);
    *out = (Str){0};
    strbuf_init(&buf, a);
    while (at <= text.len) {
        isize end = at;
        isize body, start;
        while (end < text.len && text.ptr[end] != '\n') end++;
        body = end > at && text.ptr[end - 1] == '\r' ? end - 1 : end;
        for (start = at; start < body && is_blank_byte(text.ptr[start]); start++) {}
        if (start == body) {
            in_paragraph = false;
            if (!first) TRY(strbuf_append(&buf, eol));
            TRY(strbuf_append(&buf, (Str){text.ptr + at, start - at}));
        } else {
            isize pos = start;
            if (!in_paragraph) {
                indent = (Str){text.ptr + at, start - at};
                indent_columns = 0;
                for (isize i = 0; i < indent.len; i++) {
                    indent_columns = indent.ptr[i] == '\t'
                                         ? indent_columns + tab_width - indent_columns % tab_width
                                         : indent_columns + 1;
                }
                column = indent_columns;
                in_paragraph = true;
                has_word = false;
                if (!first) TRY(strbuf_append(&buf, eol));
                TRY(strbuf_append(&buf, indent));
            }
            while (pos < body) {
                isize word_end = pos, word_width;
                while (word_end < body && !is_blank_byte(text.ptr[word_end])) word_end++;
                if (word_end > pos) {
                    Str word = {text.ptr + pos, word_end - pos};
                    word_width = grapheme_str_width(word, cols.ambiguous_wide);
                    if (has_word && column + 1 + word_width > width) {
                        TRY(strbuf_append(&buf, eol));
                        TRY(strbuf_append(&buf, indent));
                        column = indent_columns;
                        has_word = false;
                    }
                    if (has_word) {
                        TRY(strbuf_append_byte(&buf, ' '));
                        column++;
                    }
                    TRY(strbuf_append(&buf, word));
                    column += word_width;
                    has_word = true;
                    pos = word_end;
                } else {
                    pos++;
                }
            }
        }
        first = false;
        at = end + 1;
    }
    *out = strbuf_str(&buf);
    return CX_OK;
}
