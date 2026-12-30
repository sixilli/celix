#include "core/jump_label.h"

#include "core/num.h"

Status jump_label_check_alphabet(Str alphabet, Err *err) {
    bool seen[128] = {false};
    isize i;
    if (alphabet.len < 2 || alphabet.len > JUMP_LABEL_ALPHABET_MAX) {
        return ERR(err, CX_ERR_INVALID_ARG, "a label alphabet is 2 to %d characters",
                   JUMP_LABEL_ALPHABET_MAX);
    }
    for (i = 0; i < alphabet.len; i++) {
        u8 c = alphabet.ptr[i];
        if (c <= ' ' || c >= 0x7F) {
            return ERR(err, CX_ERR_INVALID_ARG,
                       "a label alphabet holds printable ASCII characters other than a space");
        }
        if (seen[c]) {
            return ERR(err, CX_ERR_INVALID_ARG, "a label alphabet has '%c' twice", (int)c);
        }
        seen[c] = true;
    }
    return CX_OK;
}

isize jump_label_assign(const isize *starts, isize count, isize cursor, Str alphabet,
                        JumpLabel *out) {
    isize n = alphabet.len, limit = num_min(count, n * n), split = 0, both, i, kept = 0;
    ASSERT(n >= 2 && n <= JUMP_LABEL_ALPHABET_MAX);
    while (split < count && starts[split] < cursor) split++;
    both = num_min(count - split, split);
    for (i = 0; i < count; i++) {
        isize j = i >= split ? i - split : split - 1 - i;
        isize rank = j < both ? 2 * j + (i >= split ? 0 : 1) : both + j;
        if (rank >= limit) continue;
        out[kept].pos = starts[i];
        out[kept].text[0] = alphabet.ptr[rank / n];
        out[kept].text[1] = alphabet.ptr[rank % n];
        kept++;
    }
    return kept;
}

isize jump_label_keep_first(JumpLabel *items, isize count, u8 first) {
    isize i, kept = 0;
    for (i = 0; i < count; i++) {
        if (items[i].text[0] == first) items[kept++] = items[i];
    }
    return kept;
}

bool jump_label_find(const JumpLabel *items, isize count, u8 first, u8 second, isize *out_pos) {
    isize i;
    for (i = 0; i < count; i++) {
        if (items[i].text[0] == first && items[i].text[1] == second) {
            *out_pos = items[i].pos;
            return true;
        }
    }
    *out_pos = 0;
    return false;
}

typedef struct ChosenLabel {
    isize index;
    u8 ch;
} ChosenLabel;

isize jump_label_assign_matches(const JumpMatch *matches, isize count, isize cursor, Str alphabet,
                                bool caseless, JumpLabel *out_labels, isize *out_targets) {
    bool blocked[128] = {false};
    u8 avail[JUMP_LABEL_ALPHABET_MAX];
    ChosenLabel chosen[JUMP_LABEL_ALPHABET_MAX];
    isize avail_count = 0, after = 0, before, at_cursor = -1, right, left, rank = 0, i;

    ASSERT(alphabet.len >= 2 && alphabet.len <= JUMP_LABEL_ALPHABET_MAX);
    if (count == 0) return 0;
    for (i = 0; i < count; i++) {
        u8 c = matches[i].next;
        if (c > ' ' && c < 0x7F) {
            blocked[c] = true;
            if (caseless && c >= 'A' && c <= 'Z') blocked[c + ('a' - 'A')] = true;
        }
    }
    for (i = 0; i < alphabet.len; i++) {
        u8 c = alphabet.ptr[i];
        if (!blocked[c]) avail[avail_count++] = c;
    }
    if (avail_count == 0) return 0;

    while (after < count && matches[after].pos <= cursor) after++;
    before = after - 1;
    while (before >= 0 && matches[before].pos == cursor) {
        at_cursor = before;
        before--;
    }
    right = after;
    left = before;
    while (rank < avail_count) {
        bool took = false;
        while (right < count && matches[right].label_pos < 0) right++;
        if (right < count) {
            chosen[rank].index = right++;
            chosen[rank].ch = avail[rank];
            rank++;
            took = true;
        }
        while (left >= 0 && matches[left].label_pos < 0) left--;
        if (rank < avail_count && left >= 0) {
            chosen[rank].index = left--;
            chosen[rank].ch = avail[rank];
            rank++;
            took = true;
        }
        if (!took) break;
    }
    if (rank < avail_count && at_cursor >= 0 && matches[at_cursor].label_pos >= 0) {
        chosen[rank].index = at_cursor;
        chosen[rank].ch = avail[rank];
        rank++;
    }
    for (i = 1; i < rank; i++) {
        ChosenLabel key = chosen[i];
        isize j = i - 1;
        while (j >= 0 && chosen[j].index > key.index) {
            chosen[j + 1] = chosen[j];
            j--;
        }
        chosen[j + 1] = key;
    }
    for (i = 0; i < rank; i++) {
        out_labels[i].pos = matches[chosen[i].index].label_pos;
        out_labels[i].text[0] = chosen[i].ch;
        out_labels[i].text[1] = 0;
        out_targets[i] = matches[chosen[i].index].pos;
    }
    return rank;
}

bool jump_label_find_one(const JumpLabel *items, const isize *targets, isize count, u8 ch,
                         isize *out_pos) {
    isize i;
    for (i = 0; i < count; i++) {
        if (items[i].text[0] == ch && items[i].text[1] == 0) {
            *out_pos = targets[i];
            return true;
        }
    }
    *out_pos = 0;
    return false;
}

isize jump_label_nearest_match(const JumpMatch *matches, isize count, isize cursor) {
    isize after = 0, before, at_cursor = -1;
    if (count == 0) return -1;
    while (after < count && matches[after].pos <= cursor) after++;
    if (after < count) return after;
    before = after - 1;
    while (before >= 0 && matches[before].pos == cursor) {
        at_cursor = before;
        before--;
    }
    if (before >= 0) return before;
    return at_cursor;
}
