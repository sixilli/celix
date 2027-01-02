#include "syntax/syntax.h"

#include <tree_sitter/api.h>

#include "core/array.h"
#include "core/num.h"
#include "core/regex.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/textobject.h"
#include "platform/job.h"
#include "port/clock.h"
#include "prof/prof.h"
#include "syntax/locals.h"
#include "syntax/scope.h"
#include "syntax/syntax_internal.h"

// A predicate is asked about a name or a literal, never about pages of
// text: a node longer than this fails any test put to it.
#define PREDICATE_TEXT_MAX 1024

// One tree a parse in the background is to make: the document's, or a
// layer's.
typedef struct ParseItem {
    const TSLanguage *grammar;
    TSRange *ranges; // what of the text the layer is made of; NULL for all of it
    u32 range_count;
    isize layer;  // the index of the owner's layer it is for; -1 for the document's tree
    TSTree *tree; // what the worker made
} ParseItem;

// A parse going on in the background. It belongs to the Languages, not to
// the Syntax that asked for it, which may be gone before it ends.
struct SyntaxParse {
    Syntax *owner; // NULL once the owner has gone, or wants no more of it
    Languages *languages;
    SyntaxBackground background;
    Job *job;
    // What the worker thread is given, and what it gives back, the items in
    // an arena of the parse's own. Nothing else is touched from there.
    Arena arena;
    Rope text; // a snapshot: the text as it was when the parse began
    ParseItem *items;
    isize item_count;
};

void syntax_init(Syntax *s, Language *language) {
    *s = (Syntax){0};
    s->language = language;
    s->stale = true;
}

static void drop_layers(Syntax *s) {
    isize i;
    for (i = 0; i < s->layer_count; i++) {
        if (s->layers[i].tree) ts_tree_delete(s->layers[i].tree);
    }
    s->layers = NULL;
    s->layer_count = 0;
    s->generation++;
}

static void drop_tree(Syntax *s) {
    if (s->tree) ts_tree_delete(s->tree);
    s->tree = NULL;
    s->stale = true;
    drop_layers(s);
}

// Loses interest in the parse going on: it is told to stop, and whatever
// it comes back with is thrown away.
static void abandon_parse(Syntax *s) {
    if (!s->parse) return;
    s->parse->owner = NULL;
    job_cancel(s->parse->job);
    s->parse = NULL;
    s->edit_count = 0;
}

void syntax_destroy(Syntax *s) {
    abandon_parse(s);
    drop_tree(s);
    if (s->cursor) ts_query_cursor_delete(s->cursor);
    if (s->parser) ts_parser_delete(s->parser);
    if (s->layer_parser) ts_parser_delete(s->layer_parser);
    if (s->edits_arena.base) arena_destroy(&s->edits_arena);
    if (s->layers_arena.base) arena_destroy(&s->layers_arena);
    if (s->cache_arena.base) arena_destroy(&s->cache_arena);
    *s = (Syntax){0};
}

void syntax_reset(Syntax *s) {
    abandon_parse(s);
    drop_tree(s);
    s->win_count = 0;
    s->windowed = false;
    s->gave_up = false;
    if (s->parser) (void)ts_parser_set_included_ranges(s->parser, NULL, 0);
}

void syntax_focus(Syntax *s, const SyntaxSpan *spans, isize count) {
    isize i;
    if (!spans || count <= 0) {
        s->focus_count = 0;
        return;
    }
    count = num_clamp(count, 0, SYNTAX_FOCUS_MAX);
    for (i = 0; i < count; i++) {
        isize from = num_max(0, spans[i].from);
        isize to = num_max(from, spans[i].to);
        s->focus[i] = (SyntaxSpan){from, to};
    }
    s->focus_count = count;
}

bool syntax_covers(const Syntax *s, isize from, isize to) {
    isize i;
    if (!s->windowed) return true;
    for (i = 0; i < s->win_count; i++) {
        if (s->win_spans[i].from <= from && to <= s->win_spans[i].to) return true;
    }
    return false;
}

bool syntax_overlaps(const Syntax *s, isize from, isize to) {
    isize i;
    if (!s->windowed) return true;
    for (i = 0; i < s->win_count; i++) {
        if (from < to ? (s->win_spans[i].from < to && from < s->win_spans[i].to)
                      : (s->win_spans[i].from <= from && from <= s->win_spans[i].to)) {
            return true;
        }
    }
    return false;
}

static int compare_spans(const void *a, const void *b, void *ctx) {
    const SyntaxSpan *x = a, *y = b;
    (void)ctx;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    return x->to < y->to ? -1 : x->to > y->to;
}

static bool window_covers_focus(const Syntax *s, isize text_len) {
    isize i, k;
    if (!s->windowed || s->win_count <= 0 || s->focus_count <= 0) return false;
    for (i = 0; i < s->focus_count; i++) {
        isize f_from = num_clamp(s->focus[i].from, 0, text_len);
        isize f_to = num_clamp(s->focus[i].to, f_from, text_len);
        bool covered = false;
        for (k = 0; k < s->win_count; k++) {
            SyntaxSpan w = s->win_spans[k];
            if (w.from < 0 || w.from > w.to || w.to > text_len) continue;
            if ((w.from == 0 || w.from <= f_from - SYNTAX_WINDOW_KEEP_MARGIN) &&
                (w.to == text_len || w.to >= f_to + SYNTAX_WINDOW_KEEP_MARGIN)) {
                covered = true;
                break;
            }
        }
        if (!covered) return false;
    }
    return true;
}

static void compute_windows(Syntax *s, Rope text) {
    SyntaxSpan raw[SYNTAX_FOCUS_MAX];
    isize raw_count = num_clamp(s->focus_count, 0, SYNTAX_FOCUS_MAX);
    isize i, out_count = 0;

    if (raw_count == 0 || text.len <= 0) {
        s->win_count = 0;
        return;
    }
    for (i = 0; i < raw_count; i++) {
        isize f_from = num_clamp(s->focus[i].from, 0, text.len);
        isize f_to = num_clamp(s->focus[i].to, f_from, text.len);
        isize lo = text_line_start(text, num_max(0, f_from - SYNTAX_WINDOW_MARGIN));
        isize hi = num_min(text.len, f_to + SYNTAX_WINDOW_MARGIN);

        if (lo > 0) {
            isize limit = num_max(0, lo - (isize)KB(16));
            isize line = rope_byte_to_line(text, lo);
            for (; line >= 0; line--) {
                isize start = rope_line_to_byte(text, line);
                if (start < limit) break;
                if (start < text.len) {
                    u8 b = rope_byte_at(text, start);
                    if (b > ' ' && b < 0x7f && b != '}' && b != ')') {
                        lo = start;
                        break;
                    }
                }
                if (line == 0) break;
            }
        }

        if (hi < text.len) {
            hi = text_line_end(text, hi);
            if (hi < text.len && rope_byte_at(text, hi) == '\r') hi++;
            if (hi < text.len && rope_byte_at(text, hi) == '\n') hi++;
            hi = num_min(hi, text.len);
        }
        if (lo == hi) {
            if (hi < text.len) {
                hi = text_next_line_start(text, hi);
            } else {
                lo = text_line_start(text, text.len - 1);
            }
            if (lo == hi) {
                lo = 0;
                hi = text.len;
            }
        }
        raw[i] = (SyntaxSpan){lo, hi};
    }

    sort_array(raw, raw_count, sizeof raw[0], compare_spans, NULL);
    for (i = 0; i < raw_count; i++) {
        if (out_count > 0 && raw[i].from <= s->win_spans[out_count - 1].to + (isize)KB(16)) {
            s->win_spans[out_count - 1].to = num_max(s->win_spans[out_count - 1].to, raw[i].to);
        } else {
            s->win_spans[out_count++] = raw[i];
        }
    }
    s->win_count = out_count;
}

bool syntax_is_current(const Syntax *s) {
    return s->tree && !s->stale;
}

bool syntax_is_parsing(const Syntax *s) {
    return s->parse != NULL;
}

bool syntax_needs_fresh_window(const Syntax *s, isize text_len) {
    return s->focus_count > 0 && text_len > 0 &&
           (!s->windowed || !s->tree || !window_covers_focus(s, text_len));
}

// --- Telling the tree about changes ----------------------------------------------

// Row and column, both counted from zero and the column in bytes, which is
// how tree-sitter gives positions.
static TSPoint point_at(Rope text, isize pos) {
    isize line = rope_byte_to_line(text, pos);
    return (TSPoint){(u32)line, (u32)(pos - rope_line_to_byte(text, line))};
}

static void fill_window_ranges(const Syntax *s, Rope text, TSRange *out) {
    isize i;
    for (i = 0; i < s->win_count; i++) {
        out[i].start_byte = (u32)s->win_spans[i].from;
        out[i].end_byte = (u32)s->win_spans[i].to;
        out[i].start_point = point_at(text, s->win_spans[i].from);
        out[i].end_point = point_at(text, s->win_spans[i].to);
    }
}

// One edit, to the trees there are and to those on their way.
static void note_edit(Syntax *s, const TSInputEdit *edit) {
    isize i, from = edit->start_byte, old_end = edit->old_end_byte;
    isize moved = (isize)edit->new_end_byte - old_end;
    if (s->tree) ts_tree_edit(s->tree, edit);
    for (i = 0; i < s->layer_count; i++) {
        SyntaxLayer *layer = &s->layers[i];
        if (layer->tree) ts_tree_edit(layer->tree, edit);
        if (layer->start > old_end) {
            layer->start += moved;
            layer->end += moved;
        } else if (layer->end >= from) {
            layer->touched = true;
            if (layer->start > from) layer->start = from;
        }
    }
    if (s->windowed) {
        isize out = 0;
        for (i = 0; i < s->win_count; i++) {
            SyntaxSpan *w = &s->win_spans[i];
            if (w->from > old_end || (w->from == old_end && w->from > 0)) {
                w->from += moved;
                w->to += moved;
            } else if (w->to >= from) {
                if (w->from > from) w->from = from;
                w->to = num_max(w->from, num_max(w->to, old_end) + moved);
            }
        }
        for (i = 0; i < s->win_count; i++) {
            if (out > 0 && s->win_spans[i].from <= s->win_spans[out - 1].to) {
                s->win_spans[out - 1].to = num_max(s->win_spans[out - 1].to, s->win_spans[i].to);
            } else {
                s->win_spans[out++] = s->win_spans[i];
            }
        }
        s->win_count = out;
    }
    if (!s->parse) return;
    // Kept for the tree being made, which is of the text before this.
    // With nowhere to keep it that tree would be wrong: let it go, and
    // the next update starts another.
    if (array_push_raw(&s->edits_arena, &s->edits, &s->edit_count, &s->edit_cap, edit,
                       sizeof *edit) != CX_OK) {
        abandon_parse(s);
    }
}

void syntax_edit(Syntax *s, Rope before, const ChangeSet *changes) {
    // One place where text was replaced: what is being gathered as the
    // steps are walked.
    isize deleted = 0, inserted = 0, rows = 0, tail = 0;
    isize pos = changes->len_before, i;
    bool open = false;

    s->stale = true;
    s->layers_stale = true;
    s->generation++;
    if (!s->tree && !s->parse) return;
    if (before.len >= SYNTAX_MAX_BYTES || changes->len_after >= SYNTAX_MAX_BYTES) {
        abandon_parse(s);
        drop_tree(s);
        return;
    }
    // From the last step to the first: an edit then leaves everything
    // before it where it was, so each can be given in terms of the text
    // as it stood before any of them.
    for (i = changes->len - 1; i >= -1; i--) {
        const ChangeOp *op = i >= 0 ? &changes->items[i] : NULL;
        if (op && op->kind == CHANGE_DELETE) {
            deleted += op->len;
            pos -= op->len;
            open = true;
            continue;
        }
        if (op && op->kind == CHANGE_INSERT) {
            // What follows the last line break of everything inserted here
            // decides the column the edit ends in.
            isize k = op->len;
            while (k > 0 && op->text[k - 1] != '\n') k--;
            if (rows == 0) tail += op->len - k;
            for (; k > 0; k--) rows += op->text[k - 1] == '\n';
            inserted += op->len;
            open = true;
            continue;
        }
        // Kept text, or the start of the document: whatever was gathered
        // is one edit, at `pos`.
        if (open) {
            TSInputEdit edit;
            edit.start_byte = (u32)pos;
            edit.old_end_byte = (u32)(pos + deleted);
            edit.new_end_byte = (u32)(pos + inserted);
            edit.start_point = point_at(before, pos);
            edit.old_end_point = point_at(before, pos + deleted);
            if (rows > 0) {
                edit.new_end_point = (TSPoint){edit.start_point.row + (u32)rows, (u32)tail};
            } else {
                edit.new_end_point =
                    (TSPoint){edit.start_point.row, edit.start_point.column + (u32)inserted};
            }
            note_edit(s, &edit);
            deleted = inserted = rows = tail = 0;
            open = false;
        }
        if (op) pos -= op->len;
    }
}

// --- Parsing ---------------------------------------------------------------------

// tree-sitter asks for the text from some byte on; it is given the rest of
// the rope's chunk that holds that byte, which is in memory as it is.
static const char *read_rope(void *payload, u32 byte, TSPoint position, u32 *out_len) {
    const Rope *text = payload;
    isize chunk_start;
    Str chunk;
    (void)position;
    if ((isize)byte >= text->len) {
        *out_len = 0;
        return "";
    }
    chunk = rope_chunk_at(*text, (isize)byte, &chunk_start);
    *out_len = (u32)(chunk.len - ((isize)byte - chunk_start));
    return (const char *)chunk.ptr + ((isize)byte - chunk_start);
}

// (The callback only reads through the pointer; tree-sitter's type for it
// is not const.)
static TSInput rope_input(Rope *text) {
    TSInput input = {0};
    input.payload = text;
    input.read = read_rope;
    input.encoding = TSInputEncodingUTF8;
    return input;
}

// True, which stops the parse, once the time allowed has run out.
static bool out_of_time(TSParseState *state) {
    const u64 *deadline_ns = state->payload;
    return clock_now_ns() > *deadline_ns;
}

// --- Parsing in the background ---

static bool parse_cancelled(TSParseState *state) {
    return job_is_cancelled(state->payload);
}

// On a worker thread. It has a parser of its own and reads a snapshot.
// Each tree is made from the text alone: a tree to start from would share
// its nodes with the main thread's.
static void parse_work(Job *job, void *user) {
    SyntaxParse *parse = user;
    TSParser *parser = ts_parser_new();
    TSParseOptions options = {0};
    isize i;
    if (!parser) return;
    options.payload = job;
    options.progress_callback = parse_cancelled;
    for (i = 0; i < parse->item_count && !job_is_cancelled(job); i++) {
        ParseItem *item = &parse->items[i];
        if (ts_parser_set_language(parser, item->grammar) &&
            ts_parser_set_included_ranges(parser, item->ranges, item->range_count)) {
            item->tree = ts_parser_parse_with_options(parser, NULL, rope_input(&parse->text),
                                                      options);
        }
    }
    ts_parser_delete(parser);
}

// Back on the main thread, with the trees if all went well. Each is of the
// text as it was: it hears now of what has been done since, and the next
// update parses just that. A layer the worker made nothing for keeps the
// tree it has.
static void parse_done(void *user, bool cancelled) {
    SyntaxParse *parse = user;
    Syntax *s = parse->owner;
    SyntaxBackground background = parse->background;
    Languages *languages = parse->languages;
    bool wake = false;
    isize i, k;

    if (s) s->parse = NULL;
    if (s && !cancelled && parse->items[0].layer < 0 && !parse->items[0].tree) {
        // It ran and made nothing: out of memory, most likely.
        drop_tree(s);
        s->gave_up = true;
        wake = true;
    } else if (s && !cancelled) {
        const TSInputEdit *edits = s->edits;
        for (i = 0; i < parse->item_count; i++) {
            ParseItem *item = &parse->items[i];
            TSTree **slot = item->layer < 0 ? &s->tree : &s->layers[item->layer].tree;
            if (!item->tree) continue;
            for (k = 0; k < s->edit_count; k++) ts_tree_edit(item->tree, &edits[k]);
            if (*slot) ts_tree_delete(*slot);
            *slot = item->tree;
            item->tree = NULL;
        }
        if (parse->items[0].layer < 0) s->stale = s->edit_count > 0;
        s->layers_stale = true;
        s->generation++;
        wake = true;
    }
    if (wake) s->edit_count = 0;
    for (i = 0; i < parse->item_count; i++) {
        if (parse->items[i].tree) ts_tree_delete(parse->items[i].tree);
    }
    rope_release(&parse->text);
    arena_destroy(&parse->arena);
    pool_free(&languages->parses, parse);
    languages->parses_running--;
    if (wake && background.wake) background.wake(background.user);
}

// A layer as update_layers finds it: what of the text it is made of, and the
// tree and pattern that found it (the matches of a combined pattern in one
// tree are one layer).
typedef struct Found {
    SyntaxLayer layer;
    TSRange *ranges;
    isize range_count;
    isize range_cap;
    u32 pattern;
    bool combined;
    bool parsed; // `layer.tree` is of the text now, or there is nothing to parse
} Found;

// Hands parsing to a worker: of the document's tree if `found` is NULL, else
// of each of the `count` layers of `found` that is not parsed, which are the
// owner's layers in the same order.
static Status start_parse(Syntax *s, Languages *languages, Rope text, const Found *found,
                          isize count, const SyntaxBackground *background, Err *err) {
    usize bytes = sizeof(ParseItem) * (usize)(count + 1);
    SyntaxParse *parse;
    Status st = CX_OK;
    isize i, n = 0;

    ASSERT(found || count == 0);
    if (!found && s->windowed && s->win_count > 0) {
        bytes += (usize)s->win_count * sizeof(TSRange) + 16;
    }
    for (i = 0; i < count; i++) bytes += (usize)found[i].range_count * sizeof(TSRange) + 16;
    if (!languages->parses_ready) {
        pool_init(&languages->parses, &languages->arena, sizeof(SyntaxParse),
                  _Alignof(SyntaxParse));
        languages->parses_ready = true;
    }
    if (!s->edits_arena.base) TRY(arena_init(&s->edits_arena, MB(64)));
    parse = pool_alloc_zero(&languages->parses);
    if (!parse) return CX_ERR_OOM;
    st = arena_init(&parse->arena, bytes);
    if (st == CX_OK) parse->items = ARENA_ARRAY(&parse->arena, ParseItem, count + 1);
    if (st == CX_OK && !parse->items) st = CX_ERR_OOM;
    if (st == CX_OK && !found) {
        TSRange *ranges = NULL;
        u32 range_count = 0;
        if (s->windowed && s->win_count > 0) {
            ranges = ARENA_ARRAY(&parse->arena, TSRange, s->win_count);
            if (!ranges) {
                st = CX_ERR_OOM;
            } else {
                fill_window_ranges(s, text, ranges);
                range_count = (u32)s->win_count;
            }
        }
        parse->items[0] = (ParseItem){s->language->grammar, ranges, range_count, -1, NULL};
        n = 1;
    }
    for (i = 0; st == CX_OK && i < count; i++) {
        ParseItem *item = &parse->items[n];
        if (found[i].parsed) continue;
        *item = (ParseItem){found[i].layer.language->grammar, NULL, (u32)found[i].range_count,
                            i, NULL};
        item->ranges = ARENA_ARRAY(&parse->arena, TSRange, found[i].range_count);
        if (!item->ranges) st = CX_ERR_OOM;
        if (item->ranges) {
            memcpy(item->ranges, found[i].ranges, (usize)found[i].range_count * sizeof(TSRange));
        }
        n++;
    }
    if (st == CX_OK) {
        parse->item_count = n;
        parse->owner = s;
        parse->languages = languages;
        parse->background = *background;
        parse->text = rope_retain(text);
        st = job_start(background->loop, parse_work, parse_done, parse, &parse->job, err);
        if (st != CX_OK) rope_release(&parse->text);
    }
    if (st != CX_OK) {
        if (parse->arena.base) arena_destroy(&parse->arena);
        pool_free(&languages->parses, parse);
        return st;
    }
    arena_reset(&s->edits_arena);
    s->edits = NULL;
    s->edit_count = 0;
    s->edit_cap = 0;
    languages->parses_running++;
    s->parse = parse;
    return CX_OK;
}

static Status update_layers(Syntax *s, Languages *languages, Arena *scratch, Rope text,
                            u64 deadline_ns, const SyntaxBackground *background, Err *err);

Status syntax_update(Syntax *s, Languages *languages, Arena *scratch, Rope text, i64 budget_ms,
                     const SyntaxBackground *background, Err *err) {
    TSParseOptions options = {0};
    u64 deadline_ns;
    TSTree *tree;
    bool want_window;

    if (!s->language || s->gave_up) return CX_OK;
    want_window = s->focus_count > 0 && text.len > 0;
    if (want_window && s->windowed && !window_covers_focus(s, text.len)) {
        if (s->parse) abandon_parse(s);
        if (s->tree) drop_tree(s);
        compute_windows(s, text);
        s->windowed = s->win_count > 0;
        s->stale = true;
        s->layers_stale = true;
    } else if (want_window && !s->windowed) {
        if (s->parse) abandon_parse(s);
        if (s->tree) drop_tree(s);
        compute_windows(s, text);
        s->windowed = s->win_count > 0;
        s->stale = true;
        s->layers_stale = true;
    } else if (!want_window && s->windowed) {
        abandon_parse(s);
        drop_tree(s);
        s->windowed = false;
        s->win_count = 0;
        if (s->parser) (void)ts_parser_set_included_ranges(s->parser, NULL, 0);
    }
    if (s->parse) return CX_OK;
    if (syntax_is_current(s) && !s->layers_stale) return CX_OK;
    if (s->focus_count > 0 && background != NULL) {
        TRY(language_load_soon(languages, s->language, background, scratch, err));
    } else {
        TRY(language_load(languages, s->language, scratch, err));
    }
    if (s->language->state != LANGUAGE_READY) return CX_OK;
    deadline_ns = clock_now_ns() + (u64)(budget_ms > 0 ? budget_ms : 0) * 1000000U;
    if (syntax_is_current(s)) {
        return update_layers(s, languages, scratch, text, deadline_ns, background, err);
    }
    if (text.len >= SYNTAX_MAX_BYTES) {
        drop_tree(s);
        s->windowed = false;
        s->win_count = 0;
        s->gave_up = true;
        return CX_OK;
    }
    // Files under 4 MiB (or any windowed parse) try foreground parsing within
    // `budget_ms` first so the first frame has colour; hand straight to the
    // background when no foreground budget is allowed or an unwindowed text is
    // 4 MiB or larger.
    if (background && !s->tree &&
        (budget_ms <= 0 || (!s->windowed && text.len >= (isize)MB(4)))) {
        return start_parse(s, languages, text, NULL, 0, background, err);
    }
    if (!s->parser) {
        s->parser = ts_parser_new();
        if (!s->parser) return CX_ERR_OOM;
        if (!ts_parser_set_language(s->parser, s->language->grammar)) {
            s->gave_up = true;
            return ERR(err, CX_ERR_UNSUPPORTED, "the %s grammar cannot be used", s->language->name);
        }
    }
    if (s->windowed && s->win_count > 0) {
        TSRange ts_ranges[SYNTAX_FOCUS_MAX];
        fill_window_ranges(s, text, ts_ranges);
        if (!ts_parser_set_included_ranges(s->parser, ts_ranges, (u32)s->win_count)) {
            s->gave_up = true;
            return ERR(err, CX_ERR_UNSUPPORTED, "invalid syntax window ranges");
        }
    } else {
        (void)ts_parser_set_included_ranges(s->parser, NULL, 0);
    }

    PROF_ZONE("parse");
    options.payload = &deadline_ns;
    options.progress_callback = out_of_time;
    tree = ts_parser_parse_with_options(s->parser, s->tree, rope_input(&text), options);
    PROF_ZONE_END();

    if (!tree) {
        // Half a parse is kept inside the parser to be taken up again;
        // this one will not be.
        ts_parser_reset(s->parser);
        // Too slow for here. In the background if there is one, from the
        // text alone: the tree there is stays, kept up with edits, and goes
        // on colouring the screen until the worker's replaces it.
        if (background) return start_parse(s, languages, text, NULL, 0, background, err);
        drop_tree(s);
        s->gave_up = true;
        return ERR(err, CX_ERR_BUSY, "Too slow to parse as %s: no syntax highlighting here",
                   s->language->name);
    }
    if (s->tree) ts_tree_delete(s->tree);
    s->tree = tree;
    s->stale = false;
    s->generation++;
    return update_layers(s, languages, scratch, text, deadline_ns, background, err);
}

// --- Highlighting ----------------------------------------------------------------

// The text of a node, in `a`. False if it is longer than a predicate has
// any business asking about, or there is no memory.
static bool node_text(Arena *a, Rope text, TSNode node, Str *out) {
    isize start = (isize)ts_node_start_byte(node), end = (isize)ts_node_end_byte(node);
    u8 *buf;
    *out = (Str){0};
    if (end > text.len) end = text.len;
    if (start > end || end - start > PREDICATE_TEXT_MAX) return false;
    if (end == start) return true;
    buf = arena_push(a, (usize)(end - start), 1);
    if (!buf) return false;
    rope_copy(text, start, end, buf);
    *out = (Str){buf, end - start};
    return true;
}

// The node a match gave to a capture. False if the match has none.
static bool match_node(const TSQueryMatch *match, u32 capture, TSNode *out) {
    u16 i;
    for (i = 0; i < match->capture_count; i++) {
        if (match->captures[i].index == capture) {
            *out = match->captures[i].node;
            return true;
        }
    }
    return false;
}

static bool predicate_holds(LanguagePredicate *p, const TSQueryMatch *match, Arena *scratch,
                            Rope text) {
    TSNode node, other;
    Str value, other_value;
    bool holds = false, found = false;
    isize i, from, to;

    if (p->kind == LANGUAGE_PREDICATE_NEVER) return false;
    // A predicate about a capture the match does not have says nothing.
    if (!match_node(match, p->capture, &node)) return true;
    if (p->kind == LANGUAGE_PREDICATE_HAS_PARENT || p->kind == LANGUAGE_PREDICATE_HAS_ANCESTOR) {
        for (node = ts_node_parent(node); !ts_node_is_null(node) && !holds;
             node = ts_node_parent(node)) {
            Str type = str_from_cstr(ts_node_type(node));
            for (i = 0; i < p->string_count && !holds; i++) holds = str_eq(type, p->strings[i]);
            if (p->kind == LANGUAGE_PREDICATE_HAS_PARENT) break;
        }
        return holds != p->negated;
    }
    if (p->kind == LANGUAGE_PREDICATE_KIND_EQ) {
        Str type = str_from_cstr(ts_node_type(node));
        for (i = 0; i < p->string_count && !holds; i++) holds = str_eq(type, p->strings[i]);
        return holds != p->negated;
    }
    if (!node_text(scratch, text, node, &value)) return p->negated;
    switch (p->kind) {
    case LANGUAGE_PREDICATE_EQ:
        if (!match_node(match, p->other, &other)) return true;
        holds = node_text(scratch, text, other, &other_value) && str_eq(value, other_value);
        break;
    case LANGUAGE_PREDICATE_ANY_OF:
        for (i = 0; i < p->string_count && !holds; i++) holds = str_eq(value, p->strings[i]);
        break;
    case LANGUAGE_PREDICATE_CONTAINS:
        for (i = 0; i < p->string_count && !holds; i++) {
            holds = str_find(value, p->strings[i]) >= 0;
        }
        break;
    case LANGUAGE_PREDICATE_MATCH:
        // A pattern that gives up is taken not to match.
        holds = regex_find(&p->regex, value, 0, &found, &from, &to) == CX_OK && found;
        break;
    case LANGUAGE_PREDICATE_HAS_PARENT:
    case LANGUAGE_PREDICATE_HAS_ANCESTOR:
    case LANGUAGE_PREDICATE_KIND_EQ:
    case LANGUAGE_PREDICATE_NEVER: break;
    }
    return holds != p->negated;
}

bool syntax_predicates_hold(const LanguagePredicates *list, const TSQueryMatch *match,
                            Arena *scratch, Rope text) {
    ArenaMark mark = arena_mark(scratch);
    bool holds = true;
    isize i;
    for (i = 0; i < list->len && holds; i++) {
        holds = predicate_holds(&list->items[i], match, scratch, text);
    }
    arena_rewind(mark);
    return holds;
}

// --- Layers ----------------------------------------------------------------------

static int compare_found(const void *a, const void *b, void *ctx) {
    const SyntaxLayer *x = &((const Found *)a)->layer, *y = &((const Found *)b)->layer;
    (void)ctx;
    if (x->depth != y->depth) return x->depth < y->depth ? -1 : 1;
    return x->start < y->start ? -1 : x->start > y->start;
}

// Finds the layers again, in the document's tree and then in each layer's
// as it is parsed, and parses each by `deadline_ns`, starting from the tree
// of the old layer of the same language and depth that started at the same
// place. One not parsed by then goes to the background if there is one, the
// old tree it took colouring meanwhile; with none, it is left out until the
// next change. A language with no grammar installed is no layer. Out of
// memory, the layers are dropped. See syntax_update.
static Status update_layers(Syntax *s, Languages *languages, Arena *scratch, Rope text,
                            u64 deadline_ns, const SyntaxBackground *background, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    TSParseOptions options = {0};
    Found *found = NULL;
    isize count = 0, cap = 0, i, k;
    Status st = CX_OK, load = CX_OK;
    bool late = false, waiting = false;

    s->layers_stale = false;
    if (!s->language->injections && s->layer_count == 0) return CX_OK;
    if (!s->cursor) s->cursor = ts_query_cursor_new();
    if (!s->layer_parser) s->layer_parser = ts_parser_new();
    if (!s->cursor || !s->layer_parser) st = CX_ERR_OOM;
    options.payload = &deadline_ns;
    options.progress_callback = out_of_time;

    PROF_ZONE("layers");
    for (i = -1; i < count && st == CX_OK; i++) {
        const Language *language = i < 0 ? s->language : found[i].layer.language;
        u32 depth = i < 0 ? 0 : found[i].layer.depth;
        isize first = count;
        TSQueryMatch match;

        if (i >= 0) {
            Found *f = &found[i];
            isize lo = 0, hi = s->layer_count;
            bool same = false;
            f->layer.start = f->range_count > 0 ? (isize)f->ranges[0].start_byte : 0;
            f->layer.end = f->range_count > 0 ? (isize)f->ranges[f->range_count - 1].end_byte : 0;
            f->layer.shape = (u64)f->range_count;
            for (k = 0; k < f->range_count; k++) {
                f->layer.shape = (f->layer.shape * 0x100000001B3U) ^
                                 (u64)((isize)f->ranges[k].start_byte - f->layer.start);
                f->layer.shape = (f->layer.shape * 0x100000001B3U) ^
                                 (u64)((isize)f->ranges[k].end_byte - f->layer.start);
            }
            while (lo < hi) {
                isize mid = lo + (hi - lo) / 2;
                const SyntaxLayer *old = &s->layers[mid];
                if (old->depth < depth || (old->depth == depth && old->start < f->layer.start)) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            for (k = lo; k < s->layer_count && s->layers[k].depth == depth &&
                         s->layers[k].start == f->layer.start && !f->layer.tree;
                 k++) {
                const SyntaxLayer *old = &s->layers[k];
                if (old->language != f->layer.language) continue;
                same = !old->touched && old->end == f->layer.end && old->shape == f->layer.shape;
                f->layer.tree = old->tree;
                s->layers[k].tree = NULL;
            }
            if (same && f->layer.tree) {
                f->parsed = true;
            } else if (f->range_count == 0 ||
                       !ts_parser_set_language(s->layer_parser, f->layer.language->grammar) ||
                       !ts_parser_set_included_ranges(s->layer_parser, f->ranges,
                                                      (u32)f->range_count)) {
                // No text, or ranges out of order (the matches of a combined
                // pattern need not come in order): nothing to parse.
                if (f->layer.tree) ts_tree_delete(f->layer.tree);
                f->layer.tree = NULL;
                f->parsed = true;
            } else if (!late) {
                TSTree *tree = ts_parser_parse_with_options(s->layer_parser, f->layer.tree,
                                                            rope_input(&text), options);
                if (tree) {
                    if (f->layer.tree) ts_tree_delete(f->layer.tree);
                    f->layer.tree = tree;
                    f->parsed = true;
                } else {
                    ts_parser_reset(s->layer_parser);
                    late = true;
                }
            }
            if (!f->parsed) continue;
        }
        if (!language->injections || depth == SYNTAX_LAYER_DEPTH_MAX) continue;
        if (i >= 0 && !found[i].layer.tree) continue;
        ts_query_cursor_set_byte_range(s->cursor, 0, UINT32_MAX);
        ts_query_cursor_exec(s->cursor, language->injections,
                             ts_tree_root_node(i < 0 ? s->tree : found[i].layer.tree));
        while (st == CX_OK && ts_query_cursor_next_match(s->cursor, &match)) {
            const LanguageInjection *pattern = &language->injection_patterns[match.pattern_index];
            Language *injected = NULL;
            Found *into = NULL;
            Status loaded;
            TSNode node;
            Str name = {0};
            u16 c;

            if (!syntax_predicates_hold(&language->injection_predicates[match.pattern_index],
                                        &match, scratch, text)) {
                continue;
            }
            if (pattern->language.len > 0) {
                injected = languages_by_alias(languages, pattern->language);
            } else if (match_node(&match, language->injection_language, &node) &&
                       node_text(scratch, text, node, &name)) {
                injected = languages_by_alias(languages, name);
            }
            if (!injected) continue;
            loaded = language_load(languages, injected, scratch, load == CX_OK ? err : NULL);
            if (loaded == CX_ERR_OOM) st = loaded;
            if (loaded != CX_OK && load == CX_OK) load = loaded;
            waiting = waiting || injected->state == LANGUAGE_LOADING;
            if (injected->state != LANGUAGE_READY) continue;
            for (k = first; pattern->combined && k < count && !into; k++) {
                if (found[k].combined && found[k].pattern == match.pattern_index &&
                    found[k].layer.language == injected) {
                    into = &found[k];
                }
            }
            if (!into) {
                Found fresh = {0};
                fresh.layer.language = injected;
                fresh.layer.depth = depth + 1;
                fresh.pattern = match.pattern_index;
                fresh.combined = pattern->combined;
                st = array_push_raw(scratch, &found, &count, &cap, &fresh, sizeof fresh);
                into = st == CX_OK ? &found[count - 1] : NULL;
            }
            // Each node captured as the content, without the named nodes
            // inside it unless the pattern says so: the gaps between them.
            for (c = 0; st == CX_OK && c < match.capture_count; c++) {
                TSTreeCursor cursor;
                TSRange range;
                bool child;
                node = match.captures[c].node;
                if (match.captures[c].index != language->injection_content) continue;
                range.start_byte = ts_node_start_byte(node);
                range.start_point = ts_node_start_point(node);
                cursor = ts_tree_cursor_new(node);
                child = !pattern->include_children && ts_tree_cursor_goto_first_child(&cursor);
                for (;;) {
                    TSNode next = child ? ts_tree_cursor_current_node(&cursor) : node;
                    if (child && !ts_node_is_named(next)) {
                        child = ts_tree_cursor_goto_next_sibling(&cursor);
                        continue;
                    }
                    range.end_byte = child ? ts_node_start_byte(next) : ts_node_end_byte(node);
                    range.end_point = child ? ts_node_start_point(next) : ts_node_end_point(node);
                    if (range.end_byte > range.start_byte) {
                        st = array_push_raw(scratch, &into->ranges, &into->range_count,
                                            &into->range_cap, &range, sizeof range);
                    }
                    if (!child || st != CX_OK) break;
                    if (ts_node_end_byte(next) > range.start_byte) {
                        range.start_byte = ts_node_end_byte(next);
                        range.start_point = ts_node_end_point(next);
                    }
                    child = ts_tree_cursor_goto_next_sibling(&cursor);
                }
                ts_tree_cursor_delete(&cursor);
            }
        }
    }
    PROF_ZONE_END();

    // Without a worker, what was not parsed is left out, with the layers
    // that have nothing to parse.
    for (i = 0; st == CX_OK && late && !background && i < count; i++) {
        if (found[i].parsed) continue;
        if (found[i].layer.tree) ts_tree_delete(found[i].layer.tree);
        found[i].layer.tree = NULL;
        found[i].parsed = true;
    }
    for (i = 0, k = 0; st == CX_OK && i < count; i++) {
        if (!found[i].parsed || found[i].layer.tree) found[k++] = found[i];
    }
    if (st == CX_OK) count = k;
    if (st == CX_OK) sort_array(found, count, sizeof *found, compare_found, NULL);
    if (st == CX_OK && count > 0 && !s->layers_arena.base) {
        st = arena_init(&s->layers_arena, MB(64));
    }
    if (st == CX_OK) {
        drop_layers(s);
        if (s->layers_arena.base) arena_reset(&s->layers_arena);
        if (count > 0) s->layers = ARENA_ARRAY(&s->layers_arena, SyntaxLayer, count);
        if (count > 0 && !s->layers) st = CX_ERR_OOM;
    }
    if (st != CX_OK) {
        for (i = 0; i < count; i++) {
            if (found[i].layer.tree) ts_tree_delete(found[i].layer.tree);
        }
        drop_layers(s);
        arena_rewind(mark);
        return st;
    }
    // One left to the worker has the tree of an older text meanwhile.
    for (i = 0; i < count; i++) {
        s->layers[i] = found[i].layer;
        s->layers[i].touched = !found[i].parsed;
    }
    s->layer_count = count;
    s->layers_stale = waiting;
    if (late && background) {
        st = start_parse(s, languages, text, found, count, background, load == CX_OK ? err : NULL);
    }
    arena_rewind(mark);
    return st != CX_OK ? st : load;
}

// Draws the brackets of the tree under `root` that lie in [from, to) in the
// scopes of rainbow brackets (see syntax_highlight), into `scopes`, which is
// for [from, to). `cur` and `entry` are SYNTAX_RAINBOW_LEVELS counters of
// scratch: for the children of the node at each level, the brackets open
// around them now and when the first of them was reached.
static void paint_rainbow(const Language *painter, TSNode root, Rope text, isize from, isize to,
                          u32 *cur, u32 *entry, u8 *scopes) {
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    isize level = 0;
    cur[0] = entry[0] = 0;
    for (;;) {
        TSNode node = ts_tree_cursor_current_node(&cursor);
        isize start = (isize)ts_node_start_byte(node), end = (isize)ts_node_end_byte(node);
        u8 b = 0;
        bool opens = false, closes = false;
        if (end == start + 1 && !ts_node_is_named(node) && ts_node_child_count(node) == 0) {
            b = rope_byte_at(text, start);
            opens = b == '(' || b == '[' || b == '{';
            closes = b == ')' || b == ']' || b == '}';
        }
        if (opens || (closes && cur[level] > entry[level])) {
            u32 depth = opens ? cur[level]++ : --cur[level];
            if (start >= from && start < to) {
                scopes[start - from] = painter->rainbow_scope[depth % painter->rainbow_count];
            }
        } else if (end > from && start < to && !ts_node_is_error(node) &&
                   level + 1 < SYNTAX_RAINBOW_LEVELS && ts_node_child_count(node) > 0) {
            bool entered = ts_node_child_count(node) > SYNTAX_RAINBOW_CHILDREN
                               ? ts_tree_cursor_goto_first_child_for_byte(&cursor, (u32)from) >= 0
                               : ts_tree_cursor_goto_first_child(&cursor);
            if (entered) {
                level++;
                cur[level] = entry[level] = cur[level - 1];
                continue;
            }
        }
        for (;;) {
            if (start < to && ts_tree_cursor_goto_next_sibling(&cursor)) break;
            if (!ts_tree_cursor_goto_parent(&cursor)) {
                ts_tree_cursor_delete(&cursor);
                return;
            }
            level--;
            start = (isize)ts_node_start_byte(ts_tree_cursor_current_node(&cursor));
        }
    }
}

Status syntax_highlight(Syntax *s, Arena *a, Rope text, isize from, isize to, u8 **out_scopes) {
    const Language *language = s->language;
    u32 *rainbow_cur = NULL, *rainbow_entry = NULL;
    isize count = to - from, k;
    // For each byte painted so far: the priority of the pattern that
    // captured it (0 for a byte not painted yet), how deep a layer it is
    // in, how long the node is, and which pattern that was. A later capture
    // paints over an earlier one only if its priority is higher or, with
    // the same, its layer is deeper or, with the same, its node is smaller
    // or, with the same again, its pattern comes later.
    u32 *painted_len;
    u16 *painted_pattern;
    u8 *painted_priority;
    u8 *painted_depth;
    u8 *scopes;
    ArenaMark mark;
    TSQueryMatch match;
    u32 capture_index;

    *out_scopes = NULL;
    ASSERT(from >= 0 && from <= to && to <= text.len);
    if (!s->tree || !language->highlights || count == 0 ||
        (s->windowed && !syntax_overlaps(s, from, to))) {
        return CX_OK;
    }
    if (s->cache && s->cache_generation == s->generation && s->cache_from == from &&
        s->cache_to == to && s->cache_query == (const void *)language->highlights &&
        s->cache_scopes_version == language->scopes_version && s->cache_rainbow == s->rainbow) {
        scopes = arena_push(a, (usize)count, 1);
        if (!scopes) return CX_ERR_OOM;
        memcpy(scopes, s->cache, (usize)count);
        *out_scopes = scopes;
        return CX_OK;
    }
    if (!s->cursor) {
        s->cursor = ts_query_cursor_new();
        if (!s->cursor) return CX_ERR_OOM;
    }
    scopes = arena_push_zero(a, (usize)count, 1);
    if (!scopes) return CX_ERR_OOM;
    mark = arena_mark(a);
    painted_len = ARENA_ARRAY(a, u32, count);
    painted_pattern = ARENA_ARRAY(a, u16, count);
    painted_priority = arena_push_zero(a, (usize)count, 1);
    painted_depth = arena_push_zero(a, (usize)count, 1);
    if (s->rainbow && language->rainbow_count > 0) {
        rainbow_cur = ARENA_ARRAY(a, u32, SYNTAX_RAINBOW_LEVELS);
        rainbow_entry = ARENA_ARRAY(a, u32, SYNTAX_RAINBOW_LEVELS);
    }
    if (!painted_len || !painted_pattern || !painted_priority || !painted_depth ||
        (s->rainbow && language->rainbow_count > 0 && (!rainbow_cur || !rainbow_entry))) {
        arena_rewind(mark);
        return CX_ERR_OOM;
    }

    PROF_ZONE("highlight");
    for (k = -1; k < s->layer_count; k++) {
        const Language *painter = k < 0 ? language : s->layers[k].language;
        TSTree *tree = k < 0 ? s->tree : s->layers[k].tree;
        u8 depth = k < 0 ? 0 : (u8)s->layers[k].depth;
        TSNode root;
        if (!tree || !painter->highlights) continue;
        root = ts_tree_root_node(tree);
        if ((isize)ts_node_end_byte(root) <= from || (isize)ts_node_start_byte(root) >= to) {
            continue;
        }
        ts_query_cursor_set_byte_range(s->cursor, (u32)from, (u32)to);
        ts_query_cursor_exec(s->cursor, painter->highlights, root);
        while (ts_query_cursor_next_capture(s->cursor, &match, &capture_index)) {
            TSQueryCapture capture = match.captures[capture_index];
            isize start = (isize)ts_node_start_byte(capture.node);
            isize end = (isize)ts_node_end_byte(capture.node);
            u32 len = (u32)(end - start);
            u8 scope = painter->capture_scope[capture.index];
            u8 priority = painter->pattern_priority[match.pattern_index];
            isize i;

            if (!syntax_predicates_hold(&painter->predicates[match.pattern_index], &match, a,
                                        text)) {
                ts_query_cursor_remove_match(s->cursor, match.id);
                continue;
            }
            if (scope == SCOPE_NONE && !painter->capture_clears[capture.index]) continue;
            start = num_max(start, from);
            end = num_min(end, to);
            for (i = start - from; i < end - from; i++) {
                bool over =
                    priority > painted_priority[i] ||
                    (priority == painted_priority[i] &&
                     (depth > painted_depth[i] ||
                      (depth == painted_depth[i] &&
                       (len < painted_len[i] ||
                        (len == painted_len[i] && match.pattern_index >= painted_pattern[i])))));
                if (!over) continue;
                scopes[i] = scope;
                painted_len[i] = len;
                painted_pattern[i] = match.pattern_index;
                painted_priority[i] = priority;
                painted_depth[i] = depth;
            }
        }
        if (rainbow_cur && painter->rainbow_count > 0) {
            paint_rainbow(painter, root, text, from, to, rainbow_cur, rainbow_entry, scopes);
        }
    }
    PROF_ZONE_END();
    // A use of a name whose definition is known is drawn as that kind of
    // definition is (a parameter as a parameter), as a capture of its own
    // node at LANGUAGE_PRIORITY would be, but only over nothing or over
    // "variable": the highlight query is not overruled where it says more.
    if (language->locals) {
        LocalsUse *uses;
        isize use_count, u;
        Status st = locals_uses(s, a, text, from, to, &uses, &use_count);
        if (st != CX_OK) {
            arena_rewind(mark);
            return st;
        }
        for (u = 0; u < use_count; u++) {
            u8 scope = language->local_scope[uses[u].kind];
            isize i, end = num_min(uses[u].to, to);
            for (i = num_max(uses[u].from, from) - from; scope && i < end - from; i++) {
                if (painted_depth[i] == 0 && painted_priority[i] <= LANGUAGE_PRIORITY &&
                    (painted_priority[i] == 0 ||
                     (language->variable_scope != 0 && scopes[i] == language->variable_scope))) {
                    scopes[i] = scope;
                }
            }
        }
    }
    arena_rewind(mark);
    if (s->windowed) {
        isize idx = 0;
        for (k = 0; k < s->win_count && idx < count; k++) {
            isize w_from = s->win_spans[k].from - from;
            isize w_to = s->win_spans[k].to - from;
            if (w_to <= idx) continue;
            if (w_from > idx) memset(scopes + idx, 0, (usize)(num_min(w_from, count) - idx));
            idx = num_max(idx, num_min(w_to, count));
        }
        if (idx < count) memset(scopes + idx, 0, (usize)(count - idx));
    }
    s->highlight_runs++;
    s->cache = NULL;
    if (count <= (isize)SYNTAX_CACHE_BYTES) {
        if (!s->cache_arena.base && arena_init(&s->cache_arena, MB(1)) != CX_OK) {
            s->cache_arena = (Arena){0};
        }
        if (s->cache_arena.base) {
            arena_reset(&s->cache_arena);
            s->cache = arena_push(&s->cache_arena, (usize)count, 1);
        }
        if (s->cache) {
            memcpy(s->cache, scopes, (usize)count);
            s->cache_from = from;
            s->cache_to = to;
            s->cache_generation = s->generation;
            s->cache_query = language->highlights;
            s->cache_scopes_version = language->scopes_version;
            s->cache_rainbow = s->rainbow;
        }
    }
    *out_scopes = scopes;
    return CX_OK;
}

// --- Walking the tree ------------------------------------------------------------

static bool node_is(TSNode node, isize from, isize to) {
    return (isize)ts_node_start_byte(node) == from && (isize)ts_node_end_byte(node) == to;
}

// The smallest node that holds all of [from, to).
static TSNode node_around(const Syntax *s, isize from, isize to) {
    return ts_node_descendant_for_byte_range(ts_tree_root_node(s->tree), (u32)from, (u32)to);
}

// The first child of `node` that is not just `node` again under another
// name (a node with a single child covers the same text as the child).
// Named children are preferred: the others are punctuation and keywords.
static TSNode first_smaller_child(TSNode node) {
    isize from = (isize)ts_node_start_byte(node), to = (isize)ts_node_end_byte(node);
    for (;;) {
        TSNode child = ts_node_named_child(node, 0);
        if (ts_node_is_null(child)) child = ts_node_child(node, 0);
        if (ts_node_is_null(child) || !node_is(child, from, to)) return child;
        node = child;
    }
}

// The nearest named sibling of `node` in one direction. If it has none,
// that of its parent, and so on up.
static TSNode sibling_of(TSNode node, bool next) {
    while (!ts_node_is_null(node)) {
        TSNode sibling = next ? ts_node_next_named_sibling(node) : ts_node_prev_named_sibling(node);
        if (!ts_node_is_null(sibling)) return sibling;
        node = ts_node_parent(node);
    }
    return node;
}

bool syntax_step(const Syntax *s, SyntaxStep step, isize from, isize to, isize *out_from,
                 isize *out_to) {
    TSNode node;
    isize res_from, res_to;
    *out_from = from;
    *out_to = to;
    if (!syntax_is_current(s) || from < 0 || from > to || !syntax_covers(s, from, to)) {
        return false;
    }
    node = node_around(s, from, to);
    switch (step) {
    case SYNTAX_PARENT:
        // Out to the node the range lies in, or if it is a node already,
        // to the nearest one above that covers more.
        while (!ts_node_is_null(node) && node_is(node, from, to)) node = ts_node_parent(node);
        break;
    case SYNTAX_FIRST_CHILD:
        // A range that is not a node has no children to go into.
        if (!node_is(node, from, to)) return false;
        node = first_smaller_child(node);
        break;
    case SYNTAX_NEXT_SIBLING: node = sibling_of(node, true); break;
    case SYNTAX_PREV_SIBLING: node = sibling_of(node, false); break;
    }
    if (ts_node_is_null(node)) return false;
    res_from = (isize)ts_node_start_byte(node);
    res_to = (isize)ts_node_end_byte(node);
    if (!syntax_covers(s, res_from, res_to)) return false;
    *out_from = res_from;
    *out_to = res_to;
    return true;
}

Status syntax_scopes_at(Syntax *s, Arena *a, Rope text, isize pos, bool winner_only, Str *out) {
    enum { SEEN_MAX = 32 };
    const Language *language = s->language;
    Str seen[SEEN_MAX], best = {0};
    isize seen_count = 0, k;
    u32 best_len = 0;
    u16 best_pattern = 0;
    u8 best_priority = 0, best_depth = 0;
    TSQueryMatch match;
    u32 capture_index;
    StrBuf names;

    *out = (Str){0};
    ASSERT(pos >= 0 && pos <= text.len);
    if (!s->tree || !language->highlights || pos >= text.len ||
        !syntax_covers(s, pos, pos + 1)) {
        return CX_OK;
    }
    if (!s->cursor) {
        s->cursor = ts_query_cursor_new();
        if (!s->cursor) return CX_ERR_OOM;
    }
    strbuf_init(&names, a);
    for (k = -1; k < s->layer_count; k++) {
        const Language *painter = k < 0 ? language : s->layers[k].language;
        TSTree *tree = k < 0 ? s->tree : s->layers[k].tree;
        u8 depth = k < 0 ? 0 : (u8)s->layers[k].depth;
        if (!tree || !painter->highlights) continue;
        ts_query_cursor_set_byte_range(s->cursor, (u32)pos, (u32)pos + 1);
        ts_query_cursor_exec(s->cursor, painter->highlights, ts_tree_root_node(tree));
        while (ts_query_cursor_next_capture(s->cursor, &match, &capture_index)) {
            TSQueryCapture capture = match.captures[capture_index];
            u32 name_len;
            const char *chars =
                ts_query_capture_name_for_id(painter->highlights, capture.index, &name_len);
            Str name = {(const u8 *)chars, (isize)name_len};
            u32 len = ts_node_end_byte(capture.node) - ts_node_start_byte(capture.node);
            u8 priority = painter->pattern_priority[match.pattern_index];
            bool listed = false, over;
            isize i;

            if ((isize)ts_node_start_byte(capture.node) > pos ||
                (isize)ts_node_end_byte(capture.node) <= pos) {
                continue;
            }
            if (!syntax_predicates_hold(&painter->predicates[match.pattern_index], &match, a, text)) {
                ts_query_cursor_remove_match(s->cursor, match.id);
                continue;
            }
            if (painter->capture_scope[capture.index] == SCOPE_NONE &&
                !painter->capture_clears[capture.index]) {
                continue;
            }
            over = seen_count == 0 || priority > best_priority ||
                   (priority == best_priority &&
                    (depth > best_depth ||
                     (depth == best_depth &&
                      (len < best_len || (len == best_len && match.pattern_index >= best_pattern)))));
            if (over) {
                best = name;
                best_len = len;
                best_pattern = (u16)match.pattern_index;
                best_priority = priority;
                best_depth = depth;
            }
            for (i = 0; i < seen_count && !listed; i++) listed = str_eq(seen[i], name);
            if (listed || seen_count == SEEN_MAX) continue;
            seen[seen_count++] = name;
            if (!winner_only) {
                TRY(strbuf_append(&names, name));
                TRY(strbuf_append_byte(&names, '\n'));
            }
        }
    }
    if (winner_only) {
        *out = best;
        return CX_OK;
    }
    *out = strbuf_str(&names);
    return CX_OK;
}

Status syntax_subtree(const Syntax *s, Arena *a, isize from, isize to, Str *out) {
    TSNode node;
    TSTreeCursor cursor;
    StrBuf text;
    isize depth = 0;
    bool descend = true;

    *out = (Str){0};
    if (!syntax_is_current(s) || from < 0 || from > to || !syntax_covers(s, from, to)) {
        return CX_OK;
    }
    node = node_around(s, from, to);
    if (ts_node_is_null(node)) return CX_OK;
    strbuf_init(&text, a);
    cursor = ts_tree_cursor_new(node);
    for (;;) {
        TSNode at = ts_tree_cursor_current_node(&cursor);
        bool named = ts_node_is_named(at);
        Status st = CX_OK;
        if (text.len > (isize)SYNTAX_SUBTREE_BYTES) {
            st = strbuf_append(&text, S("\n..."));
            ts_tree_cursor_delete(&cursor);
            TRY(st);
            break;
        }
        if (descend && named) {
            const char *field = ts_tree_cursor_current_field_name(&cursor);
            if (text.len > 0) st = strbuf_append_byte(&text, '\n');
            if (st == CX_OK) st = strbuf_appendf(&text, "%*s", (int)(depth * 2), "");
            if (st == CX_OK && field) st = strbuf_appendf(&text, "%s: ", field);
            if (st == CX_OK) st = strbuf_appendf(&text, "(%s", ts_node_type(at));
            depth++;
        }
        if (st == CX_OK && descend && ts_tree_cursor_goto_first_child(&cursor)) continue;
        if (st == CX_OK && named) {
            st = strbuf_append_byte(&text, ')');
            depth--;
        }
        if (st != CX_OK) {
            ts_tree_cursor_delete(&cursor);
            return st;
        }
        if (ts_tree_cursor_goto_next_sibling(&cursor)) {
            descend = true;
            continue;
        }
        if (!ts_tree_cursor_goto_parent(&cursor)) break;
        descend = false;
    }
    ts_tree_cursor_delete(&cursor);
    *out = strbuf_str(&text);
    return CX_OK;
}

// What a node of type `type` is to a bracket count: 1 for a string, a
// character literal or a comment; -1 for what is substituted into a string,
// which is code again; 0 for anything else.
static int literal_kind(const char *type) {
    static const char *const LITERALS[] = {"string", "comment", "char_literal", "character_literal",
                                           "rune_literal"};
    usize i;
    if (strstr(type, "interpolation") || strstr(type, "substitution")) return -1;
    for (i = 0; i < ARRAY_COUNT(LITERALS); i++) {
        if (strstr(type, LITERALS[i])) return 1;
    }
    return 0;
}

bool syntax_in_literal(const Syntax *s, isize pos) {
    TSNode node;
    if (!syntax_is_current(s) || pos < 0 || !syntax_covers(s, pos, pos + 1)) return false;
    for (node = node_around(s, pos, pos + 1); !ts_node_is_null(node);
         node = ts_node_parent(node)) {
        int kind = literal_kind(ts_node_type(node));
        if (kind != 0) return kind > 0;
    }
    return false;
}

// --- Pairs -----------------------------------------------------------------------

// The most brackets open at once among the children of one node.
#define PAIR_DEPTH_MAX 64

typedef enum TreePair {
    TREE_PAIR_NONE,    // there is no such pair
    TREE_PAIR_FOUND,   // there is, at *out_open and *out_close
    TREE_PAIR_UNKNOWN  // the tree cannot say: an error node, or brackets nested too deep
} TreePair;

static bool count_skips_literal(const void *syntax, isize pos) {
    return syntax_in_literal(syntax, pos);
}

// The pair around [from, to) (from < to) as the tree has it, for syntax_pair.
// From the smallest node that holds the range, out to the root: at each node
// its children that are one character long and a delimiter, paired as they
// open and close; and, until a string or a comment has been passed (or what
// is substituted into one), the delimiters in a leaf or a literal counted
// within it, which the grammar does not make tokens of.
static TreePair tree_pair(const Syntax *s, Rope text, isize from, isize to, u32 open, u32 close,
                          isize *out_open, isize *out_close) {
    TSTreeCursor cursor;
    TreePair answer = TREE_PAIR_NONE;
    bool decided = false;
    if (!syntax_covers(s, from, to)) return TREE_PAIR_UNKNOWN;
    cursor = ts_tree_cursor_new(ts_tree_root_node(s->tree));
    while (ts_tree_cursor_goto_first_child_for_byte(&cursor, (u32)from) >= 0) {
        TSNode child = ts_tree_cursor_current_node(&cursor);
        if ((isize)ts_node_start_byte(child) > from || (isize)ts_node_end_byte(child) < to) {
            ts_tree_cursor_goto_parent(&cursor);
            break;
        }
    }
    for (;;) {
        TSNode node = ts_tree_cursor_current_node(&cursor);
        isize stack[PAIR_DEPTH_MAX], depth = 0;
        int kind;
        if (ts_node_is_error(node)) {
            answer = TREE_PAIR_UNKNOWN;
            goto done;
        }
        if (ts_tree_cursor_goto_first_child(&cursor)) {
            do {
                TSNode child = ts_tree_cursor_current_node(&cursor);
                isize at = (isize)ts_node_start_byte(child);
                u32 partner_open, partner_close;
                u8 b;
                bool opens, closes;
                if (at >= to && depth == 0) break;
                if ((isize)ts_node_end_byte(child) != at + 1 || ts_node_child_count(child) > 0) {
                    continue;
                }
                b = rope_byte_at(text, at);
                opens = open ? b == open : b == '(' || b == '[' || b == '{';
                closes = open ? b == close : b == ')' || b == ']' || b == '}';
                if (closes && depth > 0 &&
                    textobject_delimiters(rope_byte_at(text, stack[depth - 1]), &partner_open,
                                          &partner_close) &&
                    partner_close == b) {
                    isize opened = stack[--depth];
                    if (opened <= from && to <= at + 1) {
                        *out_open = opened;
                        *out_close = at;
                        answer = TREE_PAIR_FOUND;
                        goto done;
                    }
                } else if (opens) {
                    if (depth == PAIR_DEPTH_MAX) {
                        answer = TREE_PAIR_UNKNOWN;
                        goto done;
                    }
                    stack[depth++] = at;
                }
            } while (ts_tree_cursor_goto_next_sibling(&cursor));
            ts_tree_cursor_goto_parent(&cursor);
        }
        kind = decided ? 0 : literal_kind(ts_node_type(node));
        if (!decided && (kind > 0 || ts_node_child_count(node) == 0) &&
            textobject_pair_within(text, (isize)ts_node_start_byte(node),
                                   (isize)ts_node_end_byte(node), from, to, open, close, NULL,
                                   NULL, out_open, out_close)) {
            answer = TREE_PAIR_FOUND;
            goto done;
        }
        decided = decided || kind != 0;
        if (!ts_tree_cursor_goto_parent(&cursor)) break;
    }
done:
    ts_tree_cursor_delete(&cursor);
    return answer;
}

bool syntax_pair(const Syntax *s, Rope text, isize from, isize to, u32 open, u32 close,
                 isize *out_open, isize *out_close) {
    bool current = syntax_is_current(s);
    TreePair answer = TREE_PAIR_UNKNOWN;
    ASSERT(from >= 0 && from <= to && to <= text.len);
    *out_open = *out_close = from;
    if (current && to == from && to < text.len) to = from + 1;
    if (current && to > from) {
        answer = tree_pair(s, text, from, to, open, close, out_open, out_close);
    }
    if (answer != TREE_PAIR_UNKNOWN) return answer == TREE_PAIR_FOUND;
    return textobject_pair_within(
        text, 0, text.len, from, to, open, close,
        current && syntax_covers(s, from, to) ? count_skips_literal : NULL, s, out_open,
        out_close);
}

bool syntax_matching_bracket(const Syntax *s, Rope text, isize pos, isize from, isize to,
                             isize *out) {
    u32 open, close;
    isize opened, closed;
    *out = pos;
    if (pos >= text.len || !textobject_delimiters(rope_byte_at(text, pos), &open, &close) ||
        open == close) {
        return false;
    }
    if (!syntax_is_current(s) || !syntax_covers(s, pos, pos + 1)) {
        return textobject_matching_bracket(text, pos, from, to, out);
    }
    switch (tree_pair(s, text, pos, pos + 1, open, close, &opened, &closed)) {
    case TREE_PAIR_FOUND:
        if (opened != pos && closed != pos) return false;
        *out = opened == pos ? closed : opened;
        return true;
    case TREE_PAIR_NONE: return false;
    case TREE_PAIR_UNKNOWN: break;
    }
    return textobject_matching_bracket_skipping(
        text, pos, from, to, syntax_covers(s, from, to) ? count_skips_literal : NULL, s, out);
}

Status syntax_nodes(const Syntax *s, Arena *a, SyntaxSet set, isize from, isize to,
                    SyntaxSpan **out_spans, isize *out_count) {
    TSNode node, parent;
    SyntaxSpan *spans;
    u32 count, i;

    *out_spans = NULL;
    *out_count = 0;
    if (!syntax_is_current(s) || from < 0 || from > to || !syntax_covers(s, from, to)) {
        return CX_OK;
    }
    node = node_around(s, from, to);
    // The children of the node the range is, or its sisters and itself:
    // the children of the node above it. (Above the first that covers
    // more: see first_smaller_child.)
    parent = node;
    if (set == SYNTAX_SIBLINGS) {
        isize node_from = (isize)ts_node_start_byte(node), node_to = (isize)ts_node_end_byte(node);
        while (!ts_node_is_null(parent) && node_is(parent, node_from, node_to)) {
            parent = ts_node_parent(parent);
        }
    } else if (!node_is(node, from, to)) {
        return CX_OK;
    }
    if (ts_node_is_null(parent)) return CX_OK;
    count = ts_node_named_child_count(parent);
    if (count == 0) return CX_OK;
    spans = ARENA_ARRAY(a, SyntaxSpan, count);
    if (!spans) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        TSNode child = ts_node_named_child(parent, i);
        spans[i].from = (isize)ts_node_start_byte(child);
        spans[i].to = (isize)ts_node_end_byte(child);
    }
    *out_spans = spans;
    *out_count = (isize)count;
    return CX_OK;
}

// --- Node inspection and ad-hoc queries ------------------------------------------

static u32 node_depth(TSNode node) {
    u32 d = 0;
    for (node = ts_node_parent(node); !ts_node_is_null(node); node = ts_node_parent(node)) d++;
    return d;
}

static void fill_node_info(TSNode node, u32 depth, SyntaxNodeInfo *out) {
    out->type = ts_node_type(node);
    out->from = (isize)ts_node_start_byte(node);
    out->to = (isize)ts_node_end_byte(node);
    out->depth = depth;
    out->named = ts_node_is_named(node);
    out->has_error = ts_node_has_error(node);
    out->is_missing = ts_node_is_missing(node);
}

// Locates the exact node at `(from, to, depth)`, or the deepest node covering
// `[from, to)` when `depth == UINT32_MAX`.
static TSNode find_node_at_depth(const Syntax *s, isize from, isize to, u32 depth,
                                 bool named_only) {
    TSNode root = ts_tree_root_node(s->tree);
    isize root_end = (isize)ts_node_end_byte(root);
    TSNode node;
    u32 cur_depth;

    from = num_clamp(from, 0, root_end);
    to = num_clamp(to, from, root_end);
    if (depth == UINT32_MAX) {
        if (to == from && to < root_end) to = from + 1;
        return named_only ? ts_node_named_descendant_for_byte_range(root, (u32)from, (u32)to)
                          : ts_node_descendant_for_byte_range(root, (u32)from, (u32)to);
    }
    node = ts_node_descendant_for_byte_range(root, (u32)from, (u32)to);
    if (ts_node_is_null(node)) return node;
    cur_depth = node_depth(node);
    while (cur_depth > depth && !ts_node_is_null(node)) {
        node = ts_node_parent(node);
        cur_depth--;
    }
    if (cur_depth != depth) return ts_node_parent(root);
    return node;
}

bool syntax_node_at(const Syntax *s, isize from, isize to, bool named_only, SyntaxNodeInfo *out) {
    TSNode node;

    *out = (SyntaxNodeInfo){0};
    if (!s->tree || !syntax_covers(s, from, to)) return false;
    node = find_node_at_depth(s, from, to, UINT32_MAX, named_only);
    if (ts_node_is_null(node)) return false;
    if (!syntax_covers(s, (isize)ts_node_start_byte(node), (isize)ts_node_end_byte(node))) {
        return false;
    }
    fill_node_info(node, node_depth(node), out);
    return true;
}

bool syntax_node_step_info(const Syntax *s, SyntaxStep step, isize from, isize to, u32 depth,
                           bool named_only, SyntaxNodeInfo *out) {
    TSNode node;

    *out = (SyntaxNodeInfo){0};
    if (!s->tree || !syntax_covers(s, from, to)) return false;
    node = find_node_at_depth(s, from, to, depth, named_only);
    if (ts_node_is_null(node)) return false;
    switch (step) {
    case SYNTAX_PARENT:
        node = ts_node_parent(node);
        if (named_only) {
            while (!ts_node_is_null(node) && !ts_node_is_named(node)) {
                node = ts_node_parent(node);
            }
        }
        break;
    case SYNTAX_FIRST_CHILD:
        node = named_only ? ts_node_named_child(node, 0) : ts_node_child(node, 0);
        break;
    case SYNTAX_NEXT_SIBLING:
        node = named_only ? ts_node_next_named_sibling(node) : ts_node_next_sibling(node);
        break;
    case SYNTAX_PREV_SIBLING:
        node = named_only ? ts_node_prev_named_sibling(node) : ts_node_prev_sibling(node);
        break;
    }
    if (ts_node_is_null(node)) return false;
    if (!syntax_covers(s, (isize)ts_node_start_byte(node), (isize)ts_node_end_byte(node))) {
        return false;
    }
    fill_node_info(node, node_depth(node), out);
    return true;
}

Status syntax_node_children_info(const Syntax *s, Arena *a, isize from, isize to, u32 depth,
                                 bool named_only, SyntaxNodeInfo **out_items, isize *out_count) {
    TSNode node;
    SyntaxNodeInfo *items;
    u32 count, child_depth, i;

    *out_items = NULL;
    *out_count = 0;
    if (!s->tree || !syntax_covers(s, from, to)) return CX_OK;
    node = find_node_at_depth(s, from, to, depth, named_only);
    if (ts_node_is_null(node)) return CX_OK;
    count = named_only ? ts_node_named_child_count(node) : ts_node_child_count(node);
    if (count == 0) return CX_OK;
    items = ARENA_ARRAY(a, SyntaxNodeInfo, (isize)count);
    if (!items) return CX_ERR_OOM;
    child_depth = node_depth(node) + 1;
    for (i = 0; i < count; i++) {
        TSNode child = named_only ? ts_node_named_child(node, i) : ts_node_child(node, i);
        fill_node_info(child, child_depth, &items[i]);
    }
    *out_items = items;
    *out_count = (isize)count;
    return CX_OK;
}

static const char *syntax_query_error_name(TSQueryError error) {
    switch (error) {
    case TSQueryErrorNone: return "invalid query";
    case TSQueryErrorSyntax: return "syntax error";
    case TSQueryErrorNodeType: return "unknown node type";
    case TSQueryErrorField: return "unknown field name";
    case TSQueryErrorCapture: return "unknown capture name";
    case TSQueryErrorStructure: return "impossible pattern structure";
    case TSQueryErrorLanguage: return "incompatible grammar";
    }
    return "invalid query";
}

static Str syntax_query_string(const TSQuery *query, u32 id) {
    u32 len = 0;
    const char *text = ts_query_string_value_for_id(query, id, &len);
    return (Str){(const u8 *)text, (isize)len};
}

// Parses one predicate of an ad-hoc query into `out`, allocating its slices in
// `scratch`. Directives (not ending in '?') are ignored; unknown '?' predicates
// compile to LANGUAGE_PREDICATE_NEVER.
static Status parse_adhoc_predicate(Arena *scratch, const TSQuery *query,
                                    const TSQueryPredicateStep *steps, u32 count,
                                    LanguagePredicates *out, Err *err) {
    static const struct {
        Str name;
        LanguagePredicateKind kind;
    } LISTS[] = {{S_INIT("any-of?"), LANGUAGE_PREDICATE_ANY_OF},
                 {S_INIT("eq?"), LANGUAGE_PREDICATE_ANY_OF},
                 {S_INIT("contains?"), LANGUAGE_PREDICATE_CONTAINS},
                 {S_INIT("has-parent?"), LANGUAGE_PREDICATE_HAS_PARENT},
                 {S_INIT("has-ancestor?"), LANGUAGE_PREDICATE_HAS_ANCESTOR},
                 {S_INIT("kind-eq?"), LANGUAGE_PREDICATE_KIND_EQ}};
    LanguagePredicate pred = {0};
    Str name;
    u32 i;
    usize k;
    bool eq, match, lua, listed = false;

    if (count == 0 || steps[0].type != TSQueryPredicateStepTypeString) return CX_OK;
    name = syntax_query_string(query, steps[0].value_id);
    if (name.len > 4 && str_starts_with(name, S("not-"))) {
        pred.negated = true;
        name = (Str){name.ptr + 4, name.len - 4};
    }
    eq = str_eq(name, S("eq?"));
    lua = str_eq(name, S("lua-match?"));
    match = lua || str_eq(name, S("match?"));
    for (k = 0; k < ARRAY_COUNT(LISTS); k++) {
        if (!str_eq(name, LISTS[k].name)) continue;
        pred.kind = LISTS[k].kind;
        listed = true;
    }
    if (!match && !listed) {
        if (name.len == 0 || name.ptr[name.len - 1] != '?') return CX_OK;
        pred.kind = LANGUAGE_PREDICATE_NEVER;
        return ARRAY_PUSH(scratch, out, &pred);
    }
    if (count < 3 || steps[1].type != TSQueryPredicateStepTypeCapture) {
        return ERR(err, CX_ERR_INVALID_ARG, "#%.*s requires a capture and an argument",
                   (int)name.len, (const char *)name.ptr);
    }
    pred.capture = steps[1].value_id;
    if (eq && count == 3 && steps[2].type == TSQueryPredicateStepTypeCapture) {
        pred.kind = LANGUAGE_PREDICATE_EQ;
        pred.other = steps[2].value_id;
        return ARRAY_PUSH(scratch, out, &pred);
    }
    for (i = 2; i < count; i++) {
        if (steps[i].type != TSQueryPredicateStepTypeString || ((eq || match) && count != 3)) {
            return ERR(err, CX_ERR_INVALID_ARG, "#%.*s received an unsupported argument",
                       (int)name.len, (const char *)name.ptr);
        }
    }
    if (match) {
        Str pattern = syntax_query_string(query, steps[2].value_id);
        pred.kind = LANGUAGE_PREDICATE_MATCH;
        if (lua) {
            StrBuf made;
            Status st;
            strbuf_init(&made, scratch);
            st = regex_from_lua_pattern(&made, pattern);
            if (st != CX_OK && st != CX_ERR_OOM) {
                return ERR(err, st, "#lua-match? pattern is invalid: %.*s", (int)pattern.len,
                           (const char *)pattern.ptr);
            }
            TRY(st);
            pattern = strbuf_str(&made);
        }
        TRY(regex_compile(pattern, 0, &pred.regex, err));
        if (ARRAY_PUSH(scratch, out, &pred) != CX_OK) {
            regex_destroy(&pred.regex);
            return CX_ERR_OOM;
        }
        return CX_OK;
    }
    pred.string_count = (isize)count - 2;
    pred.strings = ARENA_ARRAY(scratch, Str, pred.string_count);
    if (!pred.strings) return CX_ERR_OOM;
    for (i = 2; i < count; i++) pred.strings[i - 2] = syntax_query_string(query, steps[i].value_id);
    return ARRAY_PUSH(scratch, out, &pred);
}

typedef ARRAY_OF(SyntaxCapture) SyntaxCaptures;

Status syntax_query_range(Syntax *s, Arena *a, Arena *scratch, Rope text, Str query_scm, isize from,
                          isize to, SyntaxCapture **out_items, isize *out_count, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    TSQuery *query = NULL;
    TSQueryCursor *cursor = NULL;
    LanguagePredicates *preds = NULL;
    u32 pred_count = 0, p, err_off = 0, capture_index = 0;
    TSQueryError err_type = TSQueryErrorNone;
    SyntaxCaptures captures = {0};
    TSNode root;
    TSQueryMatch match;
    isize limit, i;
    Status st = CX_OK;

    *out_items = NULL;
    *out_count = 0;
    if (!s->tree || !s->language || !s->language->grammar || query_scm.len == 0) return CX_OK;
    if (query_scm.len > (isize)UINT32_MAX) {
        return ERR(err, CX_ERR_INVALID_ARG, "query is too large");
    }

    query = ts_query_new(s->language->grammar, (const char *)query_scm.ptr, (u32)query_scm.len,
                         &err_off, &err_type);
    if (!query) {
        isize line = 1, col = 1;
        isize off = num_min((isize)err_off, query_scm.len);
        for (i = 0; i < off; i++) {
            if (query_scm.ptr[i] == '\n') {
                line++;
                col = 1;
            } else {
                col++;
            }
        }
        st = ERR(err, CX_ERR_INVALID_ARG, "query error at line %d, col %d (offset %u): %s",
                 (int)line, (int)col, (unsigned)err_off, syntax_query_error_name(err_type));
        goto done;
    }

    pred_count = ts_query_pattern_count(query);
    if (pred_count > 0) {
        preds = arena_push_zero(scratch, sizeof(LanguagePredicates) * (usize)pred_count,
                                _Alignof(LanguagePredicates));
        if (!preds) {
            st = CX_ERR_OOM;
            goto done;
        }
        for (p = 0; p < pred_count; p++) {
            u32 step_count = 0, start = 0, k;
            const TSQueryPredicateStep *steps =
                ts_query_predicates_for_pattern(query, p, &step_count);
            for (k = 0; k < step_count; k++) {
                if (steps[k].type != TSQueryPredicateStepTypeDone) continue;
                st = parse_adhoc_predicate(scratch, query, steps + start, k - start, &preds[p],
                                           err);
                if (st != CX_OK) goto done;
                start = k + 1;
            }
        }
    }

    root = ts_tree_root_node(s->tree);
    limit = num_min(text.len, (isize)ts_node_end_byte(root));
    from = num_clamp(from, 0, limit);
    to = num_clamp(to, from, limit);
    if (from >= to || (s->windowed && !syntax_overlaps(s, from, to))) goto done;

    cursor = ts_query_cursor_new();
    if (!cursor) {
        st = CX_ERR_OOM;
        goto done;
    }
    ts_query_cursor_set_byte_range(cursor, (u32)from, (u32)to);
    ts_query_cursor_exec(cursor, query, root);
    while (ts_query_cursor_next_capture(cursor, &match, &capture_index)) {
        TSQueryCapture cap = match.captures[capture_index];
        isize cap_from = (isize)ts_node_start_byte(cap.node);
        isize cap_to = (isize)ts_node_end_byte(cap.node);
        u32 name_len = 0;
        const char *name_ptr;
        SyntaxCapture item = {0};

        if (preds && preds[match.pattern_index].len > 0 &&
            !syntax_predicates_hold(&preds[match.pattern_index], &match, scratch, text)) {
            ts_query_cursor_remove_match(cursor, match.id);
            continue;
        }
        if (cap_to == cap_from ? (cap_from < from || cap_from >= to)
                               : (cap_to <= from || cap_from >= to)) {
            continue;
        }
        name_ptr = ts_query_capture_name_for_id(query, cap.index, &name_len);
        st = str_copy(a, (Str){(const u8 *)name_ptr, (isize)name_len}, &item.capture);
        if (st != CX_OK) goto done;
        item.type = ts_node_type(cap.node);
        item.from = cap_from;
        item.to = cap_to;
        item.pattern = match.pattern_index;
        st = ARRAY_PUSH(a, &captures, &item);
        if (st != CX_OK) goto done;
    }

    *out_items = captures.items;
    *out_count = captures.len;

done:
    for (p = 0; preds && p < pred_count; p++) {
        for (i = 0; i < preds[p].len; i++) regex_destroy(&preds[p].items[i].regex);
    }
    if (cursor) ts_query_cursor_delete(cursor);
    if (query) ts_query_delete(query);
    arena_rewind(mark);
    return st;
}

// --- Text objects ----------------------------------------------------------------

// How far from a position to look for the next or previous object at
// first; four times as far each time nothing is found.
#define OBJECT_SEARCH_BYTES KB(4)

// The stretch a match gives to one object and form: from the first to the
// last of its captures marked `code`. False if it has none.
static bool match_span(const Language *language, const TSQueryMatch *match, u8 code, isize *from,
                       isize *to) {
    bool found = false;
    u16 i;
    for (i = 0; i < match->capture_count; i++) {
        isize start, end;
        if (language->object_capture[match->captures[i].index] != code) continue;
        start = (isize)ts_node_start_byte(match->captures[i].node);
        end = (isize)ts_node_end_byte(match->captures[i].node);
        if (!found || start < *from) *from = start;
        if (!found || end > *to) *to = end;
        found = true;
    }
    return found;
}

// Sets the query going over [from, to) of the tree. False if there is no
// tree, no text-object query, or no memory.
static bool start_objects(Syntax *s, isize from, isize to) {
    if (!syntax_is_current(s) || !s->language->textobjects) return false;
    if (!s->cursor) s->cursor = ts_query_cursor_new();
    if (!s->cursor) return false;
    ts_query_cursor_set_byte_range(s->cursor, (u32)from, (u32)to);
    ts_query_cursor_exec(s->cursor, s->language->textobjects, ts_tree_root_node(s->tree));
    return true;
}

bool syntax_has_objects(const Syntax *s) {
    return s->language && s->language->textobjects != NULL;
}

bool syntax_object_around(Syntax *s, LanguageObject object, bool inside, isize from, isize to,
                          isize *out_from, isize *out_to) {
    u8 around = (u8)(1 + 2 * (int)object);
    isize best = -1, best_from = 0, best_to = 0;
    TSQueryMatch match;

    *out_from = from;
    *out_to = to;
    if (from < 0 || from > to || !syntax_covers(s, from, to)) return false;
    // A query's range may not be empty; one byte on from a cursor is as good.
    if (!start_objects(s, from, to > from ? to : from + 1)) return false;
    while (ts_query_cursor_next_match(s->cursor, &match)) {
        isize a_from = 0, a_to = 0, i_from = 0, i_to = 0;
        bool has_around = match_span(s->language, &match, around, &a_from, &a_to);
        bool has_inside =
            inside && match_span(s->language, &match, (u8)(around + 1), &i_from, &i_to);
        // A pattern may mark only an inside (a comment by itself, where
        // "around" is a run of them): then that is all there is to go by.
        if (!has_around && has_inside) {
            a_from = i_from;
            a_to = i_to;
        } else if (!has_around) {
            continue;
        }
        // The smallest that holds the whole range is the one meant.
        if (a_from > from || a_to < to || (best >= 0 && a_to - a_from >= best)) continue;
        best = a_to - a_from;
        best_from = has_inside ? i_from : a_from;
        best_to = has_inside ? i_to : a_to;
    }
    if (best < 0) return false;
    *out_from = best_from;
    *out_to = best_to;
    return true;
}

// Of the objects the query started by start_objects finds, the nearest
// that starts beyond `pos`, in the direction asked; of two starting
// together, the larger. False if there is none.
static bool nearest_object(Syntax *s, u8 around, bool forward, isize pos, isize *out_from,
                           isize *out_to) {
    TSQueryMatch match;
    bool found = false;
    while (ts_query_cursor_next_match(s->cursor, &match)) {
        isize a_from, a_to;
        if (!match_span(s->language, &match, around, &a_from, &a_to)) continue;
        if (forward ? a_from <= pos : a_from >= pos) continue;
        if (found && (forward ? a_from > *out_from : a_from < *out_from)) continue;
        if (found && a_from == *out_from && a_to <= *out_to) continue;
        found = true;
        *out_from = a_from;
        *out_to = a_to;
    }
    return found;
}

bool syntax_object_next(Syntax *s, LanguageObject object, bool forward, isize pos, isize text_len,
                        isize *out_from, isize *out_to) {
    u8 around = (u8)(1 + 2 * (int)object);
    isize reach = (isize)OBJECT_SEARCH_BYTES;
    isize min_from = 0, max_to = text_len;

    *out_from = *out_to = pos;
    if (pos < 0 || pos > text_len) return false;
    if (s->windowed) {
        isize k;
        bool found_win = false;
        for (k = 0; k < s->win_count; k++) {
            if (s->win_spans[k].from <= pos && pos <= s->win_spans[k].to) {
                min_from = s->win_spans[k].from;
                max_to = num_min(s->win_spans[k].to, text_len);
                found_win = true;
                break;
            }
        }
        if (!found_win) return false;
    }
    // In a window that grows until it holds one, or there is no more text
    // that way: looking through all of a large file for what is usually a
    // few lines off would be felt.
    for (;;) {
        isize from = forward ? pos : num_max(pos - reach, min_from);
        isize to = forward ? num_min(pos + reach, max_to) : pos;
        bool whole = forward ? to == max_to : from == min_from;
        isize best_from = pos, best_to = pos;
        if (to <= from || !start_objects(s, from, to)) return false;
        if (nearest_object(s, around, forward, pos, &best_from, &best_to)) {
            *out_from = best_from;
            *out_to = best_to;
            return true;
        }
        if (whole) return false;
        reach *= 4;
    }
}

// --- Indentation -----------------------------------------------------------------

// What one capture of the indent query says of one node. An indent.align
// that captures a delimiter token rather than a node is taken as said of the
// token's parent, opening at the token.
typedef struct IndentMark {
    TSNode node;
    LanguageIndentCapture kind;
    const LanguageIndentPattern *pattern;
    isize open; // where the opening delimiter of an indent.align is; -1 if to be looked for
    isize open_end;
    u32 open_row;
} IndentMark;

typedef ARRAY_OF(IndentMark) IndentMarks;

// The marks of the indent query's matches that meet [from, to), in `a`.
static Status indent_marks(Syntax *s, Arena *a, Rope text, isize from, isize to,
                           IndentMarks *out) {
    const Language *language = s->language;
    TSQueryMatch match;
    if (!s->cursor) {
        s->cursor = ts_query_cursor_new();
        if (!s->cursor) return CX_ERR_OOM;
    }
    ts_query_cursor_set_byte_range(s->cursor, (u32)from, (u32)to);
    ts_query_cursor_exec(s->cursor, language->indents, ts_tree_root_node(s->tree));
    while (ts_query_cursor_next_match(s->cursor, &match)) {
        u16 i;
        if (!syntax_predicates_hold(&language->indent_predicates[match.pattern_index], &match, a,
                                    text)) {
            continue;
        }
        for (i = 0; i < match.capture_count; i++) {
            u8 kind = language->indent_capture[match.captures[i].index];
            IndentMark m = {match.captures[i].node, (LanguageIndentCapture)kind,
                            &language->indent_patterns[match.pattern_index], -1, -1, 0};
            TSNode parent = ts_node_parent(m.node);
            if (m.kind == LANGUAGE_INDENT_NONE) continue;
            if (m.kind == LANGUAGE_INDENT_ALIGN && ts_node_child_count(m.node) == 0 &&
                !ts_node_is_null(parent)) {
                m.open = (isize)ts_node_start_byte(m.node);
                m.open_end = (isize)ts_node_end_byte(m.node);
                m.open_row = ts_node_start_point(m.node).row;
                m.node = parent;
            }
            TRY(ARRAY_PUSH(a, out, &m));
        }
    }
    return CX_OK;
}

static bool indent_blank(u8 c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

Status syntax_indent(Syntax *s, Arena *scratch, Rope text, isize split, isize content, i32 unit,
                     TextColumns cols, SyntaxIndent *out) {
    ArenaMark mark = arena_mark(scratch);
    IndentMarks marks = {0};
    bool blank = content < 0, ended = false, branched = false;
    isize levels = 0, last = split, first, k;
    u32 counted_row = UINT32_MAX;
    TSNode root, leaf, n, up;
    Status st;

    out->column = SYNTAX_INDENT_NONE;
    out->anchor = -1;
    ASSERT(split >= 0 && split <= text.len && (blank || (content >= split && content < text.len)));
    if (!syntax_is_current(s) || !s->language->indents) return CX_OK;
    for (k = 0; k < s->layer_count; k++) {
        const SyntaxLayer *layer = &s->layers[k];
        if (layer->language != s->language && layer->start <= split && split <= layer->end) {
            return CX_OK;
        }
    }
    root = ts_tree_root_node(s->tree);
    if (blank) {
        while (last > 0 && indent_blank(rope_byte_at(text, last - 1))) last--;
        if (last == 0) return CX_OK;
        first = text_indent_end(text, last - 1);
        if (!syntax_covers(s, first, last)) goto done;
        leaf = ts_node_descendant_for_byte_range(root, (u32)last - 1, (u32)last);
    } else {
        first = content;
        last = content + 1;
        if (!syntax_covers(s, first, last)) goto done;
        leaf = ts_node_descendant_for_byte_range(root, (u32)content, (u32)last);
    }
    st = indent_marks(s, scratch, text, first, last, &marks);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }

    // A line that ends in an indent.end closes what it ends: start again
    // from what the line starts with, and count only what is still open.
    for (n = leaf; blank && !ended && !ts_node_is_null(n) && ts_node_end_byte(n) == (u32)last;
         n = ts_node_parent(n)) {
        for (k = 0; k < marks.len && !ended; k++) {
            ended = marks.items[k].kind == LANGUAGE_INDENT_END &&
                    ts_node_eq(marks.items[k].node, n);
        }
    }
    if (ended) leaf = ts_node_descendant_for_byte_range(root, (u32)first, (u32)first + 1);
    // A token loose in an error node, of which the query says nothing, is
    // part of nothing the tree can tell.
    n = ts_node_parent(leaf);
    if (!ts_node_is_null(n) && ts_node_is_error(n)) {
        bool said = false;
        for (k = 0; k < marks.len && !said; k++) {
            said = ts_node_eq(marks.items[k].node, n) || ts_node_eq(marks.items[k].node, leaf);
        }
        if (!said) goto done;
    }

    for (n = leaf; !ts_node_is_null(n); n = ts_node_parent(n)) {
        isize from = (isize)ts_node_start_byte(n), to = (isize)ts_node_end_byte(n);
        u32 row = ts_node_start_point(n).row, kids = ts_node_child_count(n), seen = 0;
        bool before = from < split, starts_line = !blank && from == content;
        bool open = to > split || (kids > 0 && ts_node_is_missing(ts_node_child(n, kids - 1)));
        for (k = 0; k < marks.len; k++) {
            IndentMark *m = &marks.items[k];
            isize close = -1, close_end = -1, p, limit;
            u32 i;
            if (!ts_node_eq(m->node, n) || (seen & (1U << m->kind))) continue;
            seen |= 1U << m->kind;
            switch (m->kind) {
            case LANGUAGE_INDENT_ZERO:
                if (starts_line) {
                    out->column = 0;
                    goto done;
                }
                break;
            case LANGUAGE_INDENT_AUTO:
            case LANGUAGE_INDENT_IGNORE:
                if (before && (!blank || !ended || open)) goto done;
                break;
            case LANGUAGE_INDENT_BRANCH:
                if (starts_line && !branched) levels--;
                branched = branched || starts_line;
                break;
            case LANGUAGE_INDENT_DEDENT:
                if (before && (!ended || open)) levels--;
                break;
            case LANGUAGE_INDENT_BEGIN:
                up = ts_node_parent(n);
                if (before && row != counted_row &&
                    (!blank || open ||
                     (!ended && (m->pattern->immediate || ts_node_has_error(n) ||
                                 (!ts_node_is_null(up) && ts_node_has_error(up)))))) {
                    levels++;
                    counted_row = row;
                }
                break;
            case LANGUAGE_INDENT_ALIGN:
                for (i = 0; i < kids; i++) {
                    TSNode child = ts_node_child(n, i);
                    Str type = str_from_cstr(ts_node_type(child));
                    if (m->open < 0 && str_eq(type, m->pattern->open_delimiter)) {
                        m->open = (isize)ts_node_start_byte(child);
                        m->open_end = (isize)ts_node_end_byte(child);
                        m->open_row = ts_node_start_point(child).row;
                    } else if (str_eq(type, m->pattern->close_delimiter) &&
                               !ts_node_is_missing(child)) {
                        close = (isize)ts_node_start_byte(child);
                        close_end = (isize)ts_node_end_byte(child);
                    }
                }
                if (!before || m->open < 0 || m->open >= split ||
                    (blank && close >= 0 && close_end <= split)) {
                    break;
                }
                // With nothing after the opening delimiter on its line, what
                // is inside is one level deeper; otherwise it lines up.
                limit = num_min(text_line_end(text, m->open), split);
                p = m->open_end;
                while (p < limit && indent_blank(rope_byte_at(text, p))) p++;
                if (p >= limit) {
                    if (m->open_row != counted_row) levels++;
                    counted_row = m->open_row;
                    break;
                }
                if (!blank && close == content) {
                    p = m->open;
                } else {
                    levels -= counted_row == m->open_row;
                }
                out->column = (i32)num_clamp(
                    text_column_at(text, p, cols) +
                        (p == m->open ? 0 : num_max(levels, 0) * unit),
                    0, INT32_MAX);
                out->anchor = m->open;
                goto done;
            case LANGUAGE_INDENT_NONE:
            case LANGUAGE_INDENT_END: break;
            }
        }
    }
    out->column = (i32)num_clamp(num_max(levels, 0) * unit, 0, INT32_MAX);
done:
    arena_rewind(mark);
    return CX_OK;
}
