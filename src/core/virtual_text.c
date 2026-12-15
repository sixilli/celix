#include "core/virtual_text.h"

#include "core/grapheme.h"
#include "core/utf8.h"

// Steps virtual_text_at takes forward from where it was left before it
// searches instead.
#define VIRTUAL_TEXT_STEPS 8

isize virtual_text_first(const VirtualTexts *v, isize pos) {
    isize lo = 0, hi = v ? v->count : 0;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (v->items[mid].pos < pos) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

isize virtual_text_at(const VirtualTexts *v, isize pos, isize *io_index) {
    isize i = *io_index, steps = 0, sum = 0;
    if (!v || v->count == 0) {
        *io_index = 0;
        return 0;
    }
    if (i < 0 || i > v->count || (i > 0 && v->items[i - 1].pos >= pos)) {
        i = virtual_text_first(v, pos);
    }
    while (i < v->count && v->items[i].pos < pos) {
        if (++steps > VIRTUAL_TEXT_STEPS) {
            i = virtual_text_first(v, pos);
            break;
        }
        i++;
    }
    *io_index = i;
    for (; i < v->count && v->items[i].pos == pos; i++) sum += v->items[i].columns;
    return sum;
}

isize virtual_text_columns_in(const VirtualTexts *v, isize from, isize to) {
    isize i, sum = 0;
    if (!v) return 0;
    for (i = virtual_text_first(v, from); i < v->count && v->items[i].pos < to; i++) {
        sum += v->items[i].columns;
    }
    return sum;
}

Status virtual_text_append_label(StrBuf *out, Str label, i32 max_columns, bool ambiguous_wide,
                                 i32 *out_columns) {
    isize at = 0, fit_len = out->len;
    i32 columns = 0, fit_columns = 0;
    bool cut = false;
    *out_columns = 0;
    while (at < label.len) {
        isize next = grapheme_next(label, at);
        Str cluster = {label.ptr + at, next - at};
        i32 width = grapheme_width(cluster, ambiguous_wide);
        at = next;
        if (!utf8_is_valid(cluster)) {
            cluster = S("\xEF\xBF\xBD");
            width = 1;
        } else if (width == 0 && (cluster.ptr[0] < 0x20 || cluster.ptr[0] == 0x7F)) {
            cluster = S(" ");
            width = 1;
        }
        if (width == 0) continue;
        if (columns + width > max_columns) {
            cut = true;
            break;
        }
        TRY(strbuf_append(out, cluster));
        columns += width;
        if (columns < max_columns) {
            fit_len = out->len;
            fit_columns = columns;
        }
    }
    if (cut) {
        strbuf_truncate(out, fit_len);
        TRY(strbuf_append(out, S("\xE2\x80\xA6")));
        columns = fit_columns + 1;
    }
    *out_columns = columns;
    return CX_OK;
}
