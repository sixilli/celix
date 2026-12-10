#include "core/byte_ring.h"

#include "test.h"

void test_byte_ring(void) {
    ByteRing r;
    u8 buf[8];
    Arena a;
    Str got;

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    byte_ring_init(&r, buf, (isize)sizeof buf);
    CHECK(byte_ring_read(&r, &a, &got) == CX_OK && got.len == 0);

    byte_ring_write(&r, S("abc"));
    byte_ring_write(&r, S(""));
    CHECK(byte_ring_read(&r, &a, &got) == CX_OK && str_eq(got, S("abc")));

    // Full to the brim, then past it: the oldest go, across the end of the buffer.
    byte_ring_write(&r, S("defgh"));
    CHECK(byte_ring_read(&r, &a, &got) == CX_OK && str_eq(got, S("abcdefgh")));
    byte_ring_write(&r, S("ij"));
    CHECK(byte_ring_read(&r, &a, &got) == CX_OK && str_eq(got, S("cdefghij")));
    byte_ring_write(&r, S("klmnop"));
    CHECK(byte_ring_read(&r, &a, &got) == CX_OK && str_eq(got, S("ijklmnop")));

    // More at once than the ring holds: the last of it.
    byte_ring_write(&r, S("0123456789"));
    CHECK(byte_ring_read(&r, &a, &got) == CX_OK && str_eq(got, S("23456789")));

    arena_destroy(&a);
}
