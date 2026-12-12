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
    LspPositionWalk w = lsp_position_walk(r, encoding);
    return lsp_position_walk_to(&w, position);
}

isize lsp_position_walk_to(LspPositionWalk *w, LspPosition position) {
    if (position.line < 0) return 0;
    if (position.line > w->r.newlines) return w->r.len;
    if (position.line != w->line) {
        w->line = position.line;
        w->line_start = rope_line_to_byte(w->r, position.line);
        w->line_end = text_line_end(w->r, w->line_start);
        w->at = w->line_start;
        w->units = 0;
    } else if (position.character < w->units) {
        w->at = w->line_start;
        w->units = 0;
    }
    while (w->at < w->line_end && w->units < position.character) {
        isize i = w->at - w->chunk_start;
        Utf8Decoded d;
        isize width;
        if (i < 0 || i >= w->chunk.len) {
            w->chunk = rope_chunk_at(w->r, w->at, &w->chunk_start);
            i = w->at - w->chunk_start;
        }
        if (w->chunk.ptr[i] < 0x80) {
            w->at++;
            w->units++;
            continue;
        }
        d = text_codepoint_at(w->r, w->at);
        width = units_of(d, w->encoding);
        // A distance that lands inside this character means its start.
        if (w->units + width > position.character) break;
        w->units += width;
        w->at += d.len;
    }
    return w->at;
}
