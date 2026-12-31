#include "editor/popup.h"

#include "core/array.h"
#include "core/grapheme.h"
#include "core/num.h"
#include "core/strbuf.h"
#include "core/str.h"
#include "core/text.h"
#include "core/wrap.h"
#include "editor/command.h"
#include "editor/editor.h"

// A space between the frame's left side and the text. On the right, the
// column a line's end takes in core/wrap leaves the same.
#define PAD 1

// One row of the wrapped text: the bytes drawn in it.
typedef struct PopupRow {
    isize from;
    isize to;
} PopupRow;

static void hide(Popup *p) {
    if (!p->shown) return;
    rope_release(&p->text);
    if (p->arena.base) arena_destroy(&p->arena);
    *p = (Popup){0};
}

// Shows `text` in `p`, one of the editor's popups, in place of what it showed.
static Status show(Editor *ed, Popup *p, Str text) {
    ArenaMark mark = arena_mark(ed->scratch);
    Rope rope = {0};
    Status st;
    ASSERT(text.len > 0);
    st = text_convert_line_breaks(ed->scratch, text, TEXT_LINE_ENDING_LF, &text);
    if (st == CX_OK) st = rope_from_str(&ed->ropes, text, &rope);
    arena_rewind(mark);
    TRY(st);
    hide(p);
    p->shown = true;
    p->text = rope;
    p->doc = ed->doc;
    p->at = selection_primary(&ed->doc->selection).head;
    return CX_OK;
}

void popup_settle(Editor *ed) {
    Popup *popups[] = {&ed->popup, &ed->signature};
    usize i;
    for (i = 0; i < ARRAY_COUNT(popups); i++) {
        if (!popups[i]->shown) continue;
        popups[i]->doc = ed->doc;
        popups[i]->at = selection_primary(&ed->doc->selection).head;
    }
}

Status popup_show(Editor *ed, Str text) {
    return show(ed, &ed->popup, text);
}

Status popup_show_styled(Editor *ed, Str text, const MarkdownSpan *spans, isize span_count) {
    ASSERT(span_count >= 0);
    TRY(show(ed, &ed->popup, text));
    if (span_count > 0) {
        usize bytes = (usize)span_count * sizeof(MarkdownSpan);
        usize reserve = bytes * 2 > KB(16) ? bytes * 2 : KB(16);
        MarkdownSpan *copy;
        Status st = arena_init(&ed->popup.arena, reserve);
        if (st != CX_OK) {
            hide(&ed->popup);
            return st;
        }
        copy = ARENA_ARRAY(&ed->popup.arena, MarkdownSpan, span_count);
        if (!copy) {
            hide(&ed->popup);
            return CX_ERR_OOM;
        }
        memcpy(copy, spans, bytes);
        ed->popup.spans = copy;
        ed->popup.span_count = span_count;
    }
    return CX_OK;
}

Status popup_show_markdown(Editor *ed, Str markdown) {
    ArenaMark mark = arena_mark(ed->scratch);
    MarkdownDoc doc = {0};
    Status st = markdown_parse(ed->scratch, markdown, &doc);
    if (st == CX_OK && doc.text.len > 0) {
        st = popup_show_styled(ed, doc.text, doc.spans, doc.span_count);
    }
    arena_rewind(mark);
    return st;
}

Status popup_show_centred(Editor *ed, Str text) {
    TRY(show(ed, &ed->popup, text));
    ed->popup.centred = true;
    return CX_OK;
}

Status popup_ask_choices(Editor *ed, Str question, const PopupAnswer *answers, i32 count,
                         i32 cancel) {
    PopupDialog *d = &ed->dialog;
    i32 i;
    ASSERT(count >= 1 && count <= POPUP_ANSWERS_MAX + 1);
    ASSERT(cancel >= 0 && cancel < count);
    for (i = 0; i < count; i++) {
        if (answers[i].label.len >= POPUP_LABEL_MAX || answers[i].line.len >= POPUP_LINE_MAX) {
            return CX_ERR_OVERFLOW;
        }
    }
    TRY(show(ed, &d->box, question));
    d->box.centred = true;
    for (i = 0; i < count; i++) {
        PopupChoice *c = &d->choices[i];
        ASSERT(answers[i].label.len > 0 && (i == cancel || answers[i].line.len > 0));
        memcpy(c->label, answers[i].label.ptr, (usize)answers[i].label.len);
        c->label[answers[i].label.len] = 0;
        if (answers[i].line.len > 0) {
            memcpy(c->line, answers[i].line.ptr, (usize)answers[i].line.len);
        }
        c->line[answers[i].line.len] = 0;
    }
    d->count = count;
    d->chosen = 0;
    d->cancel = cancel;
    return CX_OK;
}

Status popup_ask(Editor *ed, Str question, const PopupAnswer *answers, i32 count) {
    PopupAnswer all[POPUP_ANSWERS_MAX + 1];
    i32 i;
    ASSERT(count >= 1 && count <= POPUP_ANSWERS_MAX);
    for (i = 0; i < count; i++) all[i] = answers[i];
    all[count] = (PopupAnswer){S("Cancel"), (Str){0}};
    return popup_ask_choices(ed, question, all, count + 1, count);
}

Status popup_show_signature(Editor *ed, Str text, isize mark_from, isize mark_to, isize anchor) {
    Popup *p = &ed->signature;
    TRY(show(ed, p, text));
    p->mark_from = mark_from;
    p->mark_to = mark_to;
    p->anchor = anchor;
    p->window = ed->window->id;
    p->buffer = ed->buffer->id;
    return CX_OK;
}

void popup_hide(Editor *ed) {
    hide(&ed->popup);
}

void popup_hide_signature(Editor *ed) {
    hide(&ed->signature);
}

void popup_hide_dialog(Editor *ed) {
    hide(&ed->dialog.box);
    ed->dialog.count = 0;
}

// The space between two buttons of the dialog; each also has a space either
// side of its label.
#define BUTTON_GAP 2

// The columns the dialog's row of buttons takes.
static i32 buttons_width(const PopupDialog *d, bool ambiguous_wide) {
    i32 i, width = BUTTON_GAP * (d->count - 1);
    for (i = 0; i < d->count; i++) {
        width += (i32)grapheme_str_width(str_from_cstr(d->choices[i].label), ambiguous_wide) + 2;
    }
    return width;
}

// Looks up a source-text style by name (with optional fallback), clearing its
// background so laying it over the popup keeps the popup box uniform.
static Style span_theme_style(const Theme *theme, Str primary, Str fallback) {
    Style s = {0};
    if (!theme_style(theme, primary, &s) &&
        (fallback.len == 0 || !theme_style(theme, fallback, &s))) {
        return (Style){0};
    }
    s.bg = COLOR_DEFAULT;
    return s;
}

// Draws `p`, one of the editor's popups, as popup_render and
// popup_render_dialog say.
static Status render(Editor *ed, Grid *g, ViewCursor at, Popup *p) {
    Rope r = p->text;
    const Theme *theme = &ed->theme;
    const Menu *menu = &ed->menu;
    const PopupDialog *dialog = p == &ed->dialog.box ? &ed->dialog : NULL;
    i32 top = editor_view_top(ed), bottom = top + editor_view_height(ed);
    bool signature = p == &ed->signature, centred = p->centred;
    // The text popup beside a menu drawn in insert mode, on the side with more
    // room; the signature above the menu where the menu is above the line.
    bool beside = !signature && !centred && ed->mode == MODE_INSERT && menu->width > 0;
    i32 ceiling = signature && menu->width > 0 && menu->y < at.y ? menu->y : at.y;
    i32 right = ed->width - menu->x - menu->width;
    i32 room =
        (i32)num_min(beside ? num_max(right, menu->x) : ed->width, POPUP_WIDTH_MAX) - 2 - PAD;
    // Under the text of a dialog: a blank row, and its buttons.
    i32 extra = dialog ? 2 : 0;
    i32 width, box_width, wanted, below, above, height, x, y;
    TextColumns cols = {POPUP_TAB_WIDTH, ed->ambiguous_wide};
    ARRAY_OF(PopupRow) rows = {0};
    isize widest = 0, line, k;
    ArenaMark mark;
    Status st = CX_OK;

    p->rows_shown = 0;
    if (p->shown && !centred &&
        (p->doc != ed->doc || p->at != selection_primary(&ed->doc->selection).head)) {
        hide(p);
    }
    if (!p->shown || room < 1) return CX_OK;
    if (centred ? !dialog && ed->mode != MODE_NORMAL && ed->mode != MODE_SELECT
                : !beside && (!at.visible ||
                              (signature ? ed->mode != MODE_INSERT
                                         : ed->mode != MODE_NORMAL && ed->mode != MODE_SELECT))) {
        return CX_OK;
    }
    // As wide as the longest line and the column its end takes, and as the
    // buttons, if there is room for that.
    for (line = 0; line < rope_line_count(r); line++) {
        isize end = text_line_end(r, rope_line_to_byte(r, line));
        widest = num_max(widest, text_column_at(r, end, cols) + 1);
    }
    if (dialog) widest = num_max(widest, buttons_width(dialog, ed->ambiguous_wide) - PAD);
    width = (i32)num_min(widest, room);
    mark = arena_mark(ed->scratch);
    for (line = 0; st == CX_OK && line < rope_line_count(r); line++) {
        isize from = rope_line_to_byte(r, line), end = text_line_end(r, from), next;
        bool more;
        do {
            PopupRow row;
            more = wrap_row(r, from, end, width, cols, NULL, &next);
            row = (PopupRow){from, next};
            st = ARRAY_PUSH(ed->scratch, &rows, &row);
            from = next;
        } while (more && st == CX_OK);
    }
    if (st != CX_OK) goto done;
    ASSERT(rows.items);

    wanted = (i32)num_min(rows.len, POPUP_ROWS_MAX) + 2 + extra;
    below = bottom - at.y - 1;
    above = ceiling - top;
    box_width = width + 2 + PAD;
    if (centred) {
        height = (i32)num_min(wanted, bottom - top);
        y = top + (bottom - top - height) / 2;
        x = (ed->width - box_width) / 2;
    } else if (beside) {
        height = (i32)num_min(wanted, bottom - menu->y);
        y = menu->y;
        x = right >= menu->x ? menu->x + menu->width : menu->x - box_width;
    } else if (!signature && (below >= wanted || below >= above)) {
        height = (i32)num_min(wanted, below);
        y = at.y + 1;
        x = (i32)num_min(at.x, ed->width - box_width);
    } else {
        height = (i32)num_min(wanted, above);
        y = ceiling - height;
        x = (i32)num_min(at.x, ed->width - box_width);
    }
    // A dialog short of rows keeps its buttons, then the frame, before its text.
    if (dialog && height - 2 - extra < 1) extra = 1;
    if (height < 3) goto done;
    p->rows_shown = height - 2 - extra;
    p->rows_total = rows.len;
    p->scroll = num_max(0, num_min(p->scroll, rows.len - p->rows_shown));

    grid_fill(g, x, y, box_width, height, theme->popup);
    st = grid_put_frame(g, x, y, box_width, height, S(""), theme->popup_border);
    if (st == CX_OK && rows.len > p->rows_shown && p->rows_shown > 0) {
        // How far down the text the box has got, in the bottom of the frame.
        StrBuf tail;
        strbuf_init(&tail, ed->scratch);
        st = strbuf_appendf(&tail, "%d/%d", (int)(p->scroll + p->rows_shown), (int)rows.len);
        if (st == CX_OK) {
            st = grid_put_rule(g, x, y + height - 1, box_width, GRID_RULE_BOTTOM, S(""),
                               strbuf_str(&tail), theme->popup_border);
        }
    }
    {
        Style md_heading = {0}, md_code = {0}, md_link = {0}, md_quote = {0};
        if (!signature && p->span_count > 0) {
            md_heading = span_theme_style(theme, S("markup.heading"), S("keyword"));
            md_code = span_theme_style(theme, S("markup.raw"), S("string"));
            md_link = span_theme_style(theme, S("markup.link.text"), S("function"));
            md_quote = span_theme_style(theme, S("comment"), S(""));
        }
        for (k = 0; st == CX_OK && k < p->rows_shown; k++) {
            PopupRow row = rows.items[p->scroll + k];
            isize pos = row.from, column = 0;
            // Tabs and characters with no width of their own are left blank.
            while (st == CX_OK && pos < row.to) {
                isize next = num_min(text_next_grapheme(r, pos), row.to);
                isize columns = text_cluster_columns(r, pos, next, column, cols);
                u8 buf[64];
                Str cluster = text_slice(r, pos, next, buf, (isize)sizeof buf);
                i32 cells = grapheme_width(cluster, cols.ambiguous_wide);
                Style style = theme->popup;
                if (signature && pos >= p->mark_from && pos < p->mark_to) {
                    style = theme->popup_active;
                } else if (!signature && p->span_count > 0) {
                    isize si;
                    for (si = 0; si < p->span_count; si++) {
                        const MarkdownSpan *sp = &p->spans[si];
                        if (pos < sp->from || pos >= sp->to) continue;
                        switch (sp->kind) {
                        case MARKDOWN_HEADING:
                            style = style_over(style, md_heading);
                            style.attrs |= ATTR_BOLD;
                            break;
                        case MARKDOWN_CODE_BLOCK:
                        case MARKDOWN_CODE_INLINE: style = style_over(style, md_code); break;
                        case MARKDOWN_BOLD: style.attrs |= ATTR_BOLD; break;
                        case MARKDOWN_ITALIC: style.attrs |= ATTR_ITALIC; break;
                        case MARKDOWN_LINK:
                            style = style_over(style, md_link);
                            style.attrs |= ATTR_UNDERLINE;
                            break;
                        case MARKDOWN_QUOTE:
                        case MARKDOWN_RULE: style = style_over(style, md_quote); break;
                        }
                    }
                    style.bg = theme->popup.bg;
                }
                if (cells > 0 && column + cells <= width) {
                    st = grid_put_cluster(g, x + 1 + PAD + (i32)column, y + 1 + (i32)k, cluster,
                                          cells, style);
                }
                column += columns;
                pos = next;
            }
        }
    }
    if (dialog) {
        // Centred in the row above the frame's bottom, cut at its right side.
        i32 inner = box_width - 2, bx = x + 1 + (i32)num_max(0, inner - buttons_width(dialog, ed->ambiguous_wide)) / 2;
        i32 i;
        for (i = 0; st == CX_OK && i < dialog->count && bx < x + 1 + inner; i++) {
            u8 button[POPUP_LABEL_MAX + 2];
            isize len = (isize)strlen(dialog->choices[i].label);
            i32 used = 0;
            button[0] = ' ';
            memcpy(button + 1, dialog->choices[i].label, (usize)len);
            button[len + 1] = ' ';
            st = grid_put_text_within(g, bx, y + height - 2, x + 1 + inner - bx,
                                      (Str){button, len + 2},
                                      i == dialog->chosen ? theme->menu_selected : theme->popup,
                                      &used);
            bx += used + BUTTON_GAP;
        }
    }
done:
    arena_rewind(mark);
    return st;
}

Status popup_render(Editor *ed, Grid *g, LayerFrame *f) {
    TRY(render(ed, g, f->primary, &ed->signature));
    return render(ed, g, f->primary, &ed->popup);
}

Status popup_render_dialog(Editor *ed, Grid *g, LayerFrame *f) {
    (void)f;
    return render(ed, g, (ViewCursor){0, 0, false}, &ed->dialog.box);
}

Status popup_scroll_down(const CommandContext *cc) {
    Popup *p = &cc->ed->popup;
    p->scroll = num_min(p->scroll + num_max(1, p->rows_shown / 2),
                        num_max(0, p->rows_total - p->rows_shown));
    return CX_OK;
}

Status popup_scroll_up(const CommandContext *cc) {
    Popup *p = &cc->ed->popup;
    p->scroll = num_max(0, p->scroll - num_max(1, p->rows_shown / 2));
    return CX_OK;
}

Status popup_close(const CommandContext *cc) {
    popup_hide(cc->ed);
    return CX_OK;
}

// Puts the dialog away and runs the line of its answer `index`. The line is
// copied out first: it may ask another question. With no dialog up (the
// command bound elsewhere) nothing happens.
static Status answer(Editor *ed, i32 index) {
    PopupDialog *d = &ed->dialog;
    Str line;
    if (d->count == 0) return CX_OK;
    ASSERT(index >= 0 && index < d->count);
    TRY(str_copy(ed->scratch, str_from_cstr(d->choices[index].line), &line));
    popup_hide_dialog(ed);
    return typed_command_run(ed, line);
}

Status popup_dialog_yes(const CommandContext *cc) {
    return answer(cc->ed, 0);
}

Status popup_dialog_no(const CommandContext *cc) {
    return answer(cc->ed, cc->ed->dialog.cancel);
}

Status popup_dialog_accept(const CommandContext *cc) {
    return answer(cc->ed, cc->ed->dialog.chosen);
}

Status popup_dialog_next(const CommandContext *cc) {
    PopupDialog *d = &cc->ed->dialog;
    if (d->count > 0) d->chosen = (d->chosen + 1) % d->count;
    return CX_OK;
}

Status popup_dialog_previous(const CommandContext *cc) {
    PopupDialog *d = &cc->ed->dialog;
    if (d->count > 0) d->chosen = (d->chosen + d->count - 1) % d->count;
    return CX_OK;
}
