#include "core/line_history.h"

void line_history_init(LineHistory *h, u8 *buf, isize cap) {
    h->buf = buf;
    h->cap = cap;
    h->count = 0;
}

Str line_history_get(const LineHistory *h, isize i) {
    isize start = i > 0 ? h->ends[i - 1] : 0;
    ASSERT(0 <= i && i < h->count);
    return (Str){h->buf + start, h->ends[i] - start};
}

void line_history_add(LineHistory *h, Str line) {
    isize used = h->count > 0 ? h->ends[h->count - 1] : 0;
    isize drop = 0, dropped_bytes = 0, i;
    ASSERT(line.len <= h->cap);
    if (line.len == 0) return;
    if (h->count > 0 && str_eq(line_history_get(h, h->count - 1), line)) return;
    while (h->count - drop == LINE_HISTORY_MAX || used - dropped_bytes + line.len > h->cap) {
        dropped_bytes = h->ends[drop++];
    }
    if (drop > 0) {
        memmove(h->buf, h->buf + dropped_bytes, (usize)(used - dropped_bytes));
        for (i = drop; i < h->count; i++) h->ends[i - drop] = h->ends[i] - dropped_bytes;
        h->count -= drop;
        used -= dropped_bytes;
    }
    ASSERT(0 <= h->count && h->count < LINE_HISTORY_MAX);
    memcpy(h->buf + used, line.ptr, (usize)line.len);
    h->ends[h->count++] = used + line.len;
}
