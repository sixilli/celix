#include "core/color.h"

#include "core/str.h"

Status color_parse_xterm(Str text, Color *out) {
    u8 channel[3] = {0};
    isize at = 4, c;

    *out = COLOR_DEFAULT;
    if (!str_starts_with(text, S("rgb:"))) return CX_ERR_INVALID_ARG;
    for (c = 0; c < 3; c++) {
        u32 value = 0, scale = 0;
        isize digits = 0;
        for (; at < text.len && str_hex_digit(text.ptr[at]) >= 0; at++, digits++) {
            if (digits == 4) return CX_ERR_INVALID_ARG;
            value = value * 16 + (u32)str_hex_digit(text.ptr[at]);
            scale = scale * 16 + 15;
        }
        if (digits == 0 || (c < 2 ? at >= text.len || text.ptr[at] != '/' : at != text.len)) {
            return CX_ERR_INVALID_ARG;
        }
        channel[c] = (u8)((value * 255 + scale / 2) / scale);
        at++;
    }
    *out = color_rgb(channel[0], channel[1], channel[2]);
    return CX_OK;
}

bool color_is_light(Color c) {
    u32 r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
    return 2126 * r + 7152 * g + 722 * b > 1275000;
}
