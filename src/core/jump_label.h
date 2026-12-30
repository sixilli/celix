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
    u8 text[2]; // one or two characters of the alphabet (`text[1]` is 0 for one)
} JumpLabel;

// A match on screen that may be given a one-character jump label: `pos` is
// where jumping lands, `label_pos` where the label is drawn (-1 if it cannot
// be drawn, though `next` still reserves the character that continues the
// match), and `next` the byte immediately following the match (0 if none).
typedef struct JumpMatch {
    isize pos;
    isize label_pos;
    u8 next;
} JumpMatch;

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

// Assigns one-character labels from `alphabet` to `matches[0..count)`, which
// are in ascending order of `pos` (with `label_pos` strictly ascending among
// those >= 0), skipping any character of `alphabet` that could continue a
// match (`next`, or its lowercase too when `caseless`). Matches with
// `label_pos >= 0` are ranked outward from `cursor`: the nearest strictly
// after `cursor` first, alternating with the nearest strictly before `cursor`,
// and a match right at `cursor` last. Writes the drawn labels (`text[1] = 0`)
// to `out_labels` and their landing positions (`match.pos`) to `out_targets`,
// in ascending order of `label_pos`, and returns how many were assigned (at
// most `alphabet.len`, never more than JUMP_LABEL_ALPHABET_MAX).
isize jump_label_assign_matches(const JumpMatch *matches, isize count, isize cursor, Str alphabet,
                                bool caseless, JumpLabel *out_labels, isize *out_targets);

// True if one of `items[0..count)` is the one-character label `ch`, setting
// `*out_pos` to `targets[i]`; otherwise false and `*out_pos` is 0.
bool jump_label_find_one(const JumpLabel *items, const isize *targets, isize count, u8 ch,
                         isize *out_pos);

// Index in `matches[0..count)` of the first match to jump to on Enter from
// `cursor`: the nearest strictly after `cursor`, or else the nearest strictly
// before `cursor`, or else the one at `cursor`; -1 if `count` is 0.
isize jump_label_nearest_match(const JumpMatch *matches, isize count, isize cursor);

#endif
