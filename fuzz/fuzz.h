// Fuzz targets: one file per target, each defining the libFuzzer entry point.
//
// `cmake --preset fuzz` builds each into an executable with clang's
// libFuzzer. The ordinary build also compiles the same files, with the entry
// point renamed per target, and tests/fuzz/test_fuzz_corpus.c runs them over
// the checked-in corpus (fuzz/corpus/<target>/) and generated inputs, so that
// they cannot rot.
//
// A target returns 0 for every input. A broken property stops the process
// through FUZZ_REQUIRE, in every build type: an assertion that is compiled
// out of release builds finds nothing there.
#ifndef CELIX_FUZZ_FUZZ_H
#define CELIX_FUZZ_FUZZ_H

#include <stddef.h>
#include <stdint.h>

#include "base/base.h"

#define FUZZ_REQUIRE(c) ((c) ? (void)0 : assert_fail_(#c, __FILE__, __LINE__))

// The input as a Str; `data` may be NULL when `size` is 0.
#define FUZZ_STR(data, size) ((Str){(const u8 *)(data), (isize)(size)})

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#endif
