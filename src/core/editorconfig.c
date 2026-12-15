#include "core/editorconfig.h"

#include "core/number.h"
#include "core/str.h"

// The most a width or a size may be.
#define EDITORCONFIG_WIDTH_MAX 1000

// What still has to be matched once a brace's choice has been: the pattern
// after its closing brace, and what was to follow that.
typedef struct Rest {
    const u8 *p;
    const u8 *end;
    const struct Rest *next;
} Rest;

// The end of the [seq] that starts at `p`, the bracket itself; NULL if it is
// not closed.
static const u8 *class_end(const u8 *p, const u8 *end) {
    const u8 *q = p + 1;
    if (q < end && *q == '!') q++;
    for (; q < end; q++) {
        if (*q == '\\' && q + 1 < end) {
            q++;
        } else if (*q == ']' && q > p + 1) {
            return q;
        }
    }
    return NULL;
}

// Whether `c` is in the [seq] between `p` (the bracket) and `close`.
static bool class_has(const u8 *p, const u8 *close, u8 c) {
    const u8 *q = p + 1;
    bool negated = q < close && *q == '!';
    bool found = false;
    if (negated) q++;
    while (q < close && !found) {
        u8 low = *q++;
        if (low == '\\' && q < close) low = *q++;
        if (q + 1 < close && *q == '-') {
            u8 high = q[1];
            q += 2;
            if (high == '\\' && q < close) high = *q++;
            found = c >= low && c <= high;
        } else {
            found = c == low;
        }
    }
    return found != negated;
}

// The closing brace of the choice that opens at `p`, or NULL.
static const u8 *brace_end(const u8 *p, const u8 *end) {
    i32 depth = 0;
    const u8 *q;
    for (q = p; q < end; q++) {
        if (*q == '\\' && q + 1 < end) {
            q++;
        } else if (*q == '{') {
            depth++;
        } else if (*q == '}' && --depth == 0) {
            return q;
        }
    }
    return NULL;
}

static bool match_here(const u8 *p, const u8 *end, const Rest *rest, const u8 *s,
                       const u8 *send);

// The `*` or `**` at `p`, then the pattern after it. "**/" may also match
// nothing, so that "a/**/b" matches "a/b".
static bool match_star(const u8 *p, const u8 *end, const Rest *rest, const u8 *s,
                       const u8 *send) {
    bool deep = p + 1 < end && p[1] == '*';
    const u8 *after = p + (deep ? 2 : 1);
    if (deep && after < end && *after == '/' && match_here(after + 1, end, rest, s, send)) {
        return true;
    }
    for (;; s++) {
        if (match_here(after, end, rest, s, send)) return true;
        if (s == send || (!deep && *s == '/')) return false;
    }
}

typedef enum Choice { CHOICE_NO, CHOICE_YES, CHOICE_LITERAL } Choice;

// The braces that open at `p` and close at `close`: a range of whole numbers
// ("1..9"), or choices separated by commas; then the pattern after them.
// CHOICE_LITERAL if they are neither, and so mean themselves.
static Choice match_choice(const u8 *p, const u8 *close, const u8 *end, const Rest *rest,
                           const u8 *s, const u8 *send) {
    const u8 *dots = NULL, *q, *alt = p + 1;
    Rest after = {close + 1, end, rest};
    bool has_comma = false;
    i32 depth = 0;
    i64 low = 0, high = 0;

    for (q = p + 1; q + 1 < close && !dots; q++) {
        if (q[0] == '.' && q[1] == '.') dots = q;
    }
    if (dots && number_parse_i64((Str){p + 1, dots - p - 1}, &low) == CX_OK &&
        number_parse_i64((Str){dots + 2, close - dots - 2}, &high) == CX_OK) {
        const u8 *start = s + (s < send && *s == '-'), *stop = start;
        while (stop < send && *stop >= '0' && *stop <= '9') stop++;
        for (; stop > start; stop--) {
            i64 value;
            if (number_parse_i64((Str){s, stop - s}, &value) == CX_OK && value >= low &&
                value <= high &&
                match_here(close + 1, end, rest, stop, send)) {
                return CHOICE_YES;
            }
        }
        return CHOICE_NO;
    }
    for (q = p + 1; q <= close; q++) {
        if (*q == '\\' && q < close) {
            q++;
        } else if (*q == '{') {
            depth++;
        } else if (*q == '}' && q < close) {
            depth--;
        } else if ((*q == ',' && depth == 0) || q == close) {
            has_comma = has_comma || q < close;
            if (has_comma && match_here(alt, q, &after, s, send)) return CHOICE_YES;
            alt = q + 1;
        }
    }
    return has_comma ? CHOICE_NO : CHOICE_LITERAL;
}

// Whether the text from `s` matches the pattern from `p`, then whatever is
// in `rest`, up to the ends.
static bool match_here(const u8 *p, const u8 *end, const Rest *rest, const u8 *s,
                       const u8 *send) {
    for (;;) {
        const u8 *close = NULL;
        u8 c;
        if (p == end) {
            if (!rest) return s == send;
            p = rest->p;
            end = rest->end;
            rest = rest->next;
            continue;
        }
        c = *p;
        if (c == '*') return match_star(p, end, rest, s, send);
        if (c == '?') {
            if (s == send || *s == '/') return false;
            p++;
            s++;
            continue;
        }
        if (c == '[') {
            close = class_end(p, end);
            if (close) {
                if (s == send || *s == '/' || !class_has(p, close, *s)) return false;
                p = close + 1;
                s++;
                continue;
            }
        }
        if (c == '{') {
            close = brace_end(p, end);
            if (close) {
                Choice choice = match_choice(p, close, end, rest, s, send);
                if (choice != CHOICE_LITERAL) return choice == CHOICE_YES;
            }
        }
        if (c == '\\' && p + 1 < end) c = *++p;
        if (s == send || *s != c) return false;
        p++;
        s++;
    }
}

bool editorconfig_match(Str pattern, Str path) {
    const u8 *p = pattern.ptr, *end = pattern.ptr + pattern.len, *q;
    const u8 *s = path.ptr, *send = path.ptr + path.len;
    bool anchored = false;

    for (q = p; q < end && !anchored; q++) {
        if (*q == '\\' && q + 1 < end) {
            q++;
        } else if (*q == '[') {
            const u8 *close = class_end(q, end);
            if (close) q = close;
        } else if (*q == '/') {
            anchored = true;
        }
    }
    if (anchored) {
        if (*p == '/') p++;
        return match_here(p, end, NULL, s, send);
    }
    for (;; s++) {
        if (match_here(p, end, NULL, s, send)) return true;
        while (s < send && *s != '/') s++;
        if (s == send) return false;
    }
}

// The next line of `text` from `*at`, without its line break; false at the
// end.
static bool next_line(Str text, isize *at, Str *line) {
    isize start = *at, end = start;
    if (start >= text.len) return false;
    while (end < text.len && text.ptr[end] != '\n') end++;
    *at = end < text.len ? end + 1 : end;
    *line = (Str){text.ptr + start, end - start};
    return true;
}

// A line that is neither blank nor a comment, trimmed.
static bool is_content(Str line) {
    return line.len > 0 && line.ptr[0] != '#' && line.ptr[0] != ';';
}

// The key and value of `line`, trimmed; false if there is no '='.
static bool split_pair(Str line, Str *key, Str *value) {
    isize eq = str_find(line, S("="));
    if (eq < 0) return false;
    *key = str_trim((Str){line.ptr, eq});
    *value = str_trim((Str){line.ptr + eq + 1, line.len - eq - 1});
    return true;
}

bool editorconfig_is_root(Str text) {
    Str line, key, value;
    isize at = 0;
    while (next_line(text, &at, &line)) {
        line = str_trim(line);
        if (!is_content(line)) continue;
        if (line.ptr[0] == '[') return false;
        if (split_pair(line, &key, &value) && str_eq_ascii_case(key, S("root"))) {
            return str_eq_ascii_case(value, S("true"));
        }
    }
    return false;
}

// Gives `*out` what the word `value` says, from the `words` that are the
// choices numbered 1 to `count`; "unset" gives 0. False if it is none.
static bool read_choice(Str value, const char *const *words, i32 count, i32 *out) {
    i32 i;
    if (str_eq_ascii_case(value, S("unset"))) {
        *out = 0;
        return true;
    }
    for (i = 0; i < count; i++) {
        if (str_eq_ascii_case(value, str_from_cstr(words[i]))) {
            *out = i + 1;
            return true;
        }
    }
    return false;
}

// Sets the property called `key` to `value`; false if the value is not one
// it can have. Keys it does not know are not wrong.
static bool set_property(EditorconfigProps *props, Str key, Str value) {
    static const char *const STYLES[] = {"tab", "space"};
    static const char *const EOLS[] = {"lf", "crlf", "cr"};
    static const char *const CHARSETS[] = {"utf-8", "utf-8-bom"};
    static const char *const FLAGS[] = {"false", "true"};
    isize number = 0;
    bool counted = number_parse_count(value, &number) == CX_OK && number >= 1 &&
                   number <= EDITORCONFIG_WIDTH_MAX;

    if (str_eq_ascii_case(key, S("indent_style"))) {
        return read_choice(value, STYLES, 2, &props->indent_style);
    }
    if (str_eq_ascii_case(key, S("end_of_line"))) {
        return read_choice(value, EOLS, 3, &props->end_of_line);
    }
    if (str_eq_ascii_case(key, S("insert_final_newline"))) {
        return read_choice(value, FLAGS, 2, &props->insert_final_newline);
    }
    if (str_eq_ascii_case(key, S("trim_trailing_whitespace"))) {
        return read_choice(value, FLAGS, 2, &props->trim_trailing_whitespace);
    }
    if (str_eq_ascii_case(key, S("charset"))) {
        if (!read_choice(value, CHARSETS, 2, &props->charset)) {
            props->charset = EDITORCONFIG_CHARSET_OTHER;
        }
        return true;
    }
    if (str_eq_ascii_case(key, S("indent_size"))) {
        if (str_eq_ascii_case(value, S("tab"))) {
            props->indent_size = EDITORCONFIG_INDENT_TAB;
        } else if (counted) {
            props->indent_size = (i32)number;
        } else if (str_eq_ascii_case(value, S("unset"))) {
            props->indent_size = 0;
        } else {
            return false;
        }
        return true;
    }
    if (str_eq_ascii_case(key, S("tab_width"))) {
        if (counted) {
            props->tab_width = (i32)number;
        } else if (str_eq_ascii_case(value, S("unset"))) {
            props->tab_width = 0;
        } else {
            return false;
        }
    }
    return true;
}

EditorconfigReport editorconfig_apply(Str text, Str path, EditorconfigProps *props) {
    EditorconfigReport report = {0, 0};
    Str line, key, value;
    isize at = 0, number = 0;
    bool active = false, bad;

    while (next_line(text, &at, &line)) {
        number++;
        line = str_trim(line);
        if (!is_content(line)) continue;
        bad = false;
        if (line.ptr[0] == '[') {
            isize close = line.len;
            while (close > 0 && line.ptr[close - 1] != ']') close--;
            bad = close < 2;
            active = !bad && editorconfig_match((Str){line.ptr + 1, close - 2}, path);
        } else if (!split_pair(line, &key, &value)) {
            bad = true;
        } else if (active) {
            bad = !set_property(props, key, value);
        }
        if (bad && report.problems++ == 0) report.first_problem_line = number;
    }
    return report;
}

void editorconfig_settle(EditorconfigProps *props) {
    if (props->indent_size == EDITORCONFIG_INDENT_TAB ||
        (props->indent_size == 0 && props->indent_style == EDITORCONFIG_STYLE_TAB)) {
        props->indent_size = props->tab_width;
    }
    if (props->tab_width == 0) props->tab_width = props->indent_size;
}
