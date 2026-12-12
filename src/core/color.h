// Color: reading the colours a terminal reports, and judging them.
#ifndef CELIX_CORE_COLOR_H
#define CELIX_CORE_COLOR_H

#include "base/base.h"
#include "core/grid.h"

// Reads a colour as xterm reports it: "rgb:" and three hexadecimal numbers
// of one to four digits, separated by '/', each scaled to its own range
// ("rgb:f/8/0" and "rgb:ffff/8888/0000" are the same colour). CX_ERR_INVALID_ARG
// for anything else, with `*out` COLOR_DEFAULT.
MUST_CHECK Status color_parse_xterm(Str text, Color *out);

// True if the colour is light: its luminance is above the middle. `c` must be RGB.
bool color_is_light(Color c);

#endif
