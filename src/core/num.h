// Num: small arithmetic on sizes and offsets that would otherwise be
// written out, slightly differently, wherever it is needed.
#ifndef CELIX_CORE_NUM_H
#define CELIX_CORE_NUM_H

#include "base/base.h"

static inline isize num_min(isize a, isize b) {
    return a < b ? a : b;
}

static inline isize num_max(isize a, isize b) {
    return a > b ? a : b;
}

// `v` brought within [lo, hi]. Requires lo <= hi.
static inline isize num_clamp(isize v, isize lo, isize hi) {
    return num_min(num_max(v, lo), hi);
}

#endif
