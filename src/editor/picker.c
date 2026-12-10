#include "editor/picker.h"

#include "core/array.h"
#include "core/fuzzy.h"
#include "core/grapheme.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "port/clock.h"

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
// The clock is looked at once in this many items, plus one.
#define PICKER_CLOCK_MASK 255

Status picker_begin(Picker *p, const char *title, PickerAcceptFn accept) {
    if (!p->arena.base) TRY(arena_init(&p->arena, GB(1)));
    if (!p->match_arena.base) TRY(arena_init(&p->match_arena, MB(256)));
    Arena arena = p->arena, match_arena = p->match_arena, work_arena = p->work_arena;
    arena_reset(&arena);
    arena_reset(&match_arena);
    *p = (Picker){.arena = arena, .match_arena = match_arena, .work_arena = work_arena};
    p->title = title;
    p->accept = accept;
    p->filtered_len = -1;
    line_edit_init(&p->query, p->query_buf, PICKER_QUERY_MAX);
    return CX_OK;
}

void picker_destroy(Picker *p) {
    if (p->arena.base) arena_destroy(&p->arena);
    if (p->match_arena.base) arena_destroy(&p->match_arena);
    if (p->work_arena.base) arena_destroy(&p->work_arena);
    *p = (Picker){0};
}

void picker_clear_items(Picker *p) {
    arena_reset(&p->arena);
    arena_reset(&p->match_arena);
    p->items = NULL;
    p->count = 0;
    p->cap = 0;
    p->note = (Str){0};
    p->matches = NULL;
    p->match_count = 0;
    p->match_cap = 0;
    p->selected = 0;
    p->top = 0;
    p->filtered_len = -1;
    p->filtered_count = 0;
    p->working = false;
}

Status picker_add(Picker *p, Str text, i64 data) {
    PickerItem item = {{0}, data};
    TRY(str_copy(&p->arena, text, &item.text));
    return array_push_raw(&p->arena, &p->items, &p->count, &p->cap, &item, sizeof item);
}

Status picker_set_note(Picker *p, Str note) {
    return str_copy(&p->arena, note, &p->note);
}

// The words of a query. Returns how many.
static isize split_terms(const u8 *query, isize len, Str terms[PICKER_MAX_TERMS]) {
    Str text = {query, len};
    isize count = 0, at = 0;
    while (count < PICKER_MAX_TERMS) {
        Str word = str_next_word(text, &at);
        if (word.len == 0) break;
        terms[count++] = word;
    }
    return count;
}

// True if `item` matches every term, with the sum of the scores.
static bool score_item(const PickerItem *item, const Str *terms, isize term_count, i32 *out_score) {
    i64 total = 0;
    isize t;
    *out_score = 0;
    for (t = 0; t < term_count; t++) {
        i32 score;
        if (!fuzzy_score(terms[t], item->text, &score)) return false;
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
    return p->working || p->filtered_len != p->query.len || p->filtered_count != p->count ||
           (p->query.len != 0 && memcmp(p->filtered, p->query.buf, (usize)p->query.len) != 0);
}

// Sets out to make a new list of matches, for the query as it now is,
// beside the one there is.
static Status begin_work(Picker *p) {
    Str query = line_edit_text(&p->query);
    Str filtered = {p->filtered, p->filtered_len > 0 ? p->filtered_len : 0};
    // If the query only grew, whatever matches it matched before: each of
    // its words is an old word, an old word with more on the end, or new.
    // So the old matches, and the items that have come since, are all
    // that need looking at.
    bool narrowing = p->filtered_len >= 0 && str_starts_with(query, filtered);

    if (!p->work_arena.base) TRY(arena_init(&p->work_arena, MB(256)));
    arena_reset(&p->work_arena);
    p->work = NULL;
    p->work_count = 0;
    p->work_cap = 0;
    memcpy(p->work_query, query.ptr, (usize)query.len);
    p->work_query_len = query.len;
    p->work_same_query = narrowing && query.len == filtered.len;
    p->work_old_at = narrowing ? 0 : p->match_count; // from the old matches, or not
    p->work_item_at = narrowing ? p->filtered_count : 0;
    p->working = true;
    return CX_OK;
}

// The new list is complete: it takes the place of the old.
static Status finish_work(Picker *p, isize term_count) {
    // The item selected stays selected when only new items have come.
    i32 keep = p->work_same_query && p->match_count > 0 ? p->matches[p->selected].item : -1;
    Arena arena = p->match_arena;
    isize i;

    // With nothing typed everything matches equally, in the order given.
    if (term_count > 0) TRY(put_in_order(&p->work_arena, p->work, p->work_count));
    p->match_arena = p->work_arena;
    p->work_arena = arena;
    p->matches = p->work;
    p->match_count = p->work_count;
    memcpy(p->filtered, p->work_query, (usize)p->work_query_len);
    p->filtered_len = p->work_query_len;
    p->filtered_count = p->work_item_at;
    p->working = false;

    if (keep < 0) {
        p->selected = 0;
        p->top = 0;
    } else if (term_count > 0) {
        // The order may have changed under the selection: find it again.
        for (i = 0; i < p->match_count; i++) {
            if (p->matches[i].item == keep) p->selected = i;
        }
    }
    return CX_OK;
}

Status picker_filter_for(Picker *p, u64 budget_ns, bool *out_done) {
    u64 deadline = budget_ns > 0 ? clock_now_ns() + budget_ns : 0;
    Str terms[PICKER_MAX_TERMS];
    isize term_count, looked_at = 0;
    i32 score;

    *out_done = false;
    for (;;) {
        if (!picker_is_matching(p)) {
            *out_done = true;
            return CX_OK;
        }
        // Work begun for a query that has since changed is thrown away:
        // the list it was being made from is still whole.
        if (p->working && (p->work_query_len != p->query.len ||
                           memcmp(p->work_query, p->query.buf, (usize)p->query.len) != 0)) {
            p->working = false;
        }
        if (!p->working) TRY(begin_work(p));
        term_count = split_terms(p->work_query, p->work_query_len, terms);
        // Room for every item to match; the list is its arena's only
        // tenant, so it grows where it stands.
        TRY(array_reserve_raw(&p->work_arena, &p->work, p->work_count, &p->work_cap, p->count,
                              sizeof p->work[0]));

        // The matches there are, against the query as it now is...
        while (p->work_old_at < p->match_count) {
            PickerMatch old = p->matches[p->work_old_at++];
            if (p->work_same_query) {
                p->work[p->work_count++] = old;
            } else if (score_item(&p->items[old.item], terms, term_count, &score)) {
                p->work[p->work_count++] = (PickerMatch){old.item, score};
            }
            if ((++looked_at & PICKER_CLOCK_MASK) == 0 && deadline && clock_now_ns() > deadline) {
                return CX_OK;
            }
        }
        // ... and the items not yet looked at.
        while (p->work_item_at < p->count) {
            isize item = p->work_item_at++;
            if (score_item(&p->items[item], terms, term_count, &score)) {
                p->work[p->work_count++] = (PickerMatch){(i32)item, score};
            }
            if ((++looked_at & PICKER_CLOCK_MASK) == 0 && deadline && clock_now_ns() > deadline) {
                return CX_OK;
            }
        }
        TRY(finish_work(p, term_count));
    }
}

Status picker_filter(Picker *p) {
    bool done;
    return picker_filter_for(p, 0, &done);
}

void picker_move(Picker *p, isize by) {
    isize next;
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

isize picker_list_rows(i32 height) {
    return height > PICKER_FRAME_ROWS ? height - PICKER_FRAME_ROWS : 0;
}

// --- Drawing -------------------------------------------------------------------

// One item, with the letters that matched the query picked out.
static Status draw_item(const Picker *p, const Theme *theme, Arena *scratch, Grid *g, i32 x,
                        i32 y, i32 width, const PickerItem *item, bool selected) {
    Style base = selected ? theme->picker_selected : theme->text;
    Style hit = base;
    Str terms[PICKER_MAX_TERMS];
    isize term_count = split_terms(p->query.buf, p->query.len, terms), t, i, at = 0;
    ArenaMark mark = arena_mark(scratch);
    bool *marked = NULL;
    i32 column = 0;

    hit.fg = theme->picker_match.fg;
    hit.attrs |= theme->picker_match.attrs;
    grid_fill(g, x, y, width, 1, base);
    if (term_count > 0 && item->text.len > 0) {
        marked = arena_push_zero(scratch, (usize)item->text.len, 1);
    }
    for (t = 0; marked && t < term_count; t++) {
        isize positions[FUZZY_PATTERN_MAX];
        if (!fuzzy_positions(scratch, terms[t], item->text, positions)) continue;
        for (i = 0; i < terms[t].len; i++) marked[positions[i]] = true;
    }
    if (p->cut_left && grapheme_str_width(item->text) > width) {
        Str tail = grapheme_fit_tail(item->text, width - 1);
        at = item->text.len - tail.len;
        TRY(grid_put_cluster(g, x, y, S(PICKER_ELLIPSIS), 1, base));
        column = 1;
    }
    while (at < item->text.len && column < width) {
        isize next = grapheme_next(item->text, at);
        Str cluster = {item->text.ptr + at, next - at};
        i32 cluster_width = grapheme_width(cluster);
        bool is_hit = marked && marked[at];
        at = next;
        if (cluster_width == 0) continue;
        if (column + cluster_width > width) break;
        TRY(grid_put_cluster(g, x + column, y, cluster, cluster_width, is_hit ? hit : base));
        column += cluster_width;
    }
    arena_rewind(mark);
    return CX_OK;
}

Status picker_render(Picker *p, const Theme *theme, Arena *scratch, Grid *g, i32 x, i32 y,
                     i32 width, i32 height, ViewCursor *out_cursor) {
    Style border = theme->picker_border;
    Str bar = S("\xE2\x94\x82"); // a vertical line
    isize rows = picker_list_rows(height), row, column;
    StrBuf counts;
    i32 inner = width - 4, i;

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

    column = line_edit_fit(&p->query, inner);
    TRY(grid_put_text_within(g, x + 2, y + 1, inner,
                             (Str){p->query.buf + p->query.scroll, p->query.len - p->query.scroll},
                             theme->text, NULL));
    *out_cursor = (ViewCursor){x + 2 + (i32)column, y + 1, true};

    for (row = 0; row < rows && p->top + row < p->match_count; row++) {
        const PickerItem *item = &p->items[p->matches[p->top + row].item];
        TRY(draw_item(p, theme, scratch, g, x + 2, y + 3 + (i32)row, inner, item,
                      p->top + row == p->selected));
    }
    return CX_OK;
}
