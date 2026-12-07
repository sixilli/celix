#include "core/ignore.h"

#include "core/array.h"
#include "core/glob.h"

// Turns one line of an ignore file into a rule. False if the line holds
// none.
static bool parse_line(Str line, Str base, IgnoreRule *out) {
    isize i;
    *out = (IgnoreRule){0};
    out->base = base;
    if (line.len > 0 && line.ptr[line.len - 1] == '\r') line.len--;
    // Trailing spaces do not count unless escaped.
    while (line.len > 0 && line.ptr[line.len - 1] == ' ' &&
           !(line.len > 1 && line.ptr[line.len - 2] == '\\')) {
        line.len--;
    }
    if (line.len == 0 || line.ptr[0] == '#') return false;
    if (line.ptr[0] == '!') {
        out->negate = true;
        line.ptr++;
        line.len--;
    }
    if (line.len > 0 && line.ptr[line.len - 1] == '/') {
        out->dir_only = true;
        line.len--;
    }
    // A slash anywhere but the end ties the pattern to this directory.
    for (i = 0; i < line.len; i++) {
        if (line.ptr[i] == '/') out->anchored = true;
    }
    if (line.len > 0 && line.ptr[0] == '/') {
        line.ptr++;
        line.len--;
    }
    out->pattern = line;
    return line.len > 0;
}

Status ignore_add(Arena *a, IgnoreSet *set, Str base, Str text) {
    isize at = 0;
    while (at < text.len) {
        isize start = at;
        IgnoreRule rule;
        while (at < text.len && text.ptr[at] != '\n') at++;
        if (parse_line((Str){text.ptr + start, at - start}, base, &rule)) {
            TRY(ARRAY_PUSH(a, set, &rule));
        }
        at++;
    }
    return CX_OK;
}

static bool rule_matches(const IgnoreRule *rule, Str path, bool is_dir) {
    Str rel = path;
    isize i, name_start = 0;
    if (rule->dir_only && !is_dir) return false;
    if (rule->base.len > 0) {
        // Only what lies below the rule's directory.
        if (path.len <= rule->base.len || path.ptr[rule->base.len] != '/' ||
            memcmp(path.ptr, rule->base.ptr, (usize)rule->base.len) != 0) {
            return false;
        }
        rel = (Str){path.ptr + rule->base.len + 1, path.len - rule->base.len - 1};
    }
    if (rule->anchored) return glob_match(rule->pattern, rel);
    for (i = 0; i < rel.len; i++) {
        if (rel.ptr[i] == '/') name_start = i + 1;
    }
    return glob_match(rule->pattern, (Str){rel.ptr + name_start, rel.len - name_start});
}

bool ignore_matches(const IgnoreSet *set, Str path, bool is_dir) {
    isize i;
    // The last rule that matches decides, so look from the end.
    for (i = set->len - 1; i >= 0; i--) {
        if (rule_matches(&set->items[i], path, is_dir)) return !set->items[i].negate;
    }
    return false;
}
