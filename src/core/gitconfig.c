#include "core/gitconfig.h"

#include "core/str.h"
#include "core/strbuf.h"

static bool is_blank(u8 c) {
    return c == ' ' || c == '\t';
}

static bool is_name_char(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
}

// True if `name` is `lower` (all lower case) in any letter case.
static bool name_is(Str name, const char *lower) {
    isize i;
    if (name.len != (isize)strlen(lower)) return false;
    for (i = 0; i < name.len; i++) {
        u8 c = name.ptr[i];
        if (c >= 'A' && c <= 'Z') c = (u8)(c - 'A' + 'a');
        if (c != (u8)lower[i]) return false;
    }
    return true;
}

// The end of the line `i` is in: the index of its line feed, or the text's end.
static isize line_end(Str text, isize i) {
    while (i < text.len && text.ptr[i] != '\n') i++;
    return i;
}

Status gitconfig_excludes_file(Arena *a, Str text, Str *out, bool *out_found) {
    bool in_core = false;
    isize i = 0;

    *out = (Str){0};
    *out_found = false;
    while (i < text.len) {
        u8 c = text.ptr[i];
        if (is_blank(c) || c == '\n' || c == '\r') {
            i++;
        } else if (c == '[') {
            isize from = ++i;
            bool plain;
            while (i < text.len && text.ptr[i] != ']' && !is_blank(text.ptr[i]) &&
                   text.ptr[i] != '"' && text.ptr[i] != '\n') {
                i++;
            }
            in_core = name_is((Str){text.ptr + from, i - from}, "core");
            plain = true;
            while (i < text.len && text.ptr[i] != ']' && text.ptr[i] != '\n') {
                if (text.ptr[i] == '"') plain = false;
                i++;
            }
            in_core = in_core && plain;
            if (i < text.len && text.ptr[i] == ']') i++;
        } else if (is_name_char(c)) {
            isize from = i;
            Str key;
            bool wanted;
            while (i < text.len && is_name_char(text.ptr[i])) i++;
            key = (Str){text.ptr + from, i - from};
            while (i < text.len && is_blank(text.ptr[i])) i++;
            if (i >= text.len || text.ptr[i] != '=') {
                i = line_end(text, i);
                continue;
            }
            i++;
            while (i < text.len && is_blank(text.ptr[i])) i++;
            wanted = in_core && name_is(key, "excludesfile");
            {
                StrBuf value;
                bool quoted = false;
                isize keep = 0;
                strbuf_init(&value, a);
                while (i < text.len && text.ptr[i] != '\n') {
                    u8 d = text.ptr[i];
                    u8 put = d;
                    bool literal = quoted;
                    if (d == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') {
                        i++;
                        continue;
                    }
                    if (d == '\\' && i + 1 < text.len) {
                        u8 next = text.ptr[i + 1];
                        if (next == '\n') {
                            i += 2;
                            continue;
                        }
                        if (next == '\r' && i + 2 < text.len && text.ptr[i + 2] == '\n') {
                            i += 3;
                            continue;
                        }
                        put = next == 'n' ? '\n' : next == 't' ? '\t' : next == 'b' ? '\b' : next;
                        i++;
                        literal = true;
                    } else if (d == '"') {
                        quoted = !quoted;
                        i++;
                        continue;
                    } else if (!quoted && (d == '#' || d == ';')) {
                        i = line_end(text, i);
                        break;
                    }
                    if (wanted) TRY(strbuf_append_byte(&value, put));
                    if (literal || !is_blank(d)) keep = value.len;
                    i++;
                }
                if (wanted) {
                    value.len = keep;
                    *out = strbuf_str(&value);
                    *out_found = true;
                }
            }
        } else {
            // A comment, from '#' or ';', or a line that begins with nothing known.
            i = line_end(text, i);
        }
    }
    return CX_OK;
}
