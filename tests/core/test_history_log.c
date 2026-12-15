#include "core/history_log.h"

#include "test.h"

// A revision record of "hello" becoming "help me": its change, the change
// back, and a selection either side.
static Status make_revision(Arena *a, HistoryLogRecord *out) {
    TextEdit edit = {3, 5, S("p me")};
    Range two[2] = {range_new(0, 1), range_new(3, 5)};
    RopePool pool;
    Arena nodes;
    Rope text;
    Status st;

    *out = (HistoryLogRecord){.kind = HISTORY_LOG_REVISION, .index = 4, .parent = 2,
                              .time_ms = -1234567890123};
    TRY(arena_init(&nodes, MB(1)));
    rope_pool_init(&pool, &nodes);
    st = rope_from_str(&pool, S("hello"), &text);
    if (st == CX_OK) st = changeset_from_edits(a, 5, &edit, 1, &out->forward);
    if (st == CX_OK) st = changeset_invert(a, &out->forward, text, &out->inverse);
    if (st == CX_OK) st = selection_from_ranges(a, two, 2, 1, &out->before);
    if (st == CX_OK) st = selection_point(a, 7, &out->after);
    rope_release(&text);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    return st;
}

static bool changes_eq(const ChangeSet *x, const ChangeSet *y) {
    isize i;
    if (x->len != y->len || x->len_before != y->len_before || x->len_after != y->len_after) {
        return false;
    }
    for (i = 0; i < x->len; i++) {
        const ChangeOp *p = &x->items[i], *q = &y->items[i];
        if (p->kind != q->kind || p->len != q->len) return false;
        if (p->kind == CHANGE_INSERT && memcmp(p->text, q->text, (usize)p->len) != 0) return false;
    }
    return true;
}

void test_history_log(void) {
    Arena a;
    StrBuf out;
    HistoryLogRecord rev, root, seen, got;
    u8 header[HISTORY_LOG_HEADER_LEN];
    isize len, rev_len, root_len;
    Str bytes;

    CHECK(arena_init(&a, MB(16)) == CX_OK);
    CHECK(make_revision(&a, &rev) == CX_OK);
    root = (HistoryLogRecord){.kind = HISTORY_LOG_ROOT, .path = S("/home/me/notes.txt"),
                              .time_ms = 1700000000000, .doc_len = 5};
    seen = (HistoryLogRecord){.kind = HISTORY_LOG_SEEN, .index = 4, .size = 7,
                              .mtime_ns = 1700000000123456789, .hash = 0xFEDCBA9876543210ULL};

    // A log of this version or of the one before is read; a later one, or
    // something else, is not.
    history_log_header(header);
    CHECK(history_log_version((Str){header, HISTORY_LOG_HEADER_LEN}) == 2);
    CHECK(history_log_version(S("CXUNDO\x01\x00")) == 1);
    CHECK(history_log_version(S("CXUNDO\x03\x00")) == 0);
    CHECK(history_log_version(S("CXUNDO\x00\x00")) == 0);
    CHECK(history_log_version(S("CXUNDO\x02\x01")) == 0);
    CHECK(history_log_version(S("CXUN")) == 0);

    // Each kind comes back as it went in, and its length is what its first
    // four bytes say.
    strbuf_init(&out, &a);
    CHECK(history_log_encode(&out, &root) == CX_OK);
    root_len = out.len;
    CHECK(history_log_encode(&out, &rev) == CX_OK);
    rev_len = out.len - root_len;
    CHECK(history_log_encode(&out, &seen) == CX_OK);
    bytes = strbuf_str(&out);
    CHECK(history_log_record_len(bytes.ptr) == root_len);
    CHECK(history_log_record_len(bytes.ptr + root_len) == rev_len);

    CHECK(history_log_decode(&a, bytes, &got, &len) == CX_OK && len == root_len);
    CHECK(got.kind == HISTORY_LOG_ROOT && str_eq(got.path, root.path) &&
          got.time_ms == root.time_ms && got.doc_len == 5);
    CHECK(history_log_decode(&a, (Str){bytes.ptr + root_len, bytes.len - root_len}, &got, &len) ==
              CX_OK &&
          len == rev_len);
    CHECK(got.kind == HISTORY_LOG_REVISION && got.index == 4 && got.parent == 2 &&
          got.time_ms == rev.time_ms && got.doc_len == 7);
    CHECK(changes_eq(&got.forward, &rev.forward) && changes_eq(&got.inverse, &rev.inverse));
    CHECK(selection_eq(&got.before, &rev.before) && selection_eq(&got.after, &rev.after));
    CHECK(history_log_decode(&a, (Str){bytes.ptr + root_len + rev_len, bytes.len - root_len - rev_len},
                             &got, &len) == CX_OK);
    CHECK(got.kind == HISTORY_LOG_SEEN && got.index == 4 && got.size == 7 &&
          got.mtime_ns == seen.mtime_ns && got.hash == seen.hash);

    // Where the history stood.
    {
        HistoryLogRecord current = {.kind = HISTORY_LOG_CURRENT, .index = 3};
        isize at = out.len;
        CHECK(history_log_encode(&out, &current) == CX_OK);
        CHECK(history_log_decode(&a, (Str){out.ptr + at, out.len - at}, &got, &len) == CX_OK);
        CHECK(len == out.len - at && got.kind == HISTORY_LOG_CURRENT && got.index == 3);
        strbuf_truncate(&out, at);
    }

    // A revision with no selection recorded keeps none.
    {
        HistoryLogRecord bare = rev;
        isize at = out.len;
        bare.before = bare.after = (Selection){0};
        CHECK(history_log_encode(&out, &bare) == CX_OK);
        CHECK(history_log_decode(&a, (Str){out.ptr + at, out.len - at}, &got, &len) == CX_OK);
        CHECK(got.before.len == 0 && got.after.len == 0);
        strbuf_truncate(&out, at);
    }

    // A record cut short, or with any byte of it changed, is not decoded.
    {
        u8 copy[512];
        isize i;
        bool refused = true;
        Str one = {bytes.ptr + root_len, rev_len};
        CHECK(rev_len <= (isize)sizeof copy);
        for (i = 0; i < rev_len; i++) {
            if (history_log_decode(&a, (Str){one.ptr, i}, &got, &len) != CX_ERR_INVALID_ARG ||
                len != 0 || got.kind != 0) {
                refused = false;
            }
            memcpy(copy, one.ptr, (usize)rev_len);
            copy[i] ^= 0x10;
            if (history_log_decode(&a, (Str){copy, rev_len}, &got, &len) != CX_ERR_INVALID_ARG) {
                refused = false;
            }
        }
        CHECK(refused);
    }

    // One whose check holds but whose content does not: a selection beyond
    // the text it was recorded for.
    {
        HistoryLogRecord wrong = rev;
        Selection far;
        strbuf_clear(&out);
        CHECK(selection_point(&a, 99, &far) == CX_OK);
        wrong.after = far;
        CHECK(history_log_encode(&out, &wrong) == CX_OK);
        CHECK(history_log_decode(&a, strbuf_str(&out), &got, &len) == CX_ERR_INVALID_ARG);
    }

    arena_destroy(&a);
}
