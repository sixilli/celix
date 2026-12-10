#include "syntax/syntax.h"

#include <tree_sitter/api.h>

#include "core/array.h"
#include "core/num.h"
#include "platform/job.h"
#include "port/clock.h"
#include "prof/prof.h"
#include "syntax/scope.h"

// A predicate is asked about a name or a literal, never about pages of
// text: a node longer than this fails any test put to it.
#define PREDICATE_TEXT_MAX 1024

// A parse going on in the background. It belongs to the Languages, not to
// the Syntax that asked for it, which may be gone before it ends.
struct SyntaxParse {
    Syntax *owner; // NULL once the owner has gone, or wants no more of it
    Languages *languages;
    SyntaxBackground background;
    Job *job;
    // What the worker thread is given, and what it gives back. Nothing
    // else is touched from there.
    const TSLanguage *grammar;
    Rope text;   // a snapshot: the text as it was when the parse began
    TSTree *old; // a tree of an earlier text, told of the changes since; or NULL
    TSTree *tree;
};

void syntax_init(Syntax *s, Language *language) {
    *s = (Syntax){0};
    s->language = language;
    s->stale = true;
}

static void drop_tree(Syntax *s) {
    if (s->tree) ts_tree_delete(s->tree);
    s->tree = NULL;
    s->stale = true;
    s->generation++;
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
    if (s->edits_arena.base) arena_destroy(&s->edits_arena);
    if (s->cache_arena.base) arena_destroy(&s->cache_arena);
    *s = (Syntax){0};
}

void syntax_reset(Syntax *s) {
    abandon_parse(s);
    drop_tree(s);
    s->gave_up = false;
}

bool syntax_is_current(const Syntax *s) {
    return s->tree && !s->stale;
}

bool syntax_is_parsing(const Syntax *s) {
    return s->parse != NULL;
}

// --- Telling the tree about changes ----------------------------------------------

// Row and column, both counted from zero and the column in bytes, which is
// how tree-sitter gives positions.
static TSPoint point_at(Rope text, isize pos) {
    isize line = rope_byte_to_line(text, pos);
    return (TSPoint){(u32)line, (u32)(pos - rope_line_to_byte(text, line))};
}

// One edit, to the tree there is and to the one that is on its way.
static void note_edit(Syntax *s, const TSInputEdit *edit) {
    if (s->tree) ts_tree_edit(s->tree, edit);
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
static void parse_work(Job *job, void *user) {
    SyntaxParse *parse = user;
    TSParser *parser = ts_parser_new();
    TSParseOptions options = {0};
    if (!parser) return;
    options.payload = job;
    options.progress_callback = parse_cancelled;
    if (ts_parser_set_language(parser, parse->grammar)) {
        parse->tree =
            ts_parser_parse_with_options(parser, parse->old, rope_input(&parse->text), options);
    }
    ts_parser_delete(parser);
}

// Back on the main thread, with the tree if all went well.
static void parse_done(void *user, bool cancelled) {
    SyntaxParse *parse = user;
    Syntax *s = parse->owner;
    SyntaxBackground background = parse->background;
    TSTree *tree = parse->tree;
    Languages *languages = parse->languages;
    isize i;

    if (parse->old) ts_tree_delete(parse->old);
    rope_release(&parse->text);
    pool_free(&languages->parses, parse);
    languages->parses_running--;
    if (s) s->parse = NULL;
    if (!s || cancelled) {
        if (tree) ts_tree_delete(tree);
        return;
    }
    if (!tree) {
        // It ran and made nothing: out of memory, most likely.
        drop_tree(s);
        s->gave_up = true;
    } else {
        // The tree is of the text as it was. It hears now of what has
        // been done since, and the next update parses just that.
        const TSInputEdit *edits = s->edits;
        for (i = 0; i < s->edit_count; i++) ts_tree_edit(tree, &edits[i]);
        drop_tree(s);
        s->tree = tree;
        s->stale = s->edit_count > 0;
    }
    s->edit_count = 0;
    if (background.wake) background.wake(background.user);
}

// Hands the parsing of `text` to a worker. `old`, if there is one, is a
// tree for it to start from, which becomes the parse's to dispose of.
static Status start_parse(Syntax *s, Languages *languages, Rope text, TSTree *old,
                          const SyntaxBackground *background, Err *err) {
    SyntaxParse *parse = NULL;
    Status st = CX_OK;

    if (!languages->parses_ready) {
        pool_init(&languages->parses, &languages->arena, sizeof(SyntaxParse),
                  _Alignof(SyntaxParse));
        languages->parses_ready = true;
    }
    if (!s->edits_arena.base) st = arena_init(&s->edits_arena, MB(64));
    if (st == CX_OK) parse = pool_alloc_zero(&languages->parses);
    if (st == CX_OK && !parse) st = CX_ERR_OOM;
    if (st != CX_OK) {
        if (old) ts_tree_delete(old);
        return st;
    }
    arena_reset(&s->edits_arena);
    s->edits = NULL;
    s->edit_count = 0;
    s->edit_cap = 0;

    parse->owner = s;
    parse->old = old;
    parse->languages = languages;
    parse->background = *background;
    parse->grammar = s->language->grammar;
    parse->text = rope_retain(text);
    st = job_start(background->loop, parse_work, parse_done, parse, &parse->job, err);
    if (st != CX_OK) {
        if (old) ts_tree_delete(old);
        rope_release(&parse->text);
        pool_free(&languages->parses, parse);
        return st;
    }
    languages->parses_running++;
    s->parse = parse;
    return CX_OK;
}

Status syntax_update(Syntax *s, Languages *languages, Arena *scratch, Rope text, i64 budget_ms,
                     const SyntaxBackground *background, Err *err) {
    TSParseOptions options = {0};
    u64 deadline_ns;
    TSTree *tree;

    if (!s->language || s->gave_up || s->parse || syntax_is_current(s)) return CX_OK;
    TRY(language_load(languages, s->language, scratch, err));
    if (s->language->state != LANGUAGE_READY) return CX_OK;
    if (text.len >= SYNTAX_MAX_BYTES) {
        drop_tree(s);
        s->gave_up = true;
        return CX_OK;
    }
    // A large text with no tree to start from: not worth holding up the
    // caller's thread even to find out how long it would take.
    if (background && !s->tree && text.len >= (isize)SYNTAX_BACKGROUND_BYTES) {
        return start_parse(s, languages, text, NULL, background, err);
    }
    if (!s->parser) {
        s->parser = ts_parser_new();
        if (!s->parser) return CX_ERR_OOM;
        if (!ts_parser_set_language(s->parser, s->language->grammar)) {
            s->gave_up = true;
            return ERR(err, CX_ERR_UNSUPPORTED, "the %s grammar cannot be used", s->language->name);
        }
    }

    PROF_ZONE("parse");
    deadline_ns = clock_now_ns() + (u64)(budget_ms > 0 ? budget_ms : 0) * 1000000U;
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
        // on colouring the screen until the worker's replaces it. The
        // worker is not given a copy of it to start from, since a copy
        // shares its nodes, and nothing here is shared between threads.
        if (background) return start_parse(s, languages, text, NULL, background, err);
        drop_tree(s);
        s->gave_up = true;
        return ERR(err, CX_ERR_BUSY, "Too slow to parse as %s: no syntax highlighting here",
                   s->language->name);
    }
    if (s->tree) ts_tree_delete(s->tree);
    s->tree = tree;
    s->stale = false;
    s->generation++;
    return CX_OK;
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
    if (!node_text(scratch, text, node, &value)) return p->negated;
    switch (p->kind) {
    case LANGUAGE_PREDICATE_EQ:
        if (!match_node(match, p->other, &other)) return true;
        holds = node_text(scratch, text, other, &other_value) && str_eq(value, other_value);
        break;
    case LANGUAGE_PREDICATE_ANY_OF:
        for (i = 0; i < p->string_count && !holds; i++) holds = str_eq(value, p->strings[i]);
        break;
    case LANGUAGE_PREDICATE_MATCH:
        // A pattern that gives up is taken not to match.
        holds = regex_find(&p->regex, value, 0, &found, &from, &to) == CX_OK && found;
        break;
    case LANGUAGE_PREDICATE_NEVER: break;
    }
    return holds != p->negated;
}

static bool predicates_hold(const Language *language, const TSQueryMatch *match, Arena *scratch,
                            Rope text) {
    ArenaMark mark = arena_mark(scratch);
    const LanguagePredicates *list = &language->predicates[match->pattern_index];
    bool holds = true;
    isize i;
    for (i = 0; i < list->len && holds; i++) {
        holds = predicate_holds(&list->items[i], match, scratch, text);
    }
    arena_rewind(mark);
    return holds;
}

Status syntax_highlight(Syntax *s, Arena *a, Rope text, isize from, isize to, u8 **out_scopes) {
    const Language *language = s->language;
    isize count = to - from;
    // For each byte painted so far: how long the node that painted it is,
    // and which pattern captured it. A later capture paints over an
    // earlier one only if its node is smaller, or the same and its
    // pattern comes later.
    u32 *painted_len;
    u16 *painted_pattern;
    u8 *scopes;
    ArenaMark mark;
    TSQueryMatch match;
    u32 capture_index;

    *out_scopes = NULL;
    ASSERT(from >= 0 && from <= to && to <= text.len);
    if (!s->tree || !language->highlights || count == 0) return CX_OK;
    if (s->cache && s->cache_generation == s->generation && s->cache_from == from &&
        s->cache_to == to && s->cache_query == (const void *)language->highlights) {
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
    if (!painted_len || !painted_pattern) {
        arena_rewind(mark);
        return CX_ERR_OOM;
    }

    PROF_ZONE("highlight");
    ts_query_cursor_set_byte_range(s->cursor, (u32)from, (u32)to);
    ts_query_cursor_exec(s->cursor, language->highlights, ts_tree_root_node(s->tree));
    while (ts_query_cursor_next_capture(s->cursor, &match, &capture_index)) {
        TSQueryCapture capture = match.captures[capture_index];
        isize start = (isize)ts_node_start_byte(capture.node);
        isize end = (isize)ts_node_end_byte(capture.node);
        u32 len = (u32)(end - start);
        u8 scope = language->capture_scope[capture.index];
        isize i;

        if (!predicates_hold(language, &match, a, text)) {
            ts_query_cursor_remove_match(s->cursor, match.id);
            continue;
        }
        if (scope == SCOPE_NONE) continue;
        start = num_max(start, from);
        end = num_min(end, to);
        for (i = start - from; i < end - from; i++) {
            bool over = scopes[i] == SCOPE_NONE || len < painted_len[i] ||
                        (len == painted_len[i] && match.pattern_index >= painted_pattern[i]);
            if (!over) continue;
            scopes[i] = scope;
            painted_len[i] = len;
            painted_pattern[i] = match.pattern_index;
        }
    }
    PROF_ZONE_END();
    arena_rewind(mark);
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
    *out_from = from;
    *out_to = to;
    if (!syntax_is_current(s) || from < 0 || from > to) return false;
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
    *out_from = (isize)ts_node_start_byte(node);
    *out_to = (isize)ts_node_end_byte(node);
    return true;
}

bool syntax_in_literal(const Syntax *s, isize pos) {
    static const char *const LITERALS[] = {"string", "comment", "char_literal", "character_literal",
                                           "rune_literal"};
    TSNode node;
    if (!syntax_is_current(s) || pos < 0) return false;
    for (node = node_around(s, pos, pos + 1); !ts_node_is_null(node);
         node = ts_node_parent(node)) {
        const char *type = ts_node_type(node);
        usize i;
        if (strstr(type, "interpolation") || strstr(type, "substitution")) return false;
        for (i = 0; i < sizeof LITERALS / sizeof LITERALS[0]; i++) {
            if (strstr(type, LITERALS[i])) return true;
        }
    }
    return false;
}

Status syntax_nodes(const Syntax *s, Arena *a, SyntaxSet set, isize from, isize to,
                    SyntaxSpan **out_spans, isize *out_count) {
    TSNode node, parent;
    SyntaxSpan *spans;
    u32 count, i;

    *out_spans = NULL;
    *out_count = 0;
    if (!syntax_is_current(s) || from < 0 || from > to) return CX_OK;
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
    if (from < 0 || from > to) return false;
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

    *out_from = *out_to = pos;
    if (pos < 0 || pos > text_len) return false;
    // In a window that grows until it holds one, or there is no more text
    // that way: looking through all of a large file for what is usually a
    // few lines off would be felt.
    for (;;) {
        isize from = forward ? pos : num_max(pos - reach, 0);
        isize to = forward ? num_min(pos + reach, text_len) : pos;
        bool whole = forward ? to == text_len : from == 0;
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
