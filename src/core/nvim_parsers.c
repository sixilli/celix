#include "core/nvim_parsers.h"

#include "core/str.h"

// The value of a line "key = 'text'," or "key = true,": the text between
// the quotes, or "true". Empty if the line is not for `key`.
static Str line_value(Str line, Str key) {
    Str rest;
    u8 quote;
    isize end;
    if (!str_starts_with(line, key)) return (Str){0};
    rest = str_trim((Str){line.ptr + key.len, line.len - key.len});
    if (rest.len == 0 || rest.ptr[0] != '=') return (Str){0};
    rest = str_trim((Str){rest.ptr + 1, rest.len - 1});
    if (rest.len == 0) return (Str){0};
    quote = rest.ptr[0];
    if (quote != '\'' && quote != '"') {
        return str_starts_with(rest, S("true")) ? S("true") : (Str){0};
    }
    rest = (Str){rest.ptr + 1, rest.len - 1};
    end = str_find(rest, (Str){&quote, 1});
    return end < 0 ? (Str){0} : (Str){rest.ptr, end};
}

bool nvim_parsers_find(Str text, Str name, NvimParser *out) {
    StrSplit lines = str_split(text, S("\n"));
    Str line, value;
    bool inside = false;
    *out = (NvimParser){0};
    while (str_split_next(&lines, &line)) {
        Str trimmed = str_trim(line);
        if (!inside) {
            // An entry of the list is indented by two spaces.
            inside = str_starts_with(line, S("  ")) && line.len > 2 && line.ptr[2] != ' ' &&
                     str_starts_with(trimmed, name) &&
                     str_eq(str_trim((Str){trimmed.ptr + name.len, trimmed.len - name.len}),
                            S("= {"));
            continue;
        }
        if (str_starts_with(line, S("  }"))) break;
        value = line_value(trimmed, S("url"));
        if (value.len > 0) out->url = value;
        value = line_value(trimmed, S("revision"));
        if (value.len > 0) out->revision = value;
        value = line_value(trimmed, S("location"));
        if (value.len > 0) out->location = value;
        if (str_eq(line_value(trimmed, S("generate")), S("true"))) out->generate = true;
    }
    if (out->url.len == 0 || out->revision.len == 0) {
        *out = (NvimParser){0};
        return false;
    }
    return true;
}
