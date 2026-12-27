#include "core/markdown.h"

#include "core/array.h"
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

// --- Styled Markdown parser ------------------------------------------------------

typedef ARRAY_OF(MarkdownSpan) MarkdownSpanArray;

#define MARKDOWN_MAX_DEPTH 8

static bool is_word_byte(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c >= 0x80;
}

static bool is_escapable(u8 c) {
    return c == '*' || c == '`' || c == '_' || c == '\\' || c == '[' || c == ']' || c == '#';
}

static bool is_space_or_tab(u8 c) {
    return c == ' ' || c == '\t';
}

// Finds a run of exactly `ticks` backticks in `line` at or after `from`.
// Returns its starting byte index, or -1 if none.
static isize find_code_close(Str line, isize from, isize ticks) {
    isize j = from;
    while (j < line.len) {
        if (line.ptr[j] == '`') {
            isize run = 0;
            while (j + run < line.len && line.ptr[j + run] == '`') run++;
            if (run == ticks) return j;
            j += run;
        } else {
            j++;
        }
    }
    return -1;
}

// Checks whether `line` at `open` ('[') starts an inline link `[label](url)`
// with non-empty `label` on the same line. Returns the byte index of the
// closing ')' and stores the index of ']' in `*out_close_bracket`, or -1.
static isize find_link_end(Str line, isize open, isize *out_close_bracket) {
    isize j = open + 1, k, parens = 1;
    while (j < line.len) {
        u8 c = line.ptr[j];
        if (c == '\\' && j + 1 < line.len) {
            j += 2;
        } else if (c == '`') {
            isize ticks = 0, close;
            while (j + ticks < line.len && line.ptr[j + ticks] == '`') ticks++;
            close = find_code_close(line, j + ticks, ticks);
            j = close >= 0 ? close + ticks : j + ticks;
        } else if (c == '[') {
            return -1;
        } else if (c == ']') {
            break;
        } else {
            j++;
        }
    }
    if (j >= line.len || line.ptr[j] != ']' || j == open + 1) return -1;
    if (j + 1 >= line.len || line.ptr[j + 1] != '(') return -1;
    k = j + 2;
    while (k < line.len) {
        u8 c = line.ptr[k];
        if (c == '\\' && k + 1 < line.len) {
            k += 2;
        } else if (c == '(') {
            parens++;
            k++;
        } else if (c == ')') {
            parens--;
            if (parens == 0) {
                *out_close_bracket = j;
                return k;
            }
            k++;
        } else {
            k++;
        }
    }
    return -1;
}

// Finds the closing double delimiter (`**` or `__`) in `line` at or after
// `from`, skipping escapes and inline code spans. Returns its index or -1.
static isize find_double_close(Str line, isize from, u8 delim) {
    isize j = from;
    while (j + 1 < line.len) {
        u8 c = line.ptr[j];
        if (c == '\\' && j + 1 < line.len) {
            j += 2;
        } else if (c == '`') {
            isize ticks = 0, close;
            while (j + ticks < line.len && line.ptr[j + ticks] == '`') ticks++;
            close = find_code_close(line, j + ticks, ticks);
            j = close >= 0 ? close + ticks : j + ticks;
        } else if (c == delim && line.ptr[j + 1] == delim) {
            isize run_end = j + 2;
            isize close;
            while (run_end < line.len && line.ptr[run_end] == delim) run_end++;
            close = run_end - 2;
            if (close > from && !is_space_or_tab(line.ptr[close - 1]) &&
                (delim == '*' || run_end == line.len || !is_word_byte(line.ptr[run_end]))) {
                return close;
            }
            j = run_end;
        } else {
            j++;
        }
    }
    return -1;
}

// Finds the closing single delimiter (`*` or `_`) in `line` at or after `from`,
// skipping escapes, inline code spans and doubled delimiters. Returns its index
// or -1.
static isize find_single_close(Str line, isize from, u8 delim) {
    isize j = from;
    while (j < line.len) {
        u8 c = line.ptr[j];
        if (c == '\\' && j + 1 < line.len) {
            j += 2;
        } else if (c == '`') {
            isize ticks = 0, close;
            while (j + ticks < line.len && line.ptr[j + ticks] == '`') ticks++;
            close = find_code_close(line, j + ticks, ticks);
            j = close >= 0 ? close + ticks : j + ticks;
        } else if (c == delim) {
            if (j + 1 < line.len && line.ptr[j + 1] == delim) {
                j += 2;
                continue;
            }
            if (j > from && !is_space_or_tab(line.ptr[j - 1]) &&
                (delim == '*' || j + 1 == line.len || !is_word_byte(line.ptr[j + 1]))) {
                return j;
            }
            j++;
        } else {
            j++;
        }
    }
    return -1;
}

// Reserves a span slot before parsing nested content so inner spans layer over
// the outer span.
static Status begin_span(Arena *a, MarkdownSpanArray *spans, isize from, MarkdownKind kind,
                         isize *out_index) {
    MarkdownSpan span = {from, from, kind};
    *out_index = spans->len;
    return ARRAY_PUSH(a, spans, &span);
}

static void finish_span(MarkdownSpanArray *spans, isize index, isize to) {
    if (to > spans->items[index].from) {
        spans->items[index].to = to;
    } else if (spans->len == index + 1) {
        spans->len--;
    }
}

static Status parse_inline(Arena *a, StrBuf *text, MarkdownSpanArray *spans, Str line, int depth) {
    isize i = 0;
    while (i < line.len) {
        u8 c = line.ptr[i];
        if (c == '\\' && i + 1 < line.len && is_escapable(line.ptr[i + 1])) {
            TRY(strbuf_append_byte(text, line.ptr[i + 1]));
            i += 2;
            continue;
        }
        if (c == '`') {
            isize ticks = 0, close;
            while (i + ticks < line.len && line.ptr[i + ticks] == '`') ticks++;
            close = find_code_close(line, i + ticks, ticks);
            if (close >= 0) {
                Str content = {line.ptr + i + ticks, close - (i + ticks)};
                isize from = text->len;
                if (content.len >= 2 && content.ptr[0] == ' ' &&
                    content.ptr[content.len - 1] == ' ') {
                    bool all_spaces = true;
                    isize k;
                    for (k = 0; k < content.len; k++) {
                        if (content.ptr[k] != ' ') {
                            all_spaces = false;
                            break;
                        }
                    }
                    if (!all_spaces) {
                        content.ptr++;
                        content.len -= 2;
                    }
                }
                TRY(strbuf_append(text, content));
                if (text->len > from) {
                    MarkdownSpan span = {from, text->len, MARKDOWN_CODE_INLINE};
                    TRY(ARRAY_PUSH(a, spans, &span));
                }
                i = close + ticks;
            } else {
                TRY(strbuf_append(text, (Str){line.ptr + i, ticks}));
                i += ticks;
            }
            continue;
        }
        if (c == '[' && depth < MARKDOWN_MAX_DEPTH) {
            isize close_bracket = -1;
            isize close_paren = find_link_end(line, i, &close_bracket);
            if (close_paren >= 0) {
                isize idx;
                TRY(begin_span(a, spans, text->len, MARKDOWN_LINK, &idx));
                TRY(parse_inline(a, text, spans,
                                 (Str){line.ptr + i + 1, close_bracket - (i + 1)}, depth + 1));
                finish_span(spans, idx, text->len);
                i = close_paren + 1;
                continue;
            }
        }
        if (depth < MARKDOWN_MAX_DEPTH && (c == '*' || c == '_') && i + 1 < line.len &&
            line.ptr[i + 1] == c && (c == '*' || i == 0 || !is_word_byte(line.ptr[i - 1])) &&
            i + 2 < line.len && !is_space_or_tab(line.ptr[i + 2])) {
            isize close = find_double_close(line, i + 2, c);
            if (close >= 0) {
                isize idx;
                TRY(begin_span(a, spans, text->len, MARKDOWN_BOLD, &idx));
                TRY(parse_inline(a, text, spans, (Str){line.ptr + i + 2, close - (i + 2)},
                                 depth + 1));
                finish_span(spans, idx, text->len);
                i = close + 2;
                continue;
            }
        }
        if (depth < MARKDOWN_MAX_DEPTH && (c == '*' || c == '_') &&
            (c == '*' || i == 0 || !is_word_byte(line.ptr[i - 1])) && i + 1 < line.len &&
            !is_space_or_tab(line.ptr[i + 1]) && line.ptr[i + 1] != c) {
            isize close = find_single_close(line, i + 1, c);
            if (close >= 0) {
                isize idx;
                TRY(begin_span(a, spans, text->len, MARKDOWN_ITALIC, &idx));
                TRY(parse_inline(a, text, spans, (Str){line.ptr + i + 1, close - (i + 1)},
                                 depth + 1));
                finish_span(spans, idx, text->len);
                i = close + 1;
                continue;
            }
        }
        TRY(strbuf_append_byte(text, c));
        i++;
    }
    return CX_OK;
}

// True if `line` (after `lead` <= 3 spaces) opens a fenced code block; sets
// `*out_mark` and `*out_len`. Backtick info strings may not contain backticks.
static bool is_fence_open(Str line, isize lead, u8 *out_mark, isize *out_len) {
    u8 mark;
    isize run;
    if (lead >= line.len) return false;
    mark = line.ptr[lead];
    if (mark != '`' && mark != '~') return false;
    run = lead;
    while (run < line.len && line.ptr[run] == mark) run++;
    if (run - lead < 3) return false;
    if (mark == '`') {
        isize k;
        for (k = run; k < line.len; k++) {
            if (line.ptr[k] == '`') return false;
        }
    }
    *out_mark = mark;
    *out_len = run - lead;
    return true;
}

static bool is_fence_close(Str line, isize lead, u8 mark, isize min_len) {
    isize run = lead;
    if (lead >= line.len || line.ptr[lead] != mark) return false;
    while (run < line.len && line.ptr[run] == mark) run++;
    if (run - lead < min_len) return false;
    while (run < line.len && is_space_or_tab(line.ptr[run])) run++;
    return run == line.len;
}

static bool is_horizontal_rule(Str line, isize lead) {
    u8 mark;
    isize count = 0, k;
    if (lead >= line.len) return false;
    mark = line.ptr[lead];
    if (mark != '-' && mark != '*' && mark != '_') return false;
    for (k = lead; k < line.len; k++) {
        if (line.ptr[k] == mark) {
            count++;
        } else if (!is_space_or_tab(line.ptr[k])) {
            return false;
        }
    }
    return count >= 3;
}

// Checks whether `line` (after `lead` <= 3 spaces) is an ATX heading. If so,
// returns true and writes the heading content slice into `*out_content`.
static bool is_atx_heading(Str line, isize lead, Str *out_content) {
    isize pos = lead, hashes, start, end;
    if (lead >= line.len || line.ptr[lead] != '#') return false;
    while (pos < line.len && line.ptr[pos] == '#') pos++;
    hashes = pos - lead;
    if (hashes < 1 || hashes > 6) return false;
    if (pos < line.len && !is_space_or_tab(line.ptr[pos])) return false;
    while (pos < line.len && is_space_or_tab(line.ptr[pos])) pos++;
    start = pos;
    end = line.len;
    while (end > start && is_space_or_tab(line.ptr[end - 1])) end--;
    // Optional closing sequence of '#' preceded by space/tab (or alone).
    {
        isize trim = end;
        while (trim > start && line.ptr[trim - 1] == '#') trim--;
        if (trim < end && (trim == start || is_space_or_tab(line.ptr[trim - 1]))) {
            end = trim;
            while (end > start && is_space_or_tab(line.ptr[end - 1])) end--;
        }
    }
    *out_content = (Str){line.ptr + start, end - start};
    return true;
}

Status markdown_parse(Arena *a, Str md, MarkdownDoc *out) {
    StrBuf text;
    MarkdownSpanArray spans = {0};
    bool in_fence = false;
    u8 fence_mark = 0;
    isize fence_len = 0, code_from = 0, code_end = 0;
    isize at = 0;

    *out = (MarkdownDoc){0};
    if (md.len == 0) return CX_OK;
    strbuf_init(&text, a);

    while (at < md.len) {
        isize line_end = at, next, lead = 0;
        bool has_eol = false;
        Str line, heading;

        while (line_end < md.len && md.ptr[line_end] != '\n' && md.ptr[line_end] != '\r') {
            line_end++;
        }
        if (line_end < md.len) {
            has_eol = true;
            if (md.ptr[line_end] == '\r' && line_end + 1 < md.len && md.ptr[line_end + 1] == '\n') {
                next = line_end + 2;
            } else {
                next = line_end + 1;
            }
        } else {
            next = line_end;
        }
        line = (Str){md.ptr + at, line_end - at};
        at = next;

        while (lead < line.len && lead < 3 && line.ptr[lead] == ' ') lead++;

        if (in_fence) {
            if (is_fence_close(line, lead, fence_mark, fence_len)) {
                if (code_end > code_from) {
                    MarkdownSpan span = {code_from, code_end, MARKDOWN_CODE_BLOCK};
                    TRY(ARRAY_PUSH(a, &spans, &span));
                }
                in_fence = false;
                continue;
            }
            TRY(strbuf_append(&text, line));
            code_end = text.len;
            if (has_eol) TRY(strbuf_append_byte(&text, '\n'));
            continue;
        }

        if (is_fence_open(line, lead, &fence_mark, &fence_len)) {
            in_fence = true;
            code_from = text.len;
            code_end = text.len;
            continue;
        }

        if (is_horizontal_rule(line, lead)) {
            isize from = text.len;
            MarkdownSpan span;
            TRY(strbuf_append(&text, S("\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80")));
            span = (MarkdownSpan){from, text.len, MARKDOWN_RULE};
            TRY(ARRAY_PUSH(a, &spans, &span));
            if (has_eol) TRY(strbuf_append_byte(&text, '\n'));
            continue;
        }

        if (is_atx_heading(line, lead, &heading)) {
            isize idx;
            TRY(begin_span(a, &spans, text.len, MARKDOWN_HEADING, &idx));
            TRY(parse_inline(a, &text, &spans, heading, 0));
            finish_span(&spans, idx, text.len);
            if (has_eol) TRY(strbuf_append_byte(&text, '\n'));
            continue;
        }

        if (lead < line.len && line.ptr[lead] == '>') {
            isize rest = lead + 1, idx;
            if (rest < line.len && line.ptr[rest] == ' ') rest++;
            TRY(begin_span(a, &spans, text.len, MARKDOWN_QUOTE, &idx));
            TRY(strbuf_append(&text, S("\xE2\x94\x82 ")));
            TRY(parse_inline(a, &text, &spans, (Str){line.ptr + rest, line.len - rest}, 0));
            finish_span(&spans, idx, text.len);
            if (has_eol) TRY(strbuf_append_byte(&text, '\n'));
            continue;
        }

        TRY(parse_inline(a, &text, &spans, line, 0));
        if (has_eol) TRY(strbuf_append_byte(&text, '\n'));
    }

    if (in_fence && code_end > code_from) {
        MarkdownSpan span = {code_from, code_end, MARKDOWN_CODE_BLOCK};
        TRY(ARRAY_PUSH(a, &spans, &span));
    }

    out->text = strbuf_str(&text);
    out->spans = spans.items;
    out->span_count = spans.len;
    return CX_OK;
}
