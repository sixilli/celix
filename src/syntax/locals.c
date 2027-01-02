#include "syntax/locals.h"

#include <tree_sitter/api.h>

#include "core/array.h"
#include "core/num.h"
#include "core/sort.h"
#include "core/str.h"
#include "prof/prof.h"
#include "syntax/syntax_internal.h"

// A name longer than this is no name: it is passed over.
#define NAME_BYTES_MAX 256

// Where a definition is seen from: the scope it is in, the one around that,
// or the whole file.
enum { REACH_OWN, REACH_PARENT, REACH_GLOBAL };

typedef struct Def {
    isize from;
    isize to;
    Str name;
    u8 kind;
    u8 reach;
    isize owner; // the scope it belongs to, an index into `scopes`; -1 for the whole file
} Def;

typedef struct Ref {
    isize from;
    isize to;
    Str name;
} Ref;

// What the locals query says of [lo, hi): the scopes that reach into it,
// in order of where they start and then the larger first, each with the
// scope around it (-1 for the whole file); its definitions, by name, owner
// scope, and then by where they are; and the references asked for, in order.
typedef struct Scan {
    isize lo;
    isize hi;
    isize root_from; // the whole file's node
    isize root_to;
    bool whole_root; // true if the whole file was parsed (not a windowed subset)
    SyntaxSpan *scopes;
    isize *parents;
    isize scope_count, scope_cap;
    Def *defs;
    isize def_count, def_cap;
    Ref *refs;
    isize ref_count, ref_cap;
} Scan;

static int compare_scopes(const void *a, const void *b, void *ctx) {
    const SyntaxSpan *x = a, *y = b;
    (void)ctx;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    return x->to > y->to ? -1 : x->to < y->to;
}

static int compare_names(Str x, Str y) {
    int c = memcmp(x.ptr, y.ptr, (usize)num_min(x.len, y.len));
    if (c != 0) return c;
    return x.len < y.len ? -1 : x.len > y.len;
}

static int compare_defs(const void *a, const void *b, void *ctx) {
    const Def *x = a, *y = b;
    int c = compare_names(x->name, y->name);
    (void)ctx;
    if (c != 0) return c;
    if (x->owner != y->owner) return x->owner < y->owner ? -1 : 1;
    return x->from < y->from ? -1 : x->from > y->from;
}

static int compare_refs(const void *a, const void *b, void *ctx) {
    const Ref *x = a, *y = b;
    (void)ctx;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    return x->to < y->to ? -1 : x->to > y->to;
}

static int compare_def_places(const void *a, const void *b, void *ctx) {
    const Def *x = a, *y = b;
    (void)ctx;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    if (x->to != y->to) return x->to < y->to ? -1 : 1;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->reach < y->reach ? -1 : x->reach > y->reach;
}

// The innermost scope of `scan` that holds all of [from, to); -1 for the
// whole file.
static isize innermost(const Scan *scan, isize from, isize to) {
    isize lo = 0, hi = scan->scope_count, k;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (scan->scopes[mid].from <= from) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    // Every scope that starts inside the one wanted and not after `from` is
    // inside it: the one wanted is on the way up from the last of them.
    for (k = lo - 1; k >= 0; k = scan->parents[k]) {
        if (scan->scopes[k].to >= to) break;
    }
    return k;
}

// True if all of scope `k` (-1 for the whole file) was looked at.
static bool complete(const Scan *scan, isize k) {
    isize from = k < 0 ? scan->root_from : scan->scopes[k].from;
    isize to = k < 0 ? scan->root_to : scan->scopes[k].to;
    if (k < 0 && !scan->whole_root) return false;
    return scan->lo <= from && to <= scan->hi;
}

// The contiguous range [out_lo, out_hi) of definitions in `scan` named `name`.
static void defs_for_name(const Scan *scan, Str name, isize *out_lo, isize *out_hi) {
    isize lo = 0, hi = scan->def_count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (compare_names(scan->defs[mid].name, name) < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    *out_lo = lo;
    hi = scan->def_count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (compare_names(scan->defs[mid].name, name) <= 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    *out_hi = lo;
}

// Within the definitions [lo, hi) of one name, the contiguous subrange
// [out_lo, out_hi) whose owner is `owner`.
static void defs_for_owner(const Scan *scan, isize lo, isize hi, isize owner, isize *out_lo,
                           isize *out_hi) {
    isize a = lo, b = hi;
    while (a < b) {
        isize mid = a + (b - a) / 2;
        if (scan->defs[mid].owner < owner) {
            a = mid + 1;
        } else {
            b = mid;
        }
    }
    *out_lo = a;
    b = hi;
    while (a < b) {
        isize mid = a + (b - a) / 2;
        if (scan->defs[mid].owner <= owner) {
            a = mid + 1;
        } else {
            b = mid;
        }
    }
    *out_hi = a;
}

// The definition that the name `name` at [from, to) stands for, an index
// into `scan->defs`; -1 if that is not known.
static isize resolve(const Scan *scan, isize from, isize to, Str name) {
    isize name_lo, name_hi, k = innermost(scan, from, to);
    defs_for_name(scan, name, &name_lo, &name_hi);
    if (name_lo == name_hi) return -1;
    for (;;) {
        isize lo, hi;
        defs_for_owner(scan, name_lo, name_hi, k, &lo, &hi);
        if (lo < hi) {
            isize a = lo, b = hi;
            while (a < b) {
                isize mid = a + (b - a) / 2;
                if (scan->defs[mid].from <= from) {
                    a = mid + 1;
                } else {
                    b = mid;
                }
            }
            return a > lo ? a - 1 : lo;
        }
        if (k < 0 || !complete(scan, k)) return -1;
        k = scan->parents[k];
    }
}

// Runs the locals query over [lo, hi) of the document's tree into `out`, in
// `a`: every scope that reaches into that text, every definition in it, and
// the references that overlap [ref_from, ref_to); with `name` not empty, only
// the definitions and references of that name. A reference that is also a
// definition is a definition. Then works out where each scope is and where
// each definition belongs.
static Status scan(Syntax *s, Arena *a, Rope text, isize lo, isize hi, isize ref_from,
                   isize ref_to, Str name, Scan *out) {
    const Language *language = s->language;
    TSNode root = ts_tree_root_node(s->tree);
    TSQueryMatch match;
    Status st = CX_OK;
    isize *stack, depth = 0, next, i, k;

    *out = (Scan){0};
    out->lo = lo;
    out->hi = hi;
    out->root_from = s->windowed ? 0 : (isize)ts_node_start_byte(root);
    out->root_to = s->windowed ? text.len : (isize)ts_node_end_byte(root);
    out->whole_root = !s->windowed || (s->win_count == 1 && s->win_spans[0].from == 0 &&
                                       s->win_spans[0].to >= text.len);
    if (!s->cursor) {
        s->cursor = ts_query_cursor_new();
        if (!s->cursor) return CX_ERR_OOM;
    }
    PROF_ZONE("locals");
    ts_query_cursor_set_byte_range(s->cursor, (u32)lo, (u32)hi);
    ts_query_cursor_exec(s->cursor, language->locals, root);
    while (st == CX_OK && ts_query_cursor_next_match(s->cursor, &match)) {
        const LanguageLocalPattern *pattern = &language->local_patterns[match.pattern_index];
        u16 c;
        if (!syntax_predicates_hold(&language->local_predicates[match.pattern_index], &match, a,
                                    text)) {
            continue;
        }
        for (c = 0; c < match.capture_count && st == CX_OK; c++) {
            TSQueryCapture capture = match.captures[c];
            u8 kind = language->local_capture[capture.index];
            isize from = (isize)ts_node_start_byte(capture.node);
            isize to = num_min((isize)ts_node_end_byte(capture.node), text.len);
            Str named = name;
            u8 buf[NAME_BYTES_MAX];

            if (kind == LANGUAGE_LOCAL_SCOPE) {
                SyntaxSpan scope = {from, to};
                if (ts_node_eq(capture.node, root) ||
                    (from == out->root_from && to == out->root_to)) {
                    continue;
                }
                st = array_push_raw(a, &out->scopes, &out->scope_count, &out->scope_cap, &scope,
                                    sizeof scope);
                continue;
            }
            if (kind == LANGUAGE_LOCAL_NONE ||
                (kind == LANGUAGE_LOCAL_REFERENCE && (from >= ref_to || to <= ref_from)) ||
                to <= from || to - from > NAME_BYTES_MAX ||
                (name.len > 0 && to - from != name.len)) {
                continue;
            }
            rope_copy(text, from, to, buf);
            if (name.len > 0 && memcmp(buf, name.ptr, (usize)name.len) != 0) continue;
            if (name.len == 0) {
                u8 *copy = arena_push(a, (usize)(to - from), 1);
                if (!copy) {
                    st = CX_ERR_OOM;
                    continue;
                }
                memcpy(copy, buf, (usize)(to - from));
                named = (Str){copy, to - from};
            }
            if (kind == LANGUAGE_LOCAL_REFERENCE) {
                Ref ref = {from, to, named};
                st = array_push_raw(a, &out->refs, &out->ref_count, &out->ref_cap, &ref,
                                    sizeof ref);
            } else {
                Def def = {from, to, named, kind, REACH_OWN, -1};
                if (pattern->parent & (1U << kind)) def.reach = REACH_PARENT;
                if (pattern->global & (1U << kind)) def.reach = REACH_GLOBAL;
                st = array_push_raw(a, &out->defs, &out->def_count, &out->def_cap, &def,
                                    sizeof def);
            }
        }
    }
    PROF_ZONE_END();
    TRY(st);

    // The scopes in order, each once, and the one around each: the nearest
    // before it that holds it.
    sort_array(out->scopes, out->scope_count, sizeof *out->scopes, compare_scopes, NULL);
    for (i = 0, k = 0; i < out->scope_count; i++) {
        if (k > 0 && out->scopes[k - 1].from == out->scopes[i].from &&
            out->scopes[k - 1].to == out->scopes[i].to) {
            continue;
        }
        out->scopes[k++] = out->scopes[i];
    }
    out->scope_count = k;
    out->parents = ARENA_ARRAY(a, isize, out->scope_count + 1);
    stack = ARENA_ARRAY(a, isize, out->scope_count + 1);
    if (!out->parents || !stack) return CX_ERR_OOM;
    for (i = 0; i < out->scope_count; i++) {
        while (depth > 0 && out->scopes[stack[depth - 1]].to < out->scopes[i].to) depth--;
        out->parents[i] = depth > 0 ? stack[depth - 1] : -1;
        stack[depth++] = i;
    }

    // Each name once, as each pattern that captures it may; and one captured
    // both ways is a definition.
    sort_array(out->refs, out->ref_count, sizeof *out->refs, compare_refs, NULL);
    sort_array(out->defs, out->def_count, sizeof *out->defs, compare_def_places, NULL);
    for (i = 0, k = 0; i < out->def_count; i++) {
        if (k == 0 || compare_def_places(&out->defs[k - 1], &out->defs[i], NULL) != 0) {
            out->defs[k++] = out->defs[i];
        }
    }
    out->def_count = k;
    for (i = 0, k = 0, next = 0; i < out->ref_count; i++) {
        const Ref *ref = &out->refs[i];
        bool skip = k > 0 && compare_refs(&out->refs[k - 1], ref, NULL) == 0;
        isize d;
        while (next < out->def_count && out->defs[next].from < ref->from) next++;
        for (d = next; d < out->def_count && out->defs[d].from == ref->from; d++) {
            skip = skip || out->defs[d].to == ref->to;
        }
        if (!skip) out->refs[k++] = *ref;
    }
    out->ref_count = k;

    for (i = 0; i < out->def_count; i++) {
        Def *def = &out->defs[i];
        def->owner = innermost(out, def->from, def->to);
        if (def->reach == REACH_GLOBAL) {
            def->owner = -1;
        } else if (def->reach == REACH_PARENT && def->owner >= 0) {
            def->owner = out->parents[def->owner];
        }
    }
    sort_array(out->defs, out->def_count, sizeof *out->defs, compare_defs, NULL);
    return CX_OK;
}

// The text looked at for the names in [from, to): the largest node of no
// more than `reach` bytes around its first byte, the same around its last,
// and what is between. Every scope inside it is looked at whole.
static void window_around(const Syntax *s, Rope text, isize from, isize to, isize reach,
                          isize *out_lo, isize *out_hi) {
    TSNode root = ts_tree_root_node(s->tree);
    isize ends[2] = {from, num_max(to - 1, from)}, e;
    *out_lo = from;
    *out_hi = to;
    for (e = 0; e < 2; e++) {
        SyntaxSpan win = {0, text.len};
        TSNode node;
        if (s->windowed) {
            isize k;
            bool in_win = false;
            for (k = 0; k < s->win_count; k++) {
                if (s->win_spans[k].from <= ends[e] && ends[e] < s->win_spans[k].to) {
                    win = s->win_spans[k];
                    in_win = true;
                    break;
                }
            }
            if (!in_win) continue;
        }
        node = ts_node_descendant_for_byte_range(root, (u32)ends[e], (u32)ends[e] + 1);
        for (; !ts_node_is_null(node); node = ts_node_parent(node)) {
            isize start = (isize)ts_node_start_byte(node), end = (isize)ts_node_end_byte(node);
            if (end - start > reach || (s->windowed && (start < win.from || end > win.to))) break;
            *out_lo = num_min(*out_lo, start);
            *out_hi = num_min(num_max(*out_hi, end), text.len);
        }
    }
}

// The name at `pos`, as the locals query has it: a definition there, else a
// reference. False, with `*out` empty, if there is neither, or no tree up to
// date and query to ask.
static Status name_at(Syntax *s, Arena *a, Rope text, isize pos, bool *out_def, Ref *out) {
    Scan probe;
    isize i;
    *out_def = false;
    *out = (Ref){0};
    if (!syntax_is_current(s) || !s->language->locals || pos < 0 || pos >= text.len ||
        !syntax_covers(s, pos, pos + 1)) {
        return CX_OK;
    }
    TRY(scan(s, a, text, pos, pos + 1, pos, pos + 1, (Str){0}, &probe));
    for (i = 0; i < probe.def_count; i++) {
        const Def *d = &probe.defs[i];
        if (d->from <= pos && pos < d->to && (!*out_def || d->to - d->from < out->to - out->from)) {
            *out = (Ref){d->from, d->to, d->name};
            *out_def = true;
        }
    }
    for (i = 0; i < probe.ref_count && !*out_def; i++) {
        const Ref *r = &probe.refs[i];
        if (out->name.len == 0 || r->to - r->from < out->to - out->from) *out = *r;
    }
    return CX_OK;
}

// Where the definition `at` is in `scan`; -1 if it is not there.
static isize def_at(const Scan *scan, const Ref *at) {
    isize lo, hi, i;
    defs_for_name(scan, at->name, &lo, &hi);
    for (i = lo; i < hi; i++) {
        if (scan->defs[i].from == at->from && scan->defs[i].to == at->to) return i;
    }
    return -1;
}

Status locals_definition(Syntax *s, Arena *a, Rope text, isize pos, bool *out_found,
                         SyntaxSpan *out) {
    Ref at;
    Scan found;
    bool on_def;
    isize lo, hi, d;

    *out_found = false;
    *out = (SyntaxSpan){0};
    TRY(name_at(s, a, text, pos, &on_def, &at));
    if (at.name.len == 0) return CX_OK;
    if (on_def) {
        *out = (SyntaxSpan){at.from, at.to};
        *out_found = true;
        return CX_OK;
    }
    window_around(s, text, at.from, at.to, LOCALS_REACH, &lo, &hi);
    TRY(scan(s, a, text, lo, hi, at.from, at.to, at.name, &found));
    d = resolve(&found, at.from, at.to, at.name);
    if (d < 0) return CX_OK;
    *out = (SyntaxSpan){found.defs[d].from, found.defs[d].to};
    *out_found = true;
    return CX_OK;
}

Status locals_references(Syntax *s, Arena *a, Rope text, isize pos, SyntaxSpan **out_spans,
                         isize *out_count) {
    Ref at;
    Scan found;
    SyntaxSpan *spans;
    bool on_def;
    isize lo, hi, d, owner, def_lo, def_hi, i, r = 0, n = 0;

    *out_spans = NULL;
    *out_count = 0;
    TRY(name_at(s, a, text, pos, &on_def, &at));
    if (at.name.len == 0) return CX_OK;
    window_around(s, text, at.from, at.to, LOCALS_REACH, &lo, &hi);
    TRY(scan(s, a, text, lo, hi, lo, hi, at.name, &found));
    d = on_def ? def_at(&found, &at) : resolve(&found, at.from, at.to, at.name);
    if (d < 0) return CX_OK;
    owner = found.defs[d].owner;
    if (!complete(&found, owner)) return CX_OK;
    spans = ARENA_ARRAY(a, SyntaxSpan, found.def_count + found.ref_count + 1);
    if (!spans) return CX_ERR_OOM;
    defs_for_owner(&found, 0, found.def_count, owner, &def_lo, &def_hi);
    // The definitions in `owner` are in order (they have one name and one
    // owner), as are the references: the two are merged.
    for (i = def_lo; i <= def_hi; i++) {
        bool last = i == def_hi;
        for (; r < found.ref_count && (last || found.refs[r].from < found.defs[i].from); r++) {
            const Ref *ref = &found.refs[r];
            isize to = resolve(&found, ref->from, ref->to, ref->name);
            if (to >= 0 && found.defs[to].owner == owner) {
                spans[n++] = (SyntaxSpan){ref->from, ref->to};
            }
        }
        // A name defined as two kinds at once is one place.
        if (!last && (n == 0 || spans[n - 1].from != found.defs[i].from)) {
            spans[n++] = (SyntaxSpan){found.defs[i].from, found.defs[i].to};
        }
    }
    *out_spans = spans;
    *out_count = n;
    return CX_OK;
}

Status locals_uses(Syntax *s, Arena *a, Rope text, isize from, isize to, LocalsUse **out_uses,
                   isize *out_count) {
    Scan found;
    LocalsUse *uses;
    isize lo, hi, i, n = 0;

    *out_uses = NULL;
    *out_count = 0;
    ASSERT(0 <= from && from <= to && to <= text.len);
    if (!s->tree || !s->language || !s->language->locals || !syntax_overlaps(s, from, to)) {
        return CX_OK;
    }
    window_around(s, text, from, to, LOCALS_HIGHLIGHT_REACH, &lo, &hi);
    TRY(scan(s, a, text, lo, hi, from, to, (Str){0}, &found));
    uses = ARENA_ARRAY(a, LocalsUse, found.ref_count + 1);
    if (!uses) return CX_ERR_OOM;
    for (i = 0; i < found.ref_count; i++) {
        const Ref *ref = &found.refs[i];
        isize d = resolve(&found, ref->from, ref->to, ref->name);
        if (d >= 0) {
            uses[n++] = (LocalsUse){ref->from, ref->to, (LanguageLocal)found.defs[d].kind};
        }
    }
    *out_uses = uses;
    *out_count = n;
    return CX_OK;
}
