#include "core/snippet.h"

#include "core/sort.h"
#include "core/strbuf.h"

// Placeholders open at once, at most; one opened deeper is text.
#define SNIPPET_DEPTH_MAX 32

typedef struct SnippetOpen {
    isize start;     // where its $ is
    isize out_start; // where its text begins in the output
    i64 stop;        // its tab stop; -1 for a variable's default
} SnippetOpen;

typedef struct SnippetParse {
    Str s;
    StrBuf out;
    SnippetStop *stops; // as they are met; room for one per two bytes of `s`, and one more
    isize count;
    SnippetOpen open[SNIPPET_DEPTH_MAX];
    i32 depth;
} SnippetParse;

// Keeps a place of tab stop `n`: from `from` in the output to here. Each
// takes two bytes of the snippet at least ($1), which bounds the room needed.
static void take_stop(SnippetParse *p, i64 n, isize from) {
    ASSERT(p->count < p->s.len / 2);
    p->stops[p->count++] = (SnippetStop){n, from, p->out.len};
}

// Keeps a bare place of tab stop `n` at the end of the output, which starts
// with the text of the first earlier place of `n` that has any, so that a
// mirror of a placeholder is selected and replaced with it. Tab stop 0 is
// never a mirror.
static Status take_mirror(SnippetParse *p, i64 n) {
    isize i, from = p->out.len;
    for (i = 0; n > 0 && i < p->count; i++) {
        const SnippetStop *first = &p->stops[i];
        if (first->number != n || first->to == first->from) continue;
        TRY(strbuf_append(&p->out, (Str){strbuf_str(&p->out).ptr + first->from,
                                         first->to - first->from}));
        break;
    }
    take_stop(p, n, from);
    return CX_OK;
}

// The order tab stops are visited in: by number with 0 last, then by place.
static int compare_stops(const void *a, const void *b, void *ctx) {
    const SnippetStop *x = a, *y = b;
    i64 nx = x->number == 0 ? INT64_MAX : x->number, ny = y->number == 0 ? INT64_MAX : y->number;
    (void)ctx;
    if (nx != ny) return nx < ny ? -1 : 1;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    return (x->to > y->to) - (x->to < y->to);
}

// The number at `*at`, moving past it; -1 if there is none. Digits past a
// million are left, which makes what they are in no tab stop.
static i64 read_number(Str s, isize *at) {
    i64 n = -1;
    while (*at < s.len && s.ptr[*at] >= '0' && s.ptr[*at] <= '9' && n < 1000000) {
        n = (n < 0 ? 0 : n * 10) + (s.ptr[*at] - '0');
        (*at)++;
    }
    return n;
}

// The variable name at `*at` ([A-Za-z_][A-Za-z0-9_]*), moving past it; empty
// if there is none.
static Str read_name(Str s, isize *at) {
    isize from = *at;
    while (*at < s.len) {
        u8 c = s.ptr[*at];
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!letter && !(*at > from && c >= '0' && c <= '9')) break;
        (*at)++;
    }
    return (Str){s.ptr + from, *at - from};
}

// One pass over the snippet into p->out, taking the $ at the places in
// `literal` (ascending) as text. Placeholders and defaults still open at the
// end are left in p->open: their $ is text, which a second pass, told of
// them, makes it.
static Status snippet_pass(SnippetParse *p, const isize *literal, isize literal_count) {
    Str s = p->s;
    isize at = 0, next_literal = 0;
    while (at < s.len) {
        isize start = at, kept;
        u8 c = s.ptr[at];
        i64 n;
        Str name;
        if (c == '\\' && at + 1 < s.len &&
            (s.ptr[at + 1] == '$' || s.ptr[at + 1] == '}' || s.ptr[at + 1] == '\\')) {
            TRY(strbuf_append_byte(&p->out, s.ptr[at + 1]));
            at += 2;
            continue;
        }
        if (c == '}' && p->depth > 0) {
            p->depth--;
            if (p->open[p->depth].stop >= 0) {
                take_stop(p, p->open[p->depth].stop, p->open[p->depth].out_start);
            }
            at++;
            continue;
        }
        while (next_literal < literal_count && literal[next_literal] < at) next_literal++;
        if (c != '$' || (next_literal < literal_count && literal[next_literal] == at) ||
            at + 1 == s.len) {
            TRY(strbuf_append_byte(&p->out, c));
            at++;
            continue;
        }
        at++;
        if (s.ptr[at] != '{') {
            n = read_number(s, &at);
            name = n < 0 ? read_name(s, &at) : (Str){0};
            if (n >= 0) {
                TRY(take_mirror(p, n));
            } else if (name.len > 0) {
                TRY(strbuf_append(&p->out, name));
            } else {
                TRY(strbuf_append_byte(&p->out, '$'));
            }
            continue;
        }
        at++;
        n = read_number(s, &at);
        name = n < 0 ? read_name(s, &at) : (Str){0};
        c = at < s.len ? s.ptr[at] : 0;
        if ((n >= 0 || name.len > 0) && c == '}') {
            at++;
            if (n >= 0) {
                TRY(take_mirror(p, n));
            } else {
                TRY(strbuf_append(&p->out, name));
            }
            continue;
        }
        if ((n >= 0 || name.len > 0) && c == ':' && p->depth < SNIPPET_DEPTH_MAX) {
            p->open[p->depth++] = (SnippetOpen){start, p->out.len, n};
            at++;
            continue;
        }
        // A choice: its first, and the rest passed over to the closing "|}".
        kept = p->out.len;
        if (n >= 0 && c == '|') {
            bool first = true;
            for (at++; at < s.len; at++) {
                c = s.ptr[at];
                if (c == '\\' && at + 1 < s.len) {
                    c = s.ptr[++at];
                } else if (c == ',') {
                    first = false;
                    continue;
                } else if (c == '|') {
                    break;
                }
                if (first) TRY(strbuf_append_byte(&p->out, c));
            }
            if (at + 1 < s.len && s.ptr[at + 1] == '}') {
                take_stop(p, n, kept);
                at += 2;
                continue;
            }
            strbuf_truncate(&p->out, kept);
        }
        // A variable transformed: by its name, the transformation passed over.
        if (name.len > 0 && c == '/') {
            while (at < s.len && s.ptr[at] != '}') at += s.ptr[at] == '\\' ? 2 : 1;
            if (at < s.len) {
                TRY(strbuf_append(&p->out, name));
                at++;
                continue;
            }
        }
        TRY(strbuf_append_byte(&p->out, '$'));
        at = start + 1;
    }
    return CX_OK;
}

Status snippet_parse(Arena *a, Str snippet, Snippet *out) {
    SnippetParse p;
    isize literal[SNIPPET_DEPTH_MAX], count, i;
    bool last = false;
    *out = (Snippet){0};
    p.s = snippet;
    p.stops = ARENA_ARRAY(a, SnippetStop, snippet.len / 2 + 1);
    if (!p.stops) return CX_ERR_OOM;
    p.count = 0;
    p.depth = 0;
    strbuf_init(&p.out, a);
    TRY(snippet_pass(&p, NULL, 0));
    if (p.depth > 0) {
        count = p.depth;
        for (i = 0; i < count; i++) literal[i] = p.open[i].start;
        strbuf_clear(&p.out);
        p.count = 0;
        p.depth = 0;
        TRY(snippet_pass(&p, literal, count));
    }
    for (i = 0; i < p.count; i++) last = last || p.stops[i].number == 0;
    if (!last) p.stops[p.count++] = (SnippetStop){0, p.out.len, p.out.len};
    sort_array(p.stops, p.count, sizeof *p.stops, compare_stops, NULL);
    out->text = strbuf_str(&p.out);
    out->stops = p.stops;
    out->count = p.count;
    return CX_OK;
}
