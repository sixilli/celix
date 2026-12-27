#include "core/substitute.h"

#include "core/array.h"
#include "core/strbuf.h"

typedef ARRAY_OF(SubstitutePart) SubstituteParts;

static bool is_ascii_alnum(u8 c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// Where the command's name is in `line`: it starts at `*out_start`, after
// the characters a range is written with, and the return is just past it;
// -1 if it is not there.
static isize name_end(Str line, isize *out_start) {
    static const char WORD[] = "substitute";
    isize at = 0, word = (isize)sizeof WORD - 1, i;
    while (at < line.len) {
        u8 c = line.ptr[at];
        if (!((c >= '0' && c <= '9') || c == '.' || c == ',' || c == '$' || c == '%' || c == '\'' ||
              c == '<' || c == '>')) {
            break;
        }
        at++;
    }
    *out_start = at;
    i = 0;
    while (i < word && at + i < line.len && line.ptr[at + i] == (u8)WORD[i]) i++;
    if (i == word && (at + i == line.len || !is_ascii_alnum(line.ptr[at + i]))) return at + i;
    if (at < line.len && line.ptr[at] == 's' &&
        (at + 1 == line.len || !is_ascii_alnum(line.ptr[at + 1]))) {
        return at + 1;
    }
    return -1;
}

bool substitute_is_command(Str line) {
    isize start;
    return name_end(line, &start) >= 0;
}

// Reads the line addresses of `range` into `out` (one or two), counting from
// 0, for substitute_parse.
static Status read_addresses(Str range, isize cursor, isize last, Substitute *out, Err *err) {
    isize at = 0, lines[2] = {0, 0}, count = 0;
    while (count < 2) {
        isize line = 0;
        if (at < range.len && range.ptr[at] == '.') {
            line = cursor;
            at++;
        } else if (at < range.len && range.ptr[at] == '$') {
            line = last;
            at++;
        } else if (at < range.len && range.ptr[at] >= '0' && range.ptr[at] <= '9') {
            isize number = 0;
            while (at < range.len && range.ptr[at] >= '0' && range.ptr[at] <= '9') {
                if (number <= last + 1) number = number * 10 + (range.ptr[at] - '0');
                at++;
            }
            if (number > last + 1) {
                return ERR(err, CX_ERR_INVALID_ARG, "line %d is past the last line, %d",
                           (int)number, (int)(last + 1));
            }
            line = number > 0 ? number - 1 : 0;
        } else {
            break;
        }
        lines[count++] = line;
        if (at == range.len || range.ptr[at] != ',') break;
        at++;
    }
    if (count == 0 || at < range.len) {
        return ERR(err, CX_ERR_INVALID_ARG,
                   "'%.*s' is not a range: use %%, '<,'>, line numbers, '.' or '$'", (int)range.len,
                   (const char *)range.ptr);
    }
    if (count == 1) lines[1] = lines[0];
    out->first_line = lines[0] < lines[1] ? lines[0] : lines[1];
    out->last_line = lines[0] < lines[1] ? lines[1] : lines[0];
    return CX_OK;
}

// Adds what `text` holds to `parts` as a piece of text, if anything, and
// starts it again.
static Status flush_text(Arena *a, StrBuf *text, SubstituteParts *parts) {
    SubstitutePart part = {SUBSTITUTE_TEXT, strbuf_str(text)};
    if (text->len == 0) return CX_OK;
    TRY(ARRAY_PUSH(a, parts, &part));
    strbuf_init(text, a);
    return CX_OK;
}

Status substitute_parse(Arena *a, Str line, isize cursor, isize last, Substitute *out, Err *err) {
    isize start, end = name_end(line, &start), at;
    Str range = {line.ptr, start};
    SubstituteParts parts = {0};
    Substitute s = {0};
    StrBuf text;
    u8 d;

    *out = (Substitute){0};
    ASSERT(end >= 0);
    if (range.len == 0 || (range.len == 5 && memcmp(range.ptr, "'<,'>", 5) == 0)) {
        s.selections = true;
    } else if (range.len == 1 && range.ptr[0] == '%') {
        s.last_line = last;
    } else {
        TRY(read_addresses(range, cursor, last, &s, err));
    }
    if (end == line.len) {
        return ERR(err, CX_ERR_INVALID_ARG, "s needs a pattern: s/pattern/replacement/flags");
    }
    d = line.ptr[end];
    if (d >= 0x80 || d == ' ' || d == '\t' || d == '\\' || d == '"' || d == '|') {
        return ERR(err, CX_ERR_INVALID_ARG, "'%c' cannot separate the parts of s: use '/'",
                   d < 0x80 ? (char)d : '?');
    }

    // The pattern, as written.
    for (at = end + 1; at < line.len && line.ptr[at] != d; at++) {
        if (line.ptr[at] == '\\' && at + 1 < line.len) at++;
    }
    s.pattern = (Str){line.ptr + end + 1, at - end - 1};

    // The replacement, in parts.
    strbuf_init(&text, a);
    for (at++; at < line.len && line.ptr[at] != d; at++) {
        u8 c = line.ptr[at], next = at + 1 < line.len ? line.ptr[at + 1] : 0;
        SubstitutePart part = {SUBSTITUTE_TEXT, {0}};
        if (c == '&') {
            part.group = 0;
        } else if (c == '\\' && next >= '0' && next <= '9') {
            part.group = next - '0';
            at++;
        } else if (c == '\\' && (next == 'n' || next == 'r')) {
            part.group = SUBSTITUTE_LINE_BREAK;
            at++;
        } else if (c == '\\' && at + 1 < line.len) {
            TRY(strbuf_append_byte(&text, next == 't' ? '\t' : next));
            at++;
            continue;
        } else {
            TRY(strbuf_append_byte(&text, c));
            continue;
        }
        TRY(flush_text(a, &text, &parts));
        TRY(ARRAY_PUSH(a, &parts, &part));
    }
    TRY(flush_text(a, &text, &parts));
    s.parts = parts.items;
    s.part_count = parts.len;

    for (at++; at < line.len; at++) {
        u8 flag = line.ptr[at];
        if (flag == 'g') {
            s.every = true;
        } else if (flag == 'i') {
            s.letter_case = SUBSTITUTE_CASE_IGNORE;
        } else if (flag == 'I') {
            s.letter_case = SUBSTITUTE_CASE_MATCH;
        } else if (flag == 'c') {
            return ERR(err, CX_ERR_INVALID_ARG,
                       "s cannot ask before each change: select the matches with 's' instead");
        } else {
            return ERR(err, CX_ERR_INVALID_ARG, "'%.*s' is not a flag of s: g, i or I",
                       (int)(line.len - at), (const char *)line.ptr + at);
        }
    }
    *out = s;
    return CX_OK;
}
