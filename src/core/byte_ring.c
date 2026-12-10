#include "core/byte_ring.h"

void byte_ring_init(ByteRing *r, u8 *buf, isize cap) {
    ASSERT(cap > 0);
    *r = (ByteRing){buf, cap, 0, 0};
}

void byte_ring_write(ByteRing *r, Str bytes) {
    isize end, first;
    if (bytes.len == 0) return;
    if (bytes.len >= r->cap) {
        memcpy(r->buf, bytes.ptr + bytes.len - r->cap, (usize)r->cap);
        r->start = 0;
        r->len = r->cap;
        return;
    }
    end = (r->start + r->len) % r->cap;
    first = r->cap - end < bytes.len ? r->cap - end : bytes.len;
    memcpy(r->buf + end, bytes.ptr, (usize)first);
    if (first < bytes.len) memcpy(r->buf, bytes.ptr + first, (usize)(bytes.len - first));
    if (r->len + bytes.len > r->cap) {
        r->start = (r->start + r->len + bytes.len - r->cap) % r->cap;
        r->len = r->cap;
    } else {
        r->len += bytes.len;
    }
}

Status byte_ring_read(const ByteRing *r, Arena *a, Str *out) {
    isize first = r->cap - r->start < r->len ? r->cap - r->start : r->len;
    u8 *copy;
    *out = (Str){0};
    if (r->len == 0) return CX_OK;
    copy = arena_push(a, (usize)r->len, 1);
    if (!copy) return CX_ERR_OOM;
    memcpy(copy, r->buf + r->start, (usize)first);
    if (first < r->len) memcpy(copy + first, r->buf, (usize)(r->len - first));
    *out = (Str){copy, r->len};
    return CX_OK;
}
