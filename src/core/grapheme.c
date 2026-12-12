#include "core/grapheme.h"

#include <utf8proc.h>

#include "core/utf8.h"

#define CP_VARIATION_SELECTOR_16 0xFE0FU // "show the preceding character as emoji"

// Two ASCII bytes in a row are always two clusters, except CR LF.
static bool ascii_pair_breaks(u8 a, u8 b) {
    return a < 0x80 && b < 0x80 && !(a == '\r' && b == '\n');
}

isize grapheme_next(Str s, isize at) {
    Utf8Decoded prev, cur;
    utf8proc_int32_t state = 0;
    isize i;

    ASSERT(at >= 0 && at < s.len);
    if (at + 1 == s.len) return s.len;
    if (ascii_pair_breaks(s.ptr[at], s.ptr[at + 1])) return at + 1;

    prev = utf8_decode(s, at);
    i = at + prev.len;
    while (i < s.len) {
        cur = utf8_decode(s, i);
        if (utf8proc_grapheme_break_stateful((utf8proc_int32_t)prev.codepoint,
                                             (utf8proc_int32_t)cur.codepoint, &state)) {
            break;
        }
        prev = cur;
        i += cur.len;
    }
    return i;
}

// True if the boundary between adjacent code points `before` and `after` is
// a cluster boundary whatever precedes `before`.
//
// The rules that can join two code points because of earlier context (emoji
// ZWJ sequences, regional-indicator pairs, Indic conjuncts) all require
// `before` to be an Extend, ZWJ or regional-indicator character. For any
// other `before`, the context-free answer is the answer.
static bool is_certain_boundary(u32 before, u32 after) {
    u32 cls = utf8proc_get_property((utf8proc_int32_t)before)->boundclass;
    if (cls == UTF8PROC_BOUNDCLASS_EXTEND || cls == UTF8PROC_BOUNDCLASS_ZWJ ||
        cls == UTF8PROC_BOUNDCLASS_REGIONAL_INDICATOR || cls == UTF8PROC_BOUNDCLASS_E_ZWG) {
        return false;
    }
    return utf8proc_grapheme_break_stateful((utf8proc_int32_t)before, (utf8proc_int32_t)after,
                                            NULL);
}

isize grapheme_prev_checked(Str s, isize at, bool *out_certain) {
    isize start, next;

    ASSERT(at > 0 && at <= s.len);
    *out_certain = false;
    if (at == 1) return 0;
    if (ascii_pair_breaks(s.ptr[at - 2], s.ptr[at - 1])) {
        *out_certain = true;
        return at - 1;
    }

    // Cluster rules only run forwards. Walk back to a boundary that is
    // certain regardless of context, then segment forwards from it; the last
    // cluster that ends at `at` is the answer. The walk is usually one or
    // two code points.
    start = utf8_prev(s, at);
    while (start > 0) {
        isize before = utf8_prev(s, start);
        if (is_certain_boundary(utf8_decode(s, before).codepoint,
                                utf8_decode(s, start).codepoint)) {
            *out_certain = true;
            break;
        }
        start = before;
    }
    for (;;) {
        next = grapheme_next(s, start);
        if (next >= at) return start;
        start = next;
    }
}

i32 grapheme_width(Str cluster, bool ambiguous_wide) {
    isize i = 0;
    i32 width = 0;
    i32 count = 0;
    bool first_is_regional_indicator = false;

    while (i < cluster.len) {
        Utf8Decoded d = utf8_decode(cluster, i);
        i32 w = (i32)utf8proc_charwidth((utf8proc_int32_t)d.codepoint);
        if (ambiguous_wide && w == 1 &&
            utf8proc_charwidth_ambiguous((utf8proc_int32_t)d.codepoint)) {
            w = 2;
        }
        if (count == 0) {
            first_is_regional_indicator =
                utf8proc_get_property((utf8proc_int32_t)d.codepoint)->boundclass ==
                UTF8PROC_BOUNDCLASS_REGIONAL_INDICATOR;
        }
        // A cluster is as wide as its widest part: combining marks add
        // nothing, and the trailing parts of a Hangul syllable or an emoji
        // sequence do not widen it.
        if (w > width) width = w;
        // Emoji presentation makes a narrow symbol wide.
        if (d.codepoint == CP_VARIATION_SELECTOR_16 && width == 1) width = 2;
        i += d.len;
        count++;
    }
    // A pair of regional indicators is drawn as one wide flag.
    if (first_is_regional_indicator && count == 2) width = 2;
    return width > 2 ? 2 : width;
}

isize grapheme_str_width(Str s, bool ambiguous_wide) {
    isize i = 0, width = 0;
    while (i < s.len) {
        isize next = grapheme_next(s, i);
        // Printable ASCII is the common case and needs no table lookup.
        if (next == i + 1 && s.ptr[i] >= 0x20 && s.ptr[i] < 0x7F) {
            width += 1;
        } else {
            Str cluster = {s.ptr + i, next - i};
            width += grapheme_width(cluster, ambiguous_wide);
        }
        i = next;
    }
    return width;
}

Str grapheme_fit_head(Str s, isize columns, bool ambiguous_wide) {
    isize i = 0, width = 0;
    while (i < s.len) {
        isize next = grapheme_next(s, i);
        isize w = grapheme_width((Str){s.ptr + i, next - i}, ambiguous_wide);
        if (width + w > columns) break;
        width += w;
        i = next;
    }
    return (Str){s.ptr, i};
}

Str grapheme_fit_tail(Str s, isize columns, bool ambiguous_wide) {
    isize i = 0, excess = grapheme_str_width(s, ambiguous_wide) - columns;
    while (i < s.len && excess > 0) {
        isize next = grapheme_next(s, i);
        excess -= grapheme_width((Str){s.ptr + i, next - i}, ambiguous_wide);
        i = next;
    }
    return (Str){s.ptr + i, s.len - i};
}
