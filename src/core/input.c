#include "core/input.h"

#include "core/utf8.h"

#define ESC 0x1B

typedef enum ParseResult {
    PARSE_NEED_MORE, // the bytes so far are the start of something longer
    PARSE_EVENT,     // *out is filled in
    PARSE_SKIP       // consumed, but nothing to report
} ParseResult;

static ParseResult emit_key(InputEvent *out, u32 code, u32 mods) {
    out->kind = INPUT_KEY;
    out->key = key_normalize(key_new(code, mods));
    return PARSE_EVENT;
}

static ParseResult emit_unknown(InputEvent *out, const u8 *buf, isize len) {
    out->kind = INPUT_UNKNOWN;
    out->text = (Str){buf, len};
    return PARSE_EVENT;
}

// ---------------------------------------------------------------------------
// Characters
// ---------------------------------------------------------------------------

// Keys that arrive as a single control byte.
static ParseResult control_key(u8 b, InputEvent *out) {
    switch (b) {
    case 0x00: return emit_key(out, ' ', KEY_MOD_CTRL);
    case 0x09: return emit_key(out, KEY_TAB, 0);
    case 0x0D: return emit_key(out, KEY_ENTER, 0);
    case 0x7F: return emit_key(out, KEY_BACKSPACE, 0);
    case 0x1C: return emit_key(out, '\\', KEY_MOD_CTRL);
    case 0x1D: return emit_key(out, ']', KEY_MOD_CTRL);
    case 0x1E: return emit_key(out, '^', KEY_MOD_CTRL);
    case 0x1F: return emit_key(out, '_', KEY_MOD_CTRL);
    default: break;
    }
    // 0x01..0x1A are Ctrl+a..z. Ctrl+h (0x08) and Ctrl+j (0x0A) are
    // reported as such: without the kitty protocol a terminal cannot tell
    // them apart from Ctrl+Backspace and Ctrl+Enter.
    return emit_key(out, (u32)('a' + b - 1), KEY_MOD_CTRL);
}

// A control byte or one UTF-8 character at the front of `buf`. Not ESC.
static ParseResult parse_plain(const u8 *buf, isize len, bool flush, isize *consumed,
                               InputEvent *out) {
    Str s = {buf, len};
    Utf8Decoded d;
    u8 b = buf[0];

    if (b < 0x20 || b == 0x7F) {
        *consumed = 1;
        return control_key(b, out);
    }
    d = utf8_decode(s, 0);
    // Ill-formed and running off the end: possibly a character whose
    // remaining bytes have not arrived.
    if (!d.valid && d.len == len && len < UTF8_MAX_BYTES && !flush) return PARSE_NEED_MORE;
    *consumed = d.len;
    if (!d.valid) return emit_unknown(out, buf, d.len);
    return emit_key(out, d.codepoint, 0);
}

// ---------------------------------------------------------------------------
// CSI sequences: ESC [ parameters intermediates final
// ---------------------------------------------------------------------------

enum { CSI_MAX_PARAMS = 8, CSI_MAX_SUBPARAMS = 3 };

typedef struct Csi {
    i32 param[CSI_MAX_PARAMS][CSI_MAX_SUBPARAMS]; // 0 where absent
    i32 count;
    u8 marker; // '<', '=', '>' or '?' right after the '[', else 0
    u8 final;
} Csi;

// xterm and kitty both send modifiers as 1 + a bit set.
static u32 csi_mods(i32 value) {
    u32 bits = value > 0 ? (u32)(value - 1) : 0;
    u32 mods = 0;
    if (bits & 1) mods |= KEY_MOD_SHIFT;
    if (bits & 2) mods |= KEY_MOD_ALT;
    if (bits & 4) mods |= KEY_MOD_CTRL;
    if (bits & 8) mods |= KEY_MOD_SUPER;
    return mods;
}

// Keys sent as CSI <letter>, optionally CSI 1 ; <mods> <letter>.
static u32 csi_letter_key(u8 final) {
    switch (final) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'E': return KEY_BEGIN;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case 'P': return KEY_F1;
    case 'Q': return KEY_F1 + 1;
    case 'R': return KEY_F1 + 2;
    case 'S': return KEY_F1 + 3;
    default: return 0;
    }
}

// Keys sent as CSI <number> ~.
static u32 csi_tilde_key(i32 n) {
    switch (n) {
    case 1:
    case 7: return KEY_HOME;
    case 2: return KEY_INSERT;
    case 3: return KEY_DELETE;
    case 4:
    case 8: return KEY_END;
    case 5: return KEY_PAGE_UP;
    case 6: return KEY_PAGE_DOWN;
    default: break;
    }
    // The function keys skip a number here and there, for historical reasons.
    if (n >= 11 && n <= 15) return KEY_F1 + (u32)(n - 11);
    if (n >= 17 && n <= 21) return KEY_F1 + 5 + (u32)(n - 17);
    if (n >= 23 && n <= 26) return KEY_F1 + 10 + (u32)(n - 23);
    if (n >= 28 && n <= 29) return KEY_F1 + 14 + (u32)(n - 28);
    if (n >= 31 && n <= 34) return KEY_F1 + 16 + (u32)(n - 31);
    return 0;
}

// Key numbers of the kitty keyboard protocol (CSI <number> u). Character
// keys are their code point. The ranges above 57344 are from the protocol's
// table of functional keys; keys we have no use for (media keys, lone
// modifiers, lock keys) return 0.
static u32 kitty_key(i32 n) {
    static const u8 KEYPAD[] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
                                '.', '/', '*', '-', '+'};
    static const u32 KEYPAD_NAV[] = {KEY_LEFT,      KEY_RIGHT, KEY_UP,  KEY_DOWN,   KEY_PAGE_UP,
                                     KEY_PAGE_DOWN, KEY_HOME,  KEY_END, KEY_INSERT, KEY_DELETE,
                                     KEY_BEGIN};
    switch (n) {
    case 9: return KEY_TAB;
    case 13: return KEY_ENTER;
    case 27: return KEY_ESC;
    case 127: return KEY_BACKSPACE;
    case 57414: return KEY_ENTER; // keypad enter
    case 57415: return '=';       // keypad equals
    default: break;
    }
    if (n >= 57376 && n <= 57376 + (KEY_F_COUNT - 13)) return KEY_F1 + 12 + (u32)(n - 57376); // F13..
    if (n >= 57399 && n < 57399 + (i32)ARRAY_COUNT(KEYPAD)) return KEYPAD[n - 57399];
    if (n >= 57417 && n < 57417 + (i32)ARRAY_COUNT(KEYPAD_NAV)) return KEYPAD_NAV[n - 57417];
    if (n >= 57344 && n <= 63743) return 0; // the rest of the private-use block
    if (n >= ' ' && (u32)n <= UTF8_MAX_CODEPOINT && n != 127) return (u32)n;
    return 0;
}

static ParseResult csi_mouse(const Csi *c, InputEvent *out) {
    static const MouseButton WHEEL[] = {MOUSE_WHEEL_UP, MOUSE_WHEEL_DOWN, MOUSE_WHEEL_LEFT,
                                        MOUSE_WHEEL_RIGHT};
    static const MouseButton BUTTON[] = {MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT, MOUSE_NONE};
    u32 b = (u32)c->param[0][0];
    bool motion = (b & 32) != 0;

    out->kind = INPUT_MOUSE;
    out->column = c->param[1][0] > 0 ? c->param[1][0] - 1 : 0;
    out->row = c->param[2][0] > 0 ? c->param[2][0] - 1 : 0;
    out->mods = ((b & 4) ? KEY_MOD_SHIFT : 0U) | ((b & 8) ? KEY_MOD_ALT : 0U) |
                ((b & 16) ? KEY_MOD_CTRL : 0U);
    if (b & 64) {
        out->button = WHEEL[b & 3];
        out->action = MOUSE_PRESS;
    } else {
        out->button = BUTTON[b & 3];
        if (motion) {
            out->action = out->button == MOUSE_NONE ? MOUSE_MOVE : MOUSE_DRAG;
        } else {
            out->action = c->final == 'm' ? MOUSE_RELEASE : MOUSE_PRESS;
        }
    }
    return PARSE_EVENT;
}

static ParseResult csi_reply(const Csi *c, const u8 *buf, isize len, InputEvent *out) {
    out->kind = INPUT_REPLY;
    out->text = (Str){buf, len};
    out->reply_final = c->final;
    out->reply_private = c->marker == '?';
    out->reply_param[0] = c->param[0][0];
    out->reply_param[1] = c->param[1][0];
    return PARSE_EVENT;
}

// Acts on a complete CSI sequence `buf[0..len)`.
static ParseResult csi_dispatch(InputParser *p, const Csi *c, const u8 *buf, isize len,
                                InputEvent *out) {
    u32 mods = csi_mods(c->param[1][0]);
    i32 event_type = c->param[1][1]; // kitty: 1 press, 2 repeat, 3 release
    u32 code;

    if (c->marker == '<' && (c->final == 'M' || c->final == 'm')) return csi_mouse(c, out);
    if (c->marker == '?') return csi_reply(c, buf, len, out);
    if (c->marker != 0) return emit_unknown(out, buf, len);

    switch (c->final) {
    case 'u': // kitty keyboard protocol
        if (event_type == 3) return PARSE_SKIP;
        code = kitty_key(c->param[0][0]);
        // With "report alternate keys" on, the shifted character comes as a
        // sub-parameter; use it, and Shift has then been accounted for.
        if ((mods & KEY_MOD_SHIFT) && c->param[0][1] > ' ' && kitty_key(c->param[0][1]) != 0) {
            code = kitty_key(c->param[0][1]);
            mods &= ~(u32)KEY_MOD_SHIFT;
        }
        return code ? emit_key(out, code, mods) : emit_unknown(out, buf, len);

    case '~':
        if (c->param[0][0] == 200) {
            p->in_paste = true;
            return PARSE_SKIP;
        }
        if (c->param[0][0] == 201) return PARSE_SKIP; // paste end with no start
        if (c->param[0][0] == 27 && c->count >= 3) {
            // xterm "modifyOtherKeys": CSI 27 ; mods ; code ~
            code = kitty_key(c->param[2][0]);
            return code ? emit_key(out, code, mods) : emit_unknown(out, buf, len);
        }
        if (event_type == 3) return PARSE_SKIP;
        code = csi_tilde_key(c->param[0][0]);
        return code ? emit_key(out, code, mods) : emit_unknown(out, buf, len);

    case 'Z': return emit_key(out, KEY_TAB, KEY_MOD_SHIFT | mods);
    case 'I':
        out->kind = INPUT_FOCUS_IN;
        return PARSE_EVENT;
    case 'O':
        out->kind = INPUT_FOCUS_OUT;
        return PARSE_EVENT;

    case 'R':
        // F3 is CSI R or CSI 1 ; mods R. A cursor position report has the
        // same shape with a row number first; anything but row 1 is that.
        if (c->param[0][0] > 1) return csi_reply(c, buf, len, out);
        break;
    case 'c':
    case 'n':
    case 't':
    case 'y': return csi_reply(c, buf, len, out);
    default: break;
    }

    code = csi_letter_key(c->final);
    if (!code) return emit_unknown(out, buf, len);
    if (event_type == 3) return PARSE_SKIP;
    return emit_key(out, code, mods);
}

// `buf` starts with ESC [.
static ParseResult parse_csi(InputParser *p, const u8 *buf, isize len, bool flush,
                             isize *consumed, InputEvent *out) {
    Csi c = {0};
    isize i = 2;
    i32 sub = 0;
    bool any_digit = false;

    if (i < len && buf[i] >= '<' && buf[i] <= '?') c.marker = buf[i++];

    // Parameters: numbers separated by ';', with ':' between sub-parameters.
    for (; i < len && buf[i] >= 0x30 && buf[i] <= 0x3F; i++) {
        u8 b = buf[i];
        if (b >= '0' && b <= '9') {
            if (c.count < CSI_MAX_PARAMS && sub < CSI_MAX_SUBPARAMS) {
                i32 *slot = &c.param[c.count][sub];
                if (*slot < 100000000) *slot = *slot * 10 + (b - '0');
            }
            any_digit = true;
        } else if (b == ';') {
            if (c.count < CSI_MAX_PARAMS) c.count++;
            sub = 0;
        } else if (b == ':') {
            sub++;
        }
        // '<' '=' '>' '?' past the first position: malformed, ignored
    }
    // The last parameter has no ';' after it.
    if ((any_digit || c.count > 0) && c.count < CSI_MAX_PARAMS) c.count++;
    while (i < len && buf[i] >= 0x20 && buf[i] <= 0x2F) i++; // intermediates

    if (i >= len) {
        if (!flush) return PARSE_NEED_MORE;
        // Nothing more is coming. "ESC [" alone was Alt+[; anything longer
        // is a sequence that never finished.
        *consumed = len;
        if (len == 2) return emit_key(out, '[', KEY_MOD_ALT);
        return emit_unknown(out, buf, len);
    }
    if (buf[i] < 0x40 || buf[i] > 0x7E) {
        // Not a final byte: the sequence is broken. Drop it up to here and
        // let the offending byte be read on its own.
        *consumed = i;
        return emit_unknown(out, buf, i);
    }
    c.final = buf[i];
    *consumed = i + 1;
    return csi_dispatch(p, &c, buf, i + 1, out);
}

// ---------------------------------------------------------------------------
// String sequences: ESC ] ... (OSC) and ESC P ... (DCS)
// ---------------------------------------------------------------------------

// `buf` starts with ESC ] or ESC P. With nothing more it is Alt and that
// character, once nothing else is coming, as for ESC [ (parse_escape). The
// string ends
// with ST (ESC \), or BEL for an OSC; it holds no other control byte. One
// that has any, or an ESC that does not start ST, was broken off: what came
// before is dropped and the byte is read afresh. One that fills `pending`
// without ending is dropped too, and what follows is read as it comes.
static ParseResult parse_string(const InputParser *p, const u8 *buf, isize len, bool flush,
                                isize *consumed, InputEvent *out) {
    isize limit = (isize)sizeof p->pending;
    isize i, body = 2, number = 0;

    for (i = 2; i < len && i < limit; i++) {
        u8 b = buf[i];
        bool st = b == ESC && i + 1 < len && buf[i + 1] == '\\';
        if (!st && !(b == 0x07 && buf[1] == ']')) {
            if (b == ESC && i + 1 == len && !flush) return PARSE_NEED_MORE;
            if (b >= 0x20) continue;
            *consumed = i;
            return emit_unknown(out, buf, i);
        }
        *consumed = i + (st ? 2 : 1);
        if (buf[1] == ']') {
            while (body < i && buf[body] >= '0' && buf[body] <= '9' && number < 100000) {
                number = number * 10 + (buf[body++] - '0');
            }
            if (body < i && buf[body] == ';') body++;
        }
        out->kind = INPUT_REPLY;
        out->reply_final = buf[1];
        out->reply_param[0] = (i32)number;
        out->text = (Str){buf + body, i - body};
        return PARSE_EVENT;
    }
    if (i < limit) return PARSE_NEED_MORE;
    *consumed = limit;
    return emit_unknown(out, buf, limit);
}

// ---------------------------------------------------------------------------
// Escape sequences
// ---------------------------------------------------------------------------

// `buf` starts with ESC.
static ParseResult parse_escape(InputParser *p, const u8 *buf, isize len, bool flush,
                                isize *consumed, InputEvent *out) {
    ParseResult r;
    isize n = 0;
    u32 key;

    if (len == 1) {
        if (!flush) return PARSE_NEED_MORE;
        *consumed = 1;
        return emit_key(out, KEY_ESC, 0);
    }
    switch (buf[1]) {
    case '[': return parse_csi(p, buf, len, flush, consumed, out);
    case ']':
    case 'P':
        if (len > 2 || !flush) return parse_string(p, buf, len, flush, consumed, out);
        break;
    case 'O':
        if (len < 3) {
            if (!flush) return PARSE_NEED_MORE;
            *consumed = 2;
            return emit_key(out, 'O', KEY_MOD_ALT);
        }
        *consumed = 3;
        // Keys sent as ESC O <letter> (SS3), by terminals in "application" mode.
        key = csi_letter_key(buf[2]);
        if (key) return emit_key(out, key, 0);
        return emit_unknown(out, buf, 3);
    case ESC:
        // Two in a row: the first is the Escape key, the second starts
        // whatever comes next.
        *consumed = 1;
        return emit_key(out, KEY_ESC, 0);
    default: break;
    }

    // ESC followed by a character is that character with Alt.
    r = parse_plain(buf + 1, len - 1, flush, &n, out);
    if (r == PARSE_NEED_MORE) return PARSE_NEED_MORE;
    *consumed = n + 1;
    if (out->kind == INPUT_KEY) {
        out->key.mods |= KEY_MOD_ALT;
    } else {
        out->text = (Str){buf, n + 1};
    }
    return r;
}

// Parses one item from the front of `buf[0..len)`, len > 0.
static ParseResult parse_one(InputParser *p, const u8 *buf, isize len, bool flush, isize *consumed,
                             InputEvent *out) {
    *out = (InputEvent){0};
    *consumed = 0;
    if (buf[0] == ESC) return parse_escape(p, buf, len, flush, consumed, out);
    return parse_plain(buf, len, flush, consumed, out);
}

// ---------------------------------------------------------------------------
// Bracketed paste
// ---------------------------------------------------------------------------

static const u8 PASTE_END[] = {ESC, '[', '2', '0', '1', '~'};

static void emit_paste(InputEvent *out, const u8 *text, isize len, bool end) {
    *out = (InputEvent){0};
    out->kind = INPUT_PASTE;
    out->text = (Str){text, len};
    out->paste_end = end;
}

// Inside a paste everything is text, up to the end marker. `pending` holds a
// possible start of that marker.
static bool paste_next(InputParser *p, Str *input, InputEvent *out) {
    while (input->len > 0) {
        if (p->pending_len == 0) {
            const u8 *esc = memchr(input->ptr, ESC, (usize)input->len);
            isize n = esc ? (isize)(esc - input->ptr) : input->len;
            if (n > 0) {
                // Text up to the next ESC, straight from the input.
                emit_paste(out, input->ptr, n, false);
                input->ptr += n;
                input->len -= n;
                return true;
            }
        }
        // Collect what may be the end marker, a byte at a time.
        p->pending[p->pending_len++] = input->ptr[0];
        input->ptr++;
        input->len--;
        if (p->pending[p->pending_len - 1] != PASTE_END[p->pending_len - 1]) {
            // Not the marker after all: it was text. If the byte that broke
            // the match is itself an ESC, it may start the real marker.
            bool restart = p->pending[p->pending_len - 1] == ESC && p->pending_len > 1;
            isize n = restart ? p->pending_len - 1 : p->pending_len;
            emit_paste(out, p->pending, n, false);
            // The event's text stays in `pending` until the next call; the
            // ESC kept for a restart is put back in front of the input by
            // rewinding it one byte, which is always possible here.
            if (restart) {
                input->ptr--;
                input->len++;
            }
            p->pending_len = 0;
            return true;
        }
        if (p->pending_len == (i32)sizeof PASTE_END) {
            p->pending_len = 0;
            p->in_paste = false;
            emit_paste(out, NULL, 0, true);
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------

void input_parser_init(InputParser *p) {
    p->pending_len = 0;
    p->in_paste = false;
}

// Removes `n` bytes from the front of `pending`.
static void pending_drop(InputParser *p, isize n) {
    isize rest = p->pending_len - n;
    if (rest > 0) memmove(p->pending, p->pending + n, (usize)rest);
    p->pending_len = (i32)rest;
}

bool input_parser_next(InputParser *p, Str *input, InputEvent *out) {
    ParseResult r;
    isize consumed;

    for (;;) {
        if (p->in_paste) {
            if (paste_next(p, input, out)) return true;
            if (p->in_paste) return false; // input used up, still in the paste
            continue;
        }
        if (p->pending_len > 0) {
            // Continuing an item begun earlier. Try what is held; if it is
            // still incomplete, add one byte of input and try again.
            r = parse_one(p, p->pending, p->pending_len, false, &consumed, out);
            if (r == PARSE_NEED_MORE) {
                if (input->len == 0) return false;
                if (p->pending_len == (i32)sizeof p->pending) {
                    // Longer than any real sequence: noise.
                    (void)emit_unknown(out, p->pending, p->pending_len);
                    p->pending_len = 0;
                    return true;
                }
                p->pending[p->pending_len++] = input->ptr[0];
                input->ptr++;
                input->len--;
                continue;
            }
            // What is left moves to the front, over any text the event
            // points at; no event that leaves a remainder needs its text.
            if (consumed < p->pending_len) out->text = (Str){0};
            pending_drop(p, consumed);
            if (r == PARSE_EVENT) return true;
            continue;
        }

        // The usual case: a whole item sits at the front of the input.
        if (input->len == 0) return false;
        r = parse_one(p, input->ptr, input->len, false, &consumed, out);
        if (r != PARSE_NEED_MORE) {
            input->ptr += consumed;
            input->len -= consumed;
            if (r == PARSE_EVENT) return true;
            continue;
        }
        // The input ends part-way through an item. Keep the part, unless it
        // is longer than any real sequence, in which case it is noise.
        if (input->len > (isize)sizeof p->pending) {
            (void)emit_unknown(out, input->ptr, input->len);
            input->ptr += input->len;
            input->len = 0;
            return true;
        }
        memcpy(p->pending, input->ptr, (usize)input->len);
        p->pending_len = (i32)input->len;
        input->ptr += input->len;
        input->len = 0;
        return false;
    }
}

bool input_parser_has_pending(const InputParser *p) {
    const u8 *held = p->pending;
    i32 n = p->pending_len;
    if (n == 0 || p->in_paste) return false;
    if (n > 2 && held[0] == ESC && (held[1] == ']' || held[1] == 'P')) return held[n - 1] == ESC;
    return true;
}

bool input_parser_flush(InputParser *p, InputEvent *out) {
    ParseResult r;
    isize consumed;

    while (input_parser_has_pending(p)) {
        r = parse_one(p, p->pending, p->pending_len, true, &consumed, out);
        ASSERT(r != PARSE_NEED_MORE && consumed > 0);
        if (consumed < p->pending_len) out->text = (Str){0};
        pending_drop(p, consumed);
        if (r == PARSE_EVENT) return true;
    }
    return false;
}
