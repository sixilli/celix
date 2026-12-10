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
