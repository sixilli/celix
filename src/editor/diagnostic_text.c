#include "editor/diagnostic_text.h"

#include "core/strbuf.h"
#include "core/text.h"

// Room for a document's merged list: its hints, one message to a line and
// the titles of its lenses.
#define DIAGNOSTIC_TEXT_RESERVE MB(64)

Status diagnostic_text_create(DiagnosticText **out) {
    Arena arena;
    DiagnosticText *c;
    *out = NULL;
    TRY(arena_init(&arena, DIAGNOSTIC_TEXT_RESERVE));
    c = ARENA_NEW(&arena, DiagnosticText);
    if (!c) {
        arena_destroy(&arena);
        return CX_ERR_OOM;
    }
    c->arena = arena;
    c->floor = arena.used;
    *out = c;
    return CX_OK;
}

void diagnostic_text_destroy(DiagnosticText **c) {
    Arena arena;
    if (!*c) return;
    arena = (*c)->arena;
    arena_destroy(&arena);
    *c = NULL;
}

VirtualTexts diagnostic_text_merge(DiagnosticText *c, Rope text, u64 changes,
                                   const Diagnostics *diagnostics, const InlayHints *hints,
                                   const CodeLenses *lenses, i32 shown) {
    VirtualTexts plain = {hints->items, hints->count};
    isize said = shown == 0 ? 0 : diagnostics->count;
    isize i = 0, h = 0, l = 0, kept = 0;
    Status st = CX_OK;

    if (said == 0 && lenses->count == 0) return plain;
    if (c->made && c->changes == changes && c->diagnostics == diagnostics->generation &&
        c->hints == hints->generation && c->lenses == lenses->generation && c->shown == shown) {
        return c->items ? (VirtualTexts){c->items, c->count} : plain;
    }
    c->made = true;
    c->changes = changes;
    c->diagnostics = diagnostics->generation;
    c->hints = hints->generation;
    c->lenses = lenses->generation;
    c->shown = shown;
    c->items = NULL;
    c->count = 0;
    arena_rewind((ArenaMark){&c->arena, c->floor});
    c->items = ARENA_ARRAY(&c->arena, VirtualText, hints->count + said + lenses->count);
    if (!c->items) return plain;
    while ((i < said || l < lenses->count) && st == CX_OK) {
        isize diagnostic_end = i < said ? text_line_end(text, diagnostics->items[i].from)
                                        : text.len + 1;
        isize lens_end = l < lenses->count ? text_line_end(text, lenses->items[l].pos)
                                           : text.len + 1;
        isize line_end = diagnostic_end < lens_end ? diagnostic_end : lens_end;
        StrBuf out;
        i32 columns = 0, width = 0;
        while (h < hints->count && hints->items[h].pos <= line_end) {
            c->items[kept++] = hints->items[h++];
        }
        if (diagnostic_end == line_end) {
            const Diagnostic *worst = &diagnostics->items[i];
            Str message;
            for (; i < said && diagnostics->items[i].from <= line_end; i++) {
                if (diagnostics->items[i].severity < worst->severity) worst = &diagnostics->items[i];
            }
            message = worst->message;
            message.len = 0;
            while (message.len < worst->message.len && message.ptr[message.len] != '\n' &&
                   message.ptr[message.len] != '\r') {
                message.len++;
            }
            strbuf_init(&out, &c->arena);
            if ((i32)worst->severity < shown) {
                st = virtual_text_append_label(&out, message, DIAGNOSTIC_TEXT_COLUMNS_MAX, true,
                                               &columns);
            }
            if (st == CX_OK && columns > 0) {
                c->items[kept++] = (VirtualText){line_end, 0, (u8)worst->severity, strbuf_str(&out)};
            }
        }
        if (lens_end != line_end) continue;
        strbuf_init(&out, &c->arena);
        columns = 0;
        for (; l < lenses->count && lenses->items[l].pos <= line_end && st == CX_OK; l++) {
            width = 0;
            if (lenses->items[l].title.len == 0) continue;
            if (columns > 0) st = strbuf_append(&out, S(" | "));
            if (st == CX_OK) {
                st = virtual_text_append_label(&out, lenses->items[l].title,
                                               DIAGNOSTIC_TEXT_COLUMNS_MAX, true, &width);
            }
            columns += width;
        }
        if (st == CX_OK && columns > 0) {
            c->items[kept++] = (VirtualText){line_end, 0, DIAGNOSTIC_TEXT_LENS, strbuf_str(&out)};
        }
    }
    if (st != CX_OK) {
        c->items = NULL;
        return plain;
    }
    while (h < hints->count) c->items[kept++] = hints->items[h++];
    c->count = kept;
    return (VirtualTexts){c->items, c->count};
}
