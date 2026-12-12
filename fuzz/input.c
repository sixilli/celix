// Fuzz target: the terminal input decoder (core/input). The first byte says
// where the rest is cut in two, as a terminal's reads cut a stream anywhere.
#include "fuzz/fuzz.h"

#include "core/input.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    InputParser p;
    InputEvent ev;
    Str rest;
    isize cut;
    Str parts[2];

    if (size == 0) return 0;
    rest = FUZZ_STR(data + 1, size - 1);
    cut = (isize)(data[0] % (rest.len + 1));
    parts[0] = (Str){rest.ptr, cut};
    parts[1] = (Str){rest.ptr + cut, rest.len - cut};
    input_parser_init(&p);
    for (i32 part = 0; part < 2; part++) {
        Str in = parts[part];
        while (input_parser_next(&p, &in, &ev)) {
            FUZZ_REQUIRE(ev.kind != INPUT_KEY || ev.key.code < KEY_SPECIAL_END);
            FUZZ_REQUIRE(ev.kind != INPUT_MOUSE || (ev.column >= 0 && ev.row >= 0));
        }
        FUZZ_REQUIRE(in.len == 0);
    }
    while (input_parser_flush(&p, &ev)) {
        FUZZ_REQUIRE(ev.kind != INPUT_KEY || ev.key.code < KEY_SPECIAL_END);
    }
    return 0;
}
