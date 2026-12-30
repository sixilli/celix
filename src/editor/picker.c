#include "editor/picker.h"

#include "core/array.h"
#include "core/fuzzy.h"
#include "core/glob.h"
#include "core/grapheme.h"
#include "core/regex.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"

// The rows that are not the list: top border, query, rule, bottom border.
#define PICKER_FRAME_ROWS 4
// How many words a query may have; further words are ignored.
#define PICKER_MAX_TERMS 8
// A list of matches up to this long is sorted whole; of a longer one, the
// best PICKER_SORT_TOP are (see put_in_order).
#define PICKER_SORT_ALL 20000
#define PICKER_SORT_TOP 2000
// Drawn in place of what an item is cut by at its start.
#define PICKER_ELLIPSIS "\xE2\x80\xA6"
// A worker asks whether it has been cancelled once in this many items, plus one.
#define PICKER_CANCEL_MASK 255
// Cells between two columns.
#define PICKER_COLUMN_GAP 2
// A field wider than this is measured as this wide: columns are never laid
// out wider than a screen.
#define PICKER_FIELD_WIDTH_MAX 1000

// A word of a query, and the column it is to be found in: -1 for any of
// those that filter.
typedef struct QueryTerm {
    Str text;
    isize column;
    bool is_glob;
} QueryTerm;

typedef struct Query {
    QueryTerm terms[PICKER_MAX_TERMS];
    isize count;
} Query;

Status picker_begin(Picker *p, const char *title, PickerAcceptFn accept) {
    Arena arena, match_arena, work_arena, background_arena;
    PickerBackground *background = p->background;
    u64 generation = p->generation + 1;
    if (!p->arena.base) TRY(arena_init(&p->arena, GB(1)));
    if (!p->match_arena.base) TRY(arena_init(&p->match_arena, MB(256)));
    if (!p->work_arena.base) TRY(arena_init(&p->work_arena, MB(256)));
    // A job still matching the old items has nothing more to do.
    if (background && background->running) job_cancel(background->job);
    arena = p->arena;
    match_arena = p->match_arena;
    work_arena = p->work_arena;
    background_arena = p->background_arena;
    arena_reset(&arena);
    arena_reset(&match_arena);
    *p = (Picker){.arena = arena,
                  .match_arena = match_arena,
                  .work_arena = work_arena,
                  .generation = generation,
                  .background_arena = background_arena,
                  .background = background};
    p->title = title;
    p->accept = accept;
    p->filtered_len = -1;
    line_edit_init(&p->query, p->query_buf, PICKER_QUERY_MAX);
    return CX_OK;
}

void picker_set_columns(Picker *p, const PickerColumn *columns, isize count) {
    isize c;
    ASSERT(p->count == 0 && count > 0 && count <= PICKER_COLUMNS_MAX);
    memcpy(p->columns, columns, (usize)count * sizeof columns[0]);
    p->column_count = count;
    // A column is at least as wide as its heading.
    for (c = 0; c < count; c++) {
        p->column_width[0][c] = (i32)strlen(columns[c].name);
        p->column_width[1][c] = p->column_width[0][c];
    }
}

void picker_destroy(Picker *p) {
    ASSERT(!picker_running(p));
    if (p->background && p->background->work.base) arena_destroy(&p->background->work);
    if (p->arena.base) arena_destroy(&p->arena);
    if (p->match_arena.base) arena_destroy(&p->match_arena);
    if (p->work_arena.base) arena_destroy(&p->work_arena);
    if (p->background_arena.base) arena_destroy(&p->background_arena);
    *p = (Picker){0};
}

void picker_clear_items(Picker *p) {
    if (picker_running(p)) job_cancel(p->background->job);
    arena_reset(&p->arena);
    arena_reset(&p->match_arena);
    p->items = NULL;
    p->count = 0;
    p->cap = 0;
    p->note = (Str){0};
    p->marked_count = 0;
    p->matches = NULL;
    p->match_count = 0;
    p->match_cap = 0;
    p->selected = 0;
    p->top = 0;
    p->filtered_len = -1;
    p->filtered_count = 0;
    p->generation++;
}

Status picker_add(Picker *p, Str text, i64 data) {
    PickerItem item = {{0}, data, false};
    TRY(str_copy(&p->arena, text, &item.text));
    return array_push_raw(&p->arena, &p->items, &p->count, &p->cap, &item, sizeof item);
}

Status picker_add_fields(Picker *p, const Str *fields, i64 data) {
    PickerItem item = {{0}, data, false};
    isize len = p->column_count - 1, at = 0, c, k;
    u8 *text;
    ASSERT(p->column_count > 0);
    for (c = 0; c < p->column_count; c++) len += fields[c].len;
    text = arena_push(&p->arena, (usize)len, 1);
    if (!text) return CX_ERR_OOM;
    for (c = 0; c < p->column_count; c++) {
        isize start = at, wide;
        if (c > 0) {
            text[at++] = PICKER_FIELD_SEP;
            start = at;
        }
        for (k = 0; k < fields[c].len; k++) {
            u8 b = fields[c].ptr[k];
            text[at++] = b < ' ' || b == 0x7F ? (u8)' ' : b;
        }
        for (wide = 0; wide < 2; wide++) {
            isize width = grapheme_str_width((Str){text + start, at - start}, wide == 1);
            if (width > PICKER_FIELD_WIDTH_MAX) width = PICKER_FIELD_WIDTH_MAX;
            if (width > p->column_width[wide][c]) p->column_width[wide][c] = (i32)width;
        }
    }
    item.text = (Str){text, len};
    return array_push_raw(&p->arena, &p->items, &p->count, &p->cap, &item, sizeof item);
}

// The first `count` (at least one) fields of `text` into `out`. Returns how
// many there were.
static isize split_fields(Str text, isize count, Str *out) {
    isize n = 0, start = 0, i;
    if (count <= 1) {
        out[0] = text;
        return 1;
    }
    for (i = 0; i <= text.len && n < count; i++) {
        if (i == text.len || text.ptr[i] == PICKER_FIELD_SEP) {
            out[n++] = (Str){text.ptr + start, i - start};
            start = i + 1;
        }
    }
    return n;
}

Str picker_item_field(const PickerItem *item, isize column) {
    Str fields[PICKER_COLUMNS_MAX];
    isize count = split_fields(item->text, PICKER_COLUMNS_MAX, fields);
    return column < count ? fields[column] : (Str){0};
}

Status picker_set_note(Picker *p, Str note) {
    return str_copy(&p->arena, note, &p->note);
}

void picker_set_external_needle(Picker *p, Str needle) {
    isize len = needle.len > PICKER_QUERY_MAX ? PICKER_QUERY_MAX : needle.len;
    if (len < 0) len = 0;
    if (len > 0) memcpy(p->external_needle, needle.ptr, (usize)len);
    p->external_needle_len = len;
}

// The words of a query, each with the column it is to be found in. A word
// `%name` sends the words after it to the first column whose name starts
// with `name`, if there is one; otherwise it is an ordinary word, as is a
// `%` alone.
static void parse_query(const u8 *query, isize len, const PickerColumn *columns,
                        isize column_count, bool glob_terms, Query *out) {
    Str text = {query, len};
    isize at = 0, column = -1, c;
    out->count = 0;
    while (out->count < PICKER_MAX_TERMS) {
        Str word = str_next_word(text, &at);
        if (word.len == 0) break;
        if (word.len > 1 && word.ptr[0] == '%') {
            Str name = {word.ptr + 1, word.len - 1};
            for (c = 0; c < column_count; c++) {
                if (str_starts_with(str_from_cstr(columns[c].name), name)) break;
            }
            if (c < column_count) {
                column = c;
                continue;
            }
        }
        out->terms[out->count++] = (QueryTerm){word, column, glob_terms && glob_is_pattern(word)};
    }
}

static bool query_has_glob(Str text, const PickerColumn *columns, isize column_count) {
    Query q;
    isize t;
    parse_query(text.ptr, text.len, columns, column_count, true, &q);
    for (t = 0; t < q.count; t++) {
        if (q.terms[t].is_glob) return true;
    }
    return false;
}

// True if `term` matches one of the fields it is to be looked for in, with
// the best score and the field that has it.
static bool score_term(const QueryTerm *term, const Str *fields, isize field_count,
                       const PickerColumn *columns, isize column_count, i32 *out_score,
                       isize *out_field) {
    isize f;
    i32 score = 0;
    *out_score = 0;
    *out_field = -1;
    for (f = 0; f < field_count; f++) {
        bool looked_in = term->column >= 0 ? f == term->column
                                           : column_count == 0 || columns[f].filter;
        bool matched;
        if (!looked_in) continue;
        matched = term->is_glob ? glob_match_path(term->text, fields[f], &score, NULL)
                                : fuzzy_score(term->text, fields[f], &score);
        if (!matched) continue;
        if (*out_field < 0 || score > *out_score) {
            *out_score = score;
            *out_field = f;
        }
    }
    return *out_field >= 0;
}

// True if `item` matches every term, with the sum of the scores.
static bool score_item(const PickerItem *item, const PickerPass *pass, const Query *q,
                       i32 *out_score) {
    Str fields[PICKER_COLUMNS_MAX];
    isize field_count = split_fields(item->text, pass->column_count > 0 ? pass->column_count : 1,
                                     fields);
    i64 total = 0;
    isize t, field = 0;
    i32 score = 0;
    *out_score = 0;
    for (t = 0; t < q->count; t++) {
        if (!score_term(&q->terms[t], fields, field_count, pass->columns, pass->column_count,
                        &score, &field)) {
            return false;
        }
        total += score;
    }
    if (total < INT32_MIN / 2) total = INT32_MIN / 2;
    *out_score = (i32)total;
    return true;
}

// Best score first; among equals, the order the items were added in.
static int by_score(const void *a, const void *b, void *ctx) {
    const PickerMatch *x = a, *y = b;
    (void)ctx;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    return x->item < y->item ? -1 : x->item > y->item;
}

// Puts a list of matches in order. A list too long to sort in a frame has
// its best PICKER_SORT_TOP put first, in order, and the rest left after
// them as they came: nobody reads that far down, and whoever types
// another letter gets a shorter list. Uses `scratch`, which is left with
// what was needed in it.
static Status put_in_order(Arena *scratch, PickerMatch *matches, isize count) {
    i32 *heap; // the PICKER_SORT_TOP best scores met so far, the least of them first
    PickerMatch *rest;
    isize heap_len = 0, top = 0, rest_len = 0, i;
    i32 least;

    if (count <= PICKER_SORT_ALL) {
        sort_array(matches, count, sizeof matches[0], by_score, NULL);
        return CX_OK;
    }
    heap = ARENA_ARRAY(scratch, i32, PICKER_SORT_TOP);
    rest = ARENA_ARRAY(scratch, PickerMatch, count);
    if (!heap || !rest) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        i32 score = matches[i].score;
        isize at;
        if (heap_len < PICKER_SORT_TOP) {
            // Onto the end, and up to where it belongs.
            at = heap_len++;
            while (at > 0 && heap[(at - 1) / 2] > score) {
                heap[at] = heap[(at - 1) / 2];
                at = (at - 1) / 2;
            }
            heap[at] = score;
        } else if (score > heap[0]) {
            // In place of the least, and down to where it belongs.
            at = 0;
            for (;;) {
                isize child = 2 * at + 1;
                if (child >= heap_len) break;
                if (child + 1 < heap_len && heap[child + 1] < heap[child]) child++;
                if (heap[child] >= score) break;
                heap[at] = heap[child];
                at = child;
            }
            heap[at] = score;
        }
    }
    // Everything scoring at least as well as the least of the best goes
    // to the front (ties may make that a few more than PICKER_SORT_TOP).
    least = heap[0];
    for (i = 0; i < count; i++) {
        if (matches[i].score >= least) {
            matches[top++] = matches[i];
        } else {
            rest[rest_len++] = matches[i];
        }
    }
    memcpy(matches + top, rest, (usize)rest_len * sizeof rest[0]);
    sort_array(matches, top, sizeof matches[0], by_score, NULL);
    return CX_OK;
}

bool picker_is_matching(const Picker *p) {
    return p->filtered_len != p->query.len || p->filtered_count != p->count ||
           (p->query.len != 0 && memcmp(p->filtered, p->query.buf, (usize)p->query.len) != 0);
}

// What bringing the matches up to date takes, for the query as it now is.
static void plan_pass(const Picker *p, PickerPass *out) {
    Str query = line_edit_text(&p->query);
    Str filtered = {p->filtered, p->filtered_len > 0 ? p->filtered_len : 0};
    // If the query only grew, whatever matches it matched before: each of
    // its words is an old word, an old word with more on the end, or new.
    // So the old matches, and the items that have come since, are all that
    // need looking at. The exceptions are a `%` alone at the end (which may
    // grow into a column name) and a glob query (appending to `*.g` to make
    // `*.go` matches a different set of files).
    bool same = p->filtered_len >= 0 && str_eq(query, filtered);
    bool narrowing = same || (p->filtered_len >= 0 && str_starts_with(query, filtered) &&
                              !(filtered.len > 0 && filtered.ptr[filtered.len - 1] == '%') &&
                              !(p->glob_terms &&
                                (query_has_glob(query, p->columns, p->column_count) ||
                                 query_has_glob(filtered, p->columns, p->column_count))));
    out->items = p->items;
    memcpy(out->columns, p->columns, sizeof out->columns);
    out->column_count = p->column_count;
    memcpy(out->query, query.ptr, (usize)query.len);
    out->query_len = query.len;
    out->same_query = same;
    out->external_query = p->external_query;
    out->glob_terms = p->glob_terms;
    out->old = narrowing ? p->matches : NULL;
    out->old_count = narrowing ? p->match_count : 0;
    out->from = narrowing ? p->filtered_count : 0;
    out->to = p->count;
}

// Makes the list of matches of `pass` in `arena`, put in order. `job`, if
// not NULL, is the job this runs in: if it is cancelled part of the way,
// this stops with CX_ERR_CANCELLED.
static Status run_pass(const PickerPass *pass, Arena *arena, Job *job, PickerMatch **out,
                       isize *out_count) {
    Query q;
    PickerMatch *list;
    isize n = 0, looked_at = 0, i;
    i32 score = 0;

    *out = NULL;
    *out_count = 0;
    if (pass->external_query) {
        list = ARENA_ARRAY(arena, PickerMatch, pass->to > 0 ? pass->to : 1);
        if (!list) return CX_ERR_OOM;
        for (i = 0; i < pass->to; i++) {
            list[n++] = (PickerMatch){(i32)i, 0};
            if (job && (++looked_at & PICKER_CANCEL_MASK) == 0 && job_is_cancelled(job)) {
                return CX_ERR_CANCELLED;
            }
        }
        *out = list;
        *out_count = n;
        return CX_OK;
    }
    parse_query(pass->query, pass->query_len, pass->columns, pass->column_count, pass->glob_terms,
                &q);
    list = ARENA_ARRAY(arena, PickerMatch, pass->old_count + pass->to - pass->from);
    if (!list) return CX_ERR_OOM;
    for (i = 0; i < pass->old_count; i++) {
        PickerMatch old = pass->old[i];
        if (pass->same_query) {
            list[n++] = old;
        } else if (score_item(&pass->items[old.item], pass, &q, &score)) {
            list[n++] = (PickerMatch){old.item, score};
        }
        if (job && (++looked_at & PICKER_CANCEL_MASK) == 0 && job_is_cancelled(job)) {
            return CX_ERR_CANCELLED;
        }
    }
    for (i = pass->from; i < pass->to; i++) {
        if (score_item(&pass->items[i], pass, &q, &score)) list[n++] = (PickerMatch){(i32)i, score};
        if (job && (++looked_at & PICKER_CANCEL_MASK) == 0 && job_is_cancelled(job)) {
            return CX_ERR_CANCELLED;
        }
    }
    // With nothing typed everything matches equally, in the order given.
    if (q.count > 0) TRY(put_in_order(arena, list, n));
    *out = list;
    *out_count = n;
    return CX_OK;
}

// `list`, made in the work arena for `pass`, takes the place of the matches.
// The item selected stays selected when only new items have come;
// otherwise the first match is.
static void take_matches(Picker *p, const PickerPass *pass, PickerMatch *list, isize count) {
    i32 keep = pass->same_query && p->match_count > 0 ? p->matches[p->selected].item : -1;
    Arena arena = p->match_arena;
    isize i;

    p->match_arena = p->work_arena;
    p->work_arena = arena;
    p->matches = list;
    p->match_count = count;
    p->match_cap = count;
    memcpy(p->filtered, pass->query, (usize)pass->query_len);
    p->filtered_len = pass->query_len;
    p->filtered_count = pass->to;
    p->selected = 0;
    if (keep < 0) {
        p->top = 0;
        return;
    }
    // The order may have changed under the selection: find it again.
    for (i = 0; i < count; i++) {
        if (list[i].item == keep) p->selected = i;
    }
}

Status picker_filter(Picker *p) {
    PickerPass pass;
    PickerMatch *list;
    isize count;
    if (!picker_is_matching(p)) return CX_OK;
    plan_pass(p, &pass);
    arena_reset(&p->work_arena);
    TRY(run_pass(&pass, &p->work_arena, NULL, &list, &count));
    take_matches(p, &pass, list, count);
    return CX_OK;
}

// --- In the background ----------------------------------------------------------

// On a worker: the pass, over the copy of the items, into the job's arena.
static void match_in_background(Job *job, void *user) {
    PickerBackground *bg = user;
    bg->status = run_pass(&bg->pass, &bg->work, job, &bg->out, &bg->out_count);
}

// On the main thread: the matches are taken in if they are for the items
// and query there are now, and newer than the matches in use.
static void background_done(void *user, bool cancelled) {
    PickerBackground *bg = user;
    Picker *p = bg->picker;
    const PickerPass *pass = &bg->pass;
    usize len = (usize)pass->query_len;
    bool wanted = !cancelled && bg->status == CX_OK && bg->generation == p->generation &&
                  pass->query_len == p->query.len && memcmp(pass->query, p->query.buf, len) == 0 &&
                  (p->filtered_len != pass->query_len || memcmp(p->filtered, pass->query, len) != 0 ||
                   p->filtered_count < pass->to);

    bg->running = false;
    bg->job = NULL;
    if (!cancelled && bg->status != CX_OK && bg->status != CX_ERR_CANCELLED) {
        bg->failed = bg->status;
    }
    if (wanted) {
        PickerMatch *list;
        arena_reset(&p->work_arena);
        list = ARENA_ARRAY(&p->work_arena, PickerMatch, bg->out_count);
        if (list) {
            memcpy(list, bg->out, (usize)bg->out_count * sizeof list[0]);
            take_matches(p, pass, list, bg->out_count);
        } else {
            bg->failed = CX_ERR_OOM;
        }
    }
    if (bg->wake) bg->wake(bg->wake_user);
}

// Brings the copy of the items up to date and starts a job on `pass`.
static Status start_background(Picker *p, const PickerPass *pass, Loop *loop, PickerWakeFn wake,
                               void *user) {
    PickerBackground *bg = p->background;
    PickerMatch *old = NULL;
    isize i;

    if (!bg) {
        if (!p->background_arena.base) TRY(arena_init(&p->background_arena, GB(1)));
        bg = ARENA_NEW(&p->background_arena, PickerBackground);
        if (!bg) return CX_ERR_OOM;
        bg->picker = p;
        bg->generation = p->generation;
        bg->mirror_start = p->background_arena.used;
        p->background = bg;
    }
    if (!bg->work.base) TRY(arena_init(&bg->work, MB(256)));
    if (bg->generation != p->generation) {
        arena_rewind((ArenaMark){&p->background_arena, bg->mirror_start});
        bg->mirror = NULL;
        bg->mirror_count = 0;
        bg->mirror_cap = 0;
        bg->generation = p->generation;
    }
    TRY(array_reserve_raw(&p->background_arena, &bg->mirror, bg->mirror_count, &bg->mirror_cap,
                          p->count, sizeof bg->mirror[0]));
    for (i = bg->mirror_count; i < p->count; i++) {
        PickerItem *copy = &bg->mirror[i];
        *copy = (PickerItem){{0}, p->items[i].data, false};
        TRY(str_copy(&p->background_arena, p->items[i].text, &copy->text));
        bg->mirror_count = i + 1;
    }

    arena_reset(&bg->work);
    if (pass->old_count > 0) {
        old = ARENA_ARRAY(&bg->work, PickerMatch, pass->old_count);
        if (!old) return CX_ERR_OOM;
        memcpy(old, pass->old, (usize)pass->old_count * sizeof old[0]);
    }
    bg->pass = *pass;
    bg->pass.items = bg->mirror;
    bg->pass.old = old;
    bg->out = NULL;
    bg->out_count = 0;
    bg->status = CX_OK;
    bg->wake = wake;
    bg->wake_user = user;
    TRY(job_start(loop, match_in_background, background_done, bg, &bg->job, NULL));
    bg->running = true;
    return CX_OK;
}

Status picker_filter_soon(Picker *p, Loop *loop, PickerWakeFn wake, void *user) {
    PickerBackground *bg = p->background;
    PickerPass pass;
    Status failed;

    if (bg && bg->failed != CX_OK) {
        failed = bg->failed;
        bg->failed = CX_OK;
        return failed;
    }
    if (!picker_is_matching(p)) return CX_OK;
    if (bg && bg->running) {
        // Let it finish if what it is doing is still wanted, if not for all
        // the items there are now: those are looked at next.
        bg->wake = wake;
        bg->wake_user = user;
        if (bg->generation != p->generation || bg->pass.query_len != p->query.len ||
            memcmp(bg->pass.query, p->query.buf, (usize)p->query.len) != 0) {
            job_cancel(bg->job);
        }
        return CX_OK;
    }
    plan_pass(p, &pass);
    if (pass.old_count + pass.to - pass.from < PICKER_BACKGROUND_MIN) return picker_filter(p);
    return start_background(p, &pass, loop, wake, user);
}

void picker_stop(Picker *p) {
    if (!picker_running(p)) return;
    p->background->wake = NULL;
    job_cancel(p->background->job);
}

bool picker_running(const Picker *p) {
    return p->background && p->background->running;
}

void picker_move(Picker *p, isize by) {
    isize next;
    p->navigated = true;
    if (p->match_count == 0) return;
    next = p->selected + by;
    if (by == 1 || by == -1) {
        next = (next + p->match_count) % p->match_count;
    } else {
        if (next < 0) next = 0;
        if (next >= p->match_count) next = p->match_count - 1;
    }
    p->selected = next;
}

const PickerItem *picker_selected(const Picker *p) {
    if (p->match_count == 0) return NULL;
    return &p->items[p->matches[p->selected].item];
}

void picker_toggle_mark(Picker *p) {
    PickerItem *item;
    p->navigated = true;
    if (p->match_count == 0) return;
    item = &p->items[p->matches[p->selected].item];
    item->marked = !item->marked;
    p->marked_count += item->marked ? 1 : -1;
}

void picker_mark_all(Picker *p) {
    bool mark = false;
    isize i;
    p->navigated = true;
    for (i = 0; i < p->match_count && !mark; i++) mark = !p->items[p->matches[i].item].marked;
    for (i = 0; i < p->match_count; i++) {
        PickerItem *item = &p->items[p->matches[i].item];
        if (item->marked != mark) p->marked_count += mark ? 1 : -1;
        item->marked = mark;
    }
}

isize picker_list_rows(const Picker *p, i32 height) {
    isize rows = height - PICKER_FRAME_ROWS - (p->column_count > 0 ? 1 : 0);
    return rows > 0 ? rows : 0;
}

// --- Drawing -------------------------------------------------------------------

// The width of each column in a list `width` wide: each as wide as its
// widest field if they all fit, and if not, the narrow ones so and the rest
// an even share of what is left. The last column has whatever remains.
static void lay_out_columns(const Picker *p, i32 width, bool ambiguous_wide,
                            i32 out[PICKER_COLUMNS_MAX]) {
    const i32 *column_width = p->column_width[ambiguous_wide ? 1 : 0];
    isize n = p->column_count, left = n, c;
    i32 room = width - (i32)(n - 1) * PICKER_COLUMN_GAP, share, used = 0;
    bool placed[PICKER_COLUMNS_MAX] = {false};
    bool again = true;

    if (room < 0) room = 0;
    share = room;
    while (again && left > 0) {
        again = false;
        share = (room - used) / (i32)left;
        for (c = 0; c < n; c++) {
            if (placed[c] || column_width[c] > share) continue;
            out[c] = column_width[c];
            used += out[c];
            placed[c] = true;
            left--;
            again = true;
        }
    }
    for (c = 0; c < n; c++) {
        if (placed[c]) continue;
        out[c] = share;
        used += share;
    }
    out[n - 1] += room - used;
}

// Draws `text` over at most `width` cells from x, with the bytes `hits`
// says matched (if not NULL) in `hit`. Too wide, it is cut at its end, or
// with `cut_left` at its start with an ellipsis there.
static Status draw_text(Grid *g, i32 x, i32 y, i32 width, Str text, const bool *hits,
                        bool cut_left, Style base, Style hit) {
    isize at = 0;
    i32 column = 0;
    if (width <= 0) return CX_OK;
    if (cut_left && grapheme_str_width(text, g->ambiguous_wide) > width) {
        Str tail = grapheme_fit_tail(text, width - 1, g->ambiguous_wide);
        at = text.len - tail.len;
        TRY(grid_put_cluster(g, x, y, S(PICKER_ELLIPSIS), 1, base));
        column = 1;
    }
    while (at < text.len && column < width) {
        isize next = grapheme_next(text, at);
        Str cluster = {text.ptr + at, next - at};
        i32 cluster_width = grapheme_width(cluster, g->ambiguous_wide);
        bool is_hit = hits && hits[at];
        at = next;
        if (cluster_width == 0) continue;
        if (column + cluster_width > width) break;
        TRY(grid_put_cluster(g, x + column, y, cluster, cluster_width, is_hit ? hit : base));
        column += cluster_width;
    }
    return CX_OK;
}

// Marks every occurrence of the external search pattern inside the matched
// line text of `text` (after ": ", or from the start if absent): using the
// compiled `search` regex when present, or `needle` with ASCII smart case.
static void mark_external_hits(Str text, Regex *search, Str needle, bool *hits) {
    bool case_sensitive = false;
    isize sep = str_find(text, S(": "));
    isize start = sep >= 0 ? sep + 2 : 0;
    isize pos, i;

    if (search && search->code) {
        Str body = {text.ptr + start, text.len - start};
        isize at = 0, from = 0, to = 0;
        bool found = false;
        while (at < body.len &&
               regex_find(search, body, at, &found, &from, &to) == CX_OK && found) {
            for (i = from; i < to; i++) hits[start + i] = true;
            at = to > from ? to : from + 1;
        }
        return;
    }
    if (needle.len == 0) return;
    for (i = 0; i < needle.len; i++) {
        if (needle.ptr[i] >= 'A' && needle.ptr[i] <= 'Z') {
            case_sensitive = true;
            break;
        }
    }
    for (pos = start; pos + needle.len <= text.len; pos++) {
        Str slice = {text.ptr + pos, needle.len};
        bool matched = case_sensitive ? str_eq(slice, needle) : str_eq_ascii_case(slice, needle);
        if (!matched) continue;
        for (i = 0; i < needle.len; i++) hits[pos + i] = true;
    }
}

// One item, with the letters that matched the query picked out, in the
// columns `widths` gives when there are columns.
static Status draw_item(const Picker *p, const Theme *theme, const Query *q, const i32 *widths,
                        Arena *scratch, Grid *g, i32 x, i32 y, i32 width, const PickerItem *item,
                        bool selected) {
    Style base = selected ? theme->picker_selected : theme->text;
    Style hit = base;
    Str fields[PICKER_COLUMNS_MAX];
    isize field_count = split_fields(item->text, p->column_count > 0 ? p->column_count : 1, fields);
    ArenaMark mark = arena_mark(scratch);
    bool *hits = NULL;
    isize t, i, c;
    i32 column = 0;

    hit.fg = theme->picker_match.fg;
    hit.attrs |= theme->picker_match.attrs;
    grid_fill(g, x, y, width, 1, base);
    if (p->external_query) {
        if (((p->search && p->search->code) || p->external_needle_len > 0) &&
            item->text.len > 0) {
            hits = arena_push_zero(scratch, (usize)item->text.len, 1);
            if (hits) {
                mark_external_hits(item->text, p->search,
                                   (Str){p->external_needle, p->external_needle_len}, hits);
            }
        }
    } else {
        if (q->count > 0 && item->text.len > 0) {
            hits = arena_push_zero(scratch, (usize)item->text.len, 1);
        }
        for (t = 0; hits && t < q->count; t++) {
            isize positions[FUZZY_PATTERN_MAX], field = 0, offset;
            i32 score = 0;
            if (!score_term(&q->terms[t], fields, field_count, p->columns, p->column_count, &score,
                            &field)) {
                continue;
            }
            offset = fields[field].ptr - item->text.ptr;
            if (q->terms[t].is_glob) {
                glob_match_path(q->terms[t].text, fields[field], NULL, hits + offset);
            } else if (fuzzy_positions(scratch, q->terms[t].text, fields[field], positions)) {
                for (i = 0; i < q->terms[t].text.len; i++) hits[offset + positions[i]] = true;
            }
        }
    }
    if (p->column_count == 0) {
        TRY(draw_text(g, x, y, width, item->text, hits, p->cut_left, base, hit));
    }
    for (c = 0; c < p->column_count && c < field_count; c++) {
        isize offset = fields[c].ptr - item->text.ptr;
        i32 room = widths[c] < width - column ? widths[c] : width - column;
        TRY(draw_text(g, x + column, y, room, fields[c], hits ? hits + offset : NULL,
                      p->columns[c].cut_left, base, hit));
        column += widths[c] + PICKER_COLUMN_GAP;
    }
    arena_rewind(mark);
    return CX_OK;
}

Status picker_render(Picker *p, const Theme *theme, Arena *scratch, Grid *g, i32 x, i32 y,
                     i32 width, i32 height, ViewCursor *out_cursor) {
    Style border = theme->picker_border;
    Str bar = grid_line(g, GRID_LINE_VERTICAL);
    isize rows = picker_list_rows(p, height), row, column;
    StrBuf counts;
    Query q;
    i32 inner = width - 4, widths[PICKER_COLUMNS_MAX] = {0}, list_y = y + 3, i, c;

    *out_cursor = (ViewCursor){0, 0, false};
    if (width < 8 || height < PICKER_FRAME_ROWS + 1) return CX_OK; // no room to draw one

    // Keep the selection on screen.
    if (p->selected < p->top) p->top = p->selected;
    if (p->selected >= p->top + rows) p->top = p->selected - rows + 1;
    if (p->top < 0) p->top = 0;

    strbuf_init(&counts, scratch);
    // The dots say that the list shown is not yet the one for what has
    // been typed.
    TRY(strbuf_appendf(&counts, "%d/%d%s", (int)p->match_count, (int)p->count,
                       picker_is_matching(p) ? "..." : ""));
    if (p->marked_count > 0) TRY(strbuf_appendf(&counts, " %d marked", (int)p->marked_count));
    if (p->note.len > 0) {
        TRY(strbuf_append(&counts, S(" ")));
        TRY(strbuf_append(&counts, p->note));
    }
    grid_fill(g, x, y, width, height, theme->text);
    TRY(grid_put_rule(g, x, y, width, GRID_RULE_TOP,
                      str_from_cstr(p->title), strbuf_str(&counts),
                      border));
    TRY(grid_put_rule(g, x, y + 2, width, GRID_RULE_MIDDLE, (Str){0}, (Str){0}, border));
    TRY(grid_put_rule(g, x, y + height - 1, width, GRID_RULE_BOTTOM, (Str){0}, (Str){0}, border));
    for (i = 1; i < height - 1; i++) {
        if (i == 2) continue;
        TRY(grid_put_cluster(g, x, y + i, bar, 1, border));
        TRY(grid_put_cluster(g, x + width - 1, y + i, bar, 1, border));
    }

    column = line_edit_fit(&p->query, inner, g->ambiguous_wide);
    TRY(grid_put_text_within(g, x + 2, y + 1, inner,
                             (Str){p->query.buf + p->query.scroll, p->query.len - p->query.scroll},
                             theme->text, NULL));
    *out_cursor = (ViewCursor){x + 2 + (i32)column, y + 1, true};

    // The headings of the columns, over them.
    if (p->column_count > 0) {
        i32 at = 0;
        lay_out_columns(p, inner, g->ambiguous_wide, widths);
        for (c = 0; c < p->column_count && at < inner; c++) {
            i32 room = widths[c] < inner - at ? widths[c] : inner - at;
            TRY(grid_put_text_within(g, x + 2 + at, list_y, room, str_from_cstr(p->columns[c].name),
                                     border, NULL));
            at += widths[c] + PICKER_COLUMN_GAP;
        }
        list_y++;
    }
    parse_query(p->query.buf, p->query.len, p->columns, p->column_count, p->glob_terms, &q);
    for (row = 0; row < rows && p->top + row < p->match_count; row++) {
        const PickerItem *item = &p->items[p->matches[p->top + row].item];
        i32 row_y = list_y + (i32)row;
        if (item->marked) TRY(grid_put_cluster(g, x + 1, row_y, S("*"), 1, theme->picker_match));
        TRY(draw_item(p, theme, &q, widths, scratch, g, x + 2, row_y, inner, item,
                      p->top + row == p->selected));
    }
    return CX_OK;
}
