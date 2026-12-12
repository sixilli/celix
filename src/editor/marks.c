#include "editor/marks.h"

void marks_set(Marks *m, u32 name, Document *doc, i32 buffer_id, Range range) {
    Mark *mark;
    ASSERT(marks_name_ok(name));
    mark = &m->items[name - MARKS_NAME_FIRST];
    if (mark->used) document_forget_spans(mark->doc, &mark->parked);
    mark->used = true;
    mark->buffer_id = buffer_id;
    mark->doc = doc;
    mark->spans[0] = (DocumentSpan){range.anchor, range.anchor, true};
    mark->spans[1] = (DocumentSpan){range.head, range.head, true};
    mark->parked = (DocumentSpans){mark->spans, 2, NULL};
    document_park_spans(doc, &mark->parked);
}

bool marks_get(const Marks *m, u32 name, i32 *out_buffer_id, Range *out) {
    const Mark *mark;
    *out_buffer_id = 0;
    *out = (Range){0};
    if (!marks_name_ok(name)) return false;
    mark = &m->items[name - MARKS_NAME_FIRST];
    if (!mark->used) return false;
    *out_buffer_id = mark->buffer_id;
    *out = range_new(mark->spans[0].from, mark->spans[1].from);
    return true;
}

void marks_forget_buffer(Marks *m, i32 buffer_id) {
    isize i;
    for (i = 0; i < MARKS_MAX; i++) {
        Mark *mark = &m->items[i];
        if (!mark->used || mark->buffer_id != buffer_id) continue;
        document_forget_spans(mark->doc, &mark->parked);
        *mark = (Mark){0};
    }
}
