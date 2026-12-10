#include "lsp/position.h"

#include "core/text.h"

// How many units a code point takes in the encoding.
static isize units_of(Utf8Decoded d, LspEncoding encoding) {
    if (encoding == LSP_ENCODING_UTF8) return d.len;
    return d.valid && d.codepoint >= 0x10000 ? 2 : 1;
}

LspPosition lsp_position_at(Rope r, isize pos, LspEncoding encoding) {
    LspPosition p;
    isize at;
    p.line = rope_byte_to_line(r, pos);
    at = rope_line_to_byte(r, p.line);
    if (encoding == LSP_ENCODING_UTF8) {
        p.character = pos - at;
        return p;
    }
    p.character = 0;
    while (at < pos) {
        Utf8Decoded d = text_codepoint_at(r, at);
        p.character += units_of(d, encoding);
        at += d.len;
    }
    return p;
}

isize lsp_units_to_bytes(Str s, isize units, LspEncoding encoding) {
    isize at = 0, counted = 0;
    while (at < s.len && counted < units) {
        Utf8Decoded d = utf8_decode(s, at);
        isize width = units_of(d, encoding);
        if (counted + width > units) break;
        counted += width;
        at += d.len;
    }
    return at;
}

isize lsp_position_offset(Rope r, LspPosition position, LspEncoding encoding) {
    isize at, end, units = 0;
    if (position.line < 0) return 0;
    if (position.line > r.newlines) return r.len;
    at = rope_line_to_byte(r, position.line);
    end = text_line_end(r, at);
    while (at < end && units < position.character) {
        Utf8Decoded d = text_codepoint_at(r, at);
        isize width = units_of(d, encoding);
        // A distance that lands inside this character means its start.
        if (units + width > position.character) break;
        units += width;
        at += d.len;
    }
    return at;
}
