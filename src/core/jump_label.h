// Jump labels: two-character labels for places on screen, chosen by the two
// keys that follow. Which place gets which label is decided here, from the
// places, the cursor and an alphabet; drawing and keys are the editor's.
#ifndef CELIX_CORE_JUMP_LABEL_H
#define CELIX_CORE_JUMP_LABEL_H

#include "base/base.h"

#define JUMP_LABEL_ALPHABET_MAX 32
#define JUMP_LABEL_MAX ((isize)JUMP_LABEL_ALPHABET_MAX * JUMP_LABEL_ALPHABET_MAX)
#define JUMP_LABEL_ALPHABET_DEFAULT "abcdefghijklmnopqrstuvwxyz"

typedef struct JumpLabel {
    isize pos;  // the place the label stands for
    u8 text[2]; // the label: two characters of the alphabet
} JumpLabel;

// CX_OK if `alphabet` can label places: 2 to JUMP_LABEL_ALPHABET_MAX
// printable ASCII characters, none a space and none twice. Otherwise
// CX_ERR_INVALID_ARG, with what is wrong in `err`.
MUST_CHECK Status jump_label_check_alphabet(Str alphabet, Err *err);

// Labels the places `starts[0..count)`, which are in ascending order, for
// the alphabet `alphabet` (valid, see jump_label_check_alphabet). The place
// at or after `cursor` that is nearest it is labelled first, then the
// nearest before it, then the next after, and so on, until the places or
// the labels run out: a label is the alphabet's character `rank / n` and
// then `rank % n`, `n` being its length, `rank` the place's turn. Writes the
// labels of the places that got one to `out`, in the order of the places,
// and returns how many: the smaller of `count` and `n * n`, which is never
// more than JUMP_LABEL_MAX.
isize jump_label_assign(const isize *starts, isize count, isize cursor, Str alphabet,
                        JumpLabel *out);

// Keeps, in order, only the labels of `items[0..count)` that begin with
// `first`, and returns how many that is.
isize jump_label_keep_first(JumpLabel *items, isize count, u8 first);

// True if a label of `items[0..count)` is `first` then `second`, and then
// `*out_pos` is its place; otherwise it is 0.
bool jump_label_find(const JumpLabel *items, isize count, u8 first, u8 second, isize *out_pos);

#endif
