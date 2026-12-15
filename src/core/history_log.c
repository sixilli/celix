#include "core/history_log.h"

#include "core/array.h"
#include "core/hash.h"
#include "core/str.h"

static const u8 HISTORY_LOG_MAGIC[6] = {'C', 'X', 'U', 'N', 'D', 'O'};

void history_log_header(u8 out[HISTORY_LOG_HEADER_LEN]) {
    memcpy(out, HISTORY_LOG_MAGIC, sizeof HISTORY_LOG_MAGIC);
    out[6] = (u8)(HISTORY_LOG_VERSION & 0xFF);
    out[7] = (u8)(HISTORY_LOG_VERSION >> 8);
}

i32 history_log_version(Str bytes) {
    i32 version;
    if (bytes.len < HISTORY_LOG_HEADER_LEN ||
        memcmp(bytes.ptr, HISTORY_LOG_MAGIC, sizeof HISTORY_LOG_MAGIC) != 0) {
        return 0;
    }
    version = bytes.ptr[6] | bytes.ptr[7] << 8;
    return version <= HISTORY_LOG_VERSION ? version : 0;
}

// --- Encoding ------------------------------------------------------------------

static Status put_u32(StrBuf *b, u32 v) {
    u8 bytes[4] = {(u8)v, (u8)(v >> 8), (u8)(v >> 16), (u8)(v >> 24)};
    return strbuf_append(b, (Str){bytes, 4});
}

static Status put_u64(StrBuf *b, u64 v) {
    u8 bytes[8];
    i32 i;
    for (i = 0; i < 8; i++) bytes[i] = (u8)(v >> (8 * i));
    return strbuf_append(b, (Str){bytes, 8});
}

static Status put_i64(StrBuf *b, i64 v) {
    return put_u64(b, (u64)v);
}

static Status put_changes(StrBuf *b, const ChangeSet *cs) {
    isize i;
    TRY(put_u32(b, (u32)cs->len));
    for (i = 0; i < cs->len; i++) {
        const ChangeOp *op = &cs->items[i];
        TRY(strbuf_append_byte(b, (u8)op->kind));
        TRY(put_i64(b, op->len));
        if (op->kind == CHANGE_INSERT) TRY(strbuf_append(b, (Str){op->text, op->len}));
    }
    return CX_OK;
}

static Status put_selection(StrBuf *b, const Selection *s) {
    isize i;
    TRY(put_u32(b, (u32)s->len));
    TRY(put_u32(b, (u32)(s->len > 0 ? s->primary : 0)));
    for (i = 0; i < s->len; i++) {
        TRY(put_i64(b, s->items[i].anchor));
        TRY(put_i64(b, s->items[i].head));
    }
    return CX_OK;
}

Status history_log_encode(StrBuf *out, const HistoryLogRecord *r) {
    isize start = out->len, body;
    u32 n, check;
    Status st = put_u32(out, 0);
    ASSERT(r->kind != HISTORY_LOG_NONE);
    if (st == CX_OK) st = strbuf_append_byte(out, (u8)r->kind);
    switch (r->kind) {
    case HISTORY_LOG_NONE: break;
    case HISTORY_LOG_ROOT:
        if (st == CX_OK) st = put_i64(out, r->time_ms);
        if (st == CX_OK) st = put_i64(out, r->doc_len);
        if (st == CX_OK) st = put_u32(out, (u32)r->path.len);
        if (st == CX_OK) st = strbuf_append(out, r->path);
        break;
    case HISTORY_LOG_REVISION:
        if (st == CX_OK) st = put_i64(out, r->index);
        if (st == CX_OK) st = put_i64(out, r->parent);
        if (st == CX_OK) st = put_i64(out, r->time_ms);
        if (st == CX_OK) st = put_changes(out, &r->forward);
        if (st == CX_OK) st = put_changes(out, &r->inverse);
        if (st == CX_OK) st = put_selection(out, &r->before);
        if (st == CX_OK) st = put_selection(out, &r->after);
        break;
    case HISTORY_LOG_SEEN:
        if (st == CX_OK) st = put_i64(out, r->index);
        if (st == CX_OK) st = put_i64(out, r->size);
        if (st == CX_OK) st = put_i64(out, r->mtime_ns);
        if (st == CX_OK) st = put_u64(out, r->hash);
        break;
    case HISTORY_LOG_CURRENT:
        if (st == CX_OK) st = put_i64(out, r->index);
        break;
    }
    body = out->len - start - 4;
    if (st == CX_OK && body > (isize)UINT32_MAX) st = CX_ERR_OVERFLOW;
    if (st != CX_OK) {
        strbuf_truncate(out, start);
        return st;
    }
    n = (u32)body;
    out->ptr[start] = (u8)n;
    out->ptr[start + 1] = (u8)(n >> 8);
    out->ptr[start + 2] = (u8)(n >> 16);
    out->ptr[start + 3] = (u8)(n >> 24);
    check = (u32)hash_bytes((Str){out->ptr + start, 4 + body});
    st = put_u32(out, check);
    if (st != CX_OK) strbuf_truncate(out, start);
    return st;
}

// --- Decoding ------------------------------------------------------------------

i64 history_log_record_len(const u8 head[4]) {
    u32 n = (u32)head[0] | (u32)head[1] << 8 | (u32)head[2] << 16 | (u32)head[3] << 24;
    return (i64)n + HISTORY_LOG_FRAME_LEN;
}

// Reads a body front to back. Reading past its end sets `bad` and gives 0s,
// so that a run of reads is checked once at its end.
typedef struct Reader {
    Str bytes;
    isize at;
    bool bad;
} Reader;

static bool have(Reader *r, isize n) {
    if (n < 0 || n > r->bytes.len - r->at) r->bad = true;
    return !r->bad;
}

static u64 get_u64(Reader *r) {
    u64 v = 0;
    i32 i;
    if (!have(r, 8)) return 0;
    for (i = 0; i < 8; i++) v |= (u64)r->bytes.ptr[r->at + i] << (8 * i);
    r->at += 8;
    return v;
}

static u32 get_u32(Reader *r) {
    u32 v;
    if (!have(r, 4)) return 0;
    v = (u32)r->bytes.ptr[r->at] | (u32)r->bytes.ptr[r->at + 1] << 8 |
        (u32)r->bytes.ptr[r->at + 2] << 16 | (u32)r->bytes.ptr[r->at + 3] << 24;
    r->at += 4;
    return v;
}

// The most a length or position in a log may be: far beyond any text, and
// small enough that adding up a record's lengths cannot overflow.
#define HISTORY_LOG_LEN_MAX ((i64)1 << 48)

// A length or position: never negative.
static isize get_len(Reader *r) {
    i64 v = (i64)get_u64(r);
    if (v < 0 || v > HISTORY_LOG_LEN_MAX) r->bad = true;
    return r->bad ? 0 : (isize)v;
}

static Str get_bytes(Reader *r, isize n) {
    Str s = {0};
    if (!have(r, n)) return s;
    s = (Str){r->bytes.ptr + r->at, n};
    r->at += n;
    return s;
}

static Status get_changes(Reader *r, Arena *a, ChangeSet *out) {
    u32 count = get_u32(r), i;
    *out = (ChangeSet){0};
    // Each step takes at least nine bytes: a count past what is left is damage.
    if (!have(r, (isize)count * 9)) return CX_OK;
    TRY(ARRAY_RESERVE(a, out, (isize)count));
    for (i = 0; i < count && !r->bad; i++) {
        u8 kind = have(r, 1) ? r->bytes.ptr[r->at++] : 0;
        isize len = get_len(r);
        if (!r->bad && kind != CHANGE_INSERT && len > HISTORY_LOG_LEN_MAX - out->len_before) {
            r->bad = true;
        }
        if (r->bad) break;
        switch (kind) {
        case CHANGE_RETAIN: TRY(changeset_retain(a, out, len)); break;
        case CHANGE_DELETE: TRY(changeset_delete(a, out, len)); break;
        case CHANGE_INSERT: {
            Str text = get_bytes(r, len);
            if (!r->bad) TRY(changeset_insert(a, out, text));
            break;
        }
        default: r->bad = true; break;
        }
    }
    return CX_OK;
}

// A selection recorded for a text `doc_len` long.
static Status get_selection(Reader *r, Arena *a, isize doc_len, Selection *out) {
    u32 count = get_u32(r), primary = get_u32(r), i;
    *out = (Selection){0};
    if (count == 0 || !have(r, (isize)count * 16)) return CX_OK;
    TRY(ARRAY_RESERVE(a, out, (isize)count));
    for (i = 0; i < count; i++) {
        isize anchor = get_len(r), head = get_len(r);
        out->items[i] = range_new(anchor, head);
    }
    out->len = (isize)count;
    out->primary = (isize)primary;
    if (primary >= count || !selection_is_valid(out, doc_len)) r->bad = true;
    return CX_OK;
}

static Status decode_body(Reader *r, Arena *a, HistoryLogRecord *out) {
    out->kind = (HistoryLogKind)(have(r, 1) ? r->bytes.ptr[r->at++] : 0);
    switch (out->kind) {
    case HISTORY_LOG_ROOT:
        out->time_ms = (i64)get_u64(r);
        out->doc_len = get_len(r);
        out->path = get_bytes(r, (isize)get_u32(r));
        if (!r->bad) TRY(str_copy(a, out->path, &out->path));
        break;
    case HISTORY_LOG_REVISION:
        out->index = get_len(r);
        out->parent = get_len(r);
        out->time_ms = (i64)get_u64(r);
        if (out->index < 1 || out->parent >= out->index) r->bad = true;
        TRY(get_changes(r, a, &out->forward));
        TRY(get_changes(r, a, &out->inverse));
        if (!r->bad && (out->forward.len == 0 ||
                        out->inverse.len_before != out->forward.len_after ||
                        out->inverse.len_after != out->forward.len_before)) {
            r->bad = true;
        }
        TRY(get_selection(r, a, out->forward.len_before, &out->before));
        TRY(get_selection(r, a, out->forward.len_after, &out->after));
        out->doc_len = out->forward.len_after;
        break;
    case HISTORY_LOG_SEEN:
        out->index = get_len(r);
        out->size = (i64)get_len(r);
        out->mtime_ns = (i64)get_u64(r);
        out->hash = get_u64(r);
        break;
    case HISTORY_LOG_CURRENT: out->index = get_len(r); break;
    case HISTORY_LOG_NONE:
    default: r->bad = true; break;
    }
    if (r->at != r->bytes.len) r->bad = true;
    return CX_OK;
}

Status history_log_decode(Arena *a, Str bytes, HistoryLogRecord *out, isize *out_len) {
    ArenaMark mark = arena_mark(a);
    Reader body = {0};
    i64 len;
    u32 check;
    Status st;

    *out = (HistoryLogRecord){0};
    *out_len = 0;
    if (bytes.len < HISTORY_LOG_FRAME_LEN + 1) return CX_ERR_INVALID_ARG;
    len = history_log_record_len(bytes.ptr);
    if (len > (i64)bytes.len) return CX_ERR_INVALID_ARG;
    body.bytes = (Str){bytes.ptr + 4, (isize)len - HISTORY_LOG_FRAME_LEN};
    check = (u32)bytes.ptr[len - 4] | (u32)bytes.ptr[len - 3] << 8 |
            (u32)bytes.ptr[len - 2] << 16 | (u32)bytes.ptr[len - 1] << 24;
    if (body.bytes.len == 0 || (u32)hash_bytes((Str){bytes.ptr, 4 + body.bytes.len}) != check) {
        return CX_ERR_INVALID_ARG;
    }
    st = decode_body(&body, a, out);
    if (st == CX_OK && body.bad) st = CX_ERR_INVALID_ARG;
    if (st != CX_OK) {
        arena_rewind(mark);
        *out = (HistoryLogRecord){0};
        return st;
    }
    *out_len = (isize)len;
    return CX_OK;
}
