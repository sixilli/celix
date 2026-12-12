#include "core/color.h"

#include "test.h"

static bool reads_as(Str text, Color want) {
    Color got = 1;
    return color_parse_xterm(text, &got) == CX_OK && got == want;
}

static bool refused(Str text) {
    Color got = 1;
    return color_parse_xterm(text, &got) == CX_ERR_INVALID_ARG && got == COLOR_DEFAULT;
}

void test_color(void) {
    CHECK(reads_as(S("rgb:ffff/8000/0000"), color_rgb(255, 128, 0)));
    CHECK(reads_as(S("rgb:ff/80/00"), color_rgb(255, 128, 0)));
    CHECK(reads_as(S("rgb:f/8/0"), color_rgb(255, 136, 0)));
    CHECK(reads_as(S("rgb:282c/2c34/3434"), color_rgb(0x28, 0x2c, 0x34)));
    CHECK(refused(S("")));
    CHECK(refused(S("rgb:")));
    CHECK(refused(S("rgb:ff/ff")));
    CHECK(refused(S("rgb:ff/ff/ff/ff")));
    CHECK(refused(S("rgb:fffff/00/00")));
    CHECK(refused(S("rgb:ff//00")));
    CHECK(refused(S("rgb:gg/00/00")));
    CHECK(refused(S("#ffffff")));

    CHECK(color_is_light(color_rgb(0xff, 0xff, 0xff)));
    CHECK(color_is_light(color_rgb(0xfa, 0xf4, 0xe8)));
    CHECK(!color_is_light(color_rgb(0x28, 0x2c, 0x34)));
    CHECK(!color_is_light(color_rgb(0, 0, 0)));
    CHECK(!color_is_light(color_rgb(0, 0, 0xff)));
    CHECK(color_is_light(color_rgb(0, 0xff, 0)));
}
