#include "core/input.h"

#include "test.h"

// Renders an event as text, so a whole stream of events can be compared
// with one expected string. Keys use the key notation.
//
// Pasted text arrives in however many pieces the input happened to be cut
// into; consecutive pieces are joined here, so the expected string does not
// depend on that. `*paste_open` carries that state between calls.
static Status describe(const InputEvent *e, StrBuf *out, bool *paste_open) {
    static const char *const BUTTONS[] = {"none", "left", "middle", "right",
                                          "wheel-up", "wheel-down", "wheel-left", "wheel-right"};
    static const char *const ACTIONS[] = {"press", "release", "drag", "move"};
    bool continuing = *paste_open && e->kind == INPUT_PASTE && !e->paste_end;
    *paste_open = e->kind == INPUT_PASTE && !e->paste_end;
    if (continuing) {
        out->len--; // reopen the "<paste:...>" written last time
        TRY(strbuf_append(out, e->text));
        return strbuf_append_byte(out, '>');
    }
    if (out->len > 0) TRY(strbuf_append_byte(out, ' '));
    switch (e->kind) {
    case INPUT_KEY: return key_format(e->key, out);
    case INPUT_PASTE:
        if (e->paste_end) return strbuf_append(out, S("<paste-end>"));
        return strbuf_appendf(out, "<paste:%.*s>", (int)e->text.len, (const char *)e->text.ptr);
    case INPUT_MOUSE:
        return strbuf_appendf(out, "<%s %s %d,%d%s%s%s>", BUTTONS[e->button], ACTIONS[e->action],
                              (int)e->column, (int)e->row, (e->mods & KEY_MOD_CTRL) ? " C" : "",
                              (e->mods & KEY_MOD_ALT) ? " A" : "",
                              (e->mods & KEY_MOD_SHIFT) ? " S" : "");
    case INPUT_FOCUS_IN: return strbuf_append(out, S("<focus-in>"));
    case INPUT_FOCUS_OUT: return strbuf_append(out, S("<focus-out>"));
    case INPUT_REPLY:
        if (e->reply_final == ']' || e->reply_final == 'P') {
            return strbuf_appendf(out, "<string %c %d %.*s>", e->reply_final,
                                  (int)e->reply_param[0], (int)e->text.len,
                                  (const char *)e->text.ptr);
        }
        return strbuf_appendf(out, "<reply %s%c %d %d>", e->reply_private ? "?" : "",
                              e->reply_final, (int)e->reply_param[0], (int)e->reply_param[1]);
    case INPUT_UNKNOWN: return strbuf_append(out, S("<unknown>"));
    }
    return CX_OK;
}

// Feeds `bytes` to a fresh parser in pieces of `piece` bytes, flushes at the
// end, and returns the description of every event.
static Status run(Arena *a, Str bytes, isize piece, Str *out) {
    InputParser p;
    InputEvent e;
    StrBuf buf;
    isize at = 0;
    bool paste_open = false;

    strbuf_init(&buf, a);
    input_parser_init(&p);
    while (at < bytes.len) {
        isize n = bytes.len - at < piece ? bytes.len - at : piece;
        Str input = {bytes.ptr + at, n};
        while (input_parser_next(&p, &input, &e)) TRY(describe(&e, &buf, &paste_open));
        if (input.len != 0) return CX_ERR_IO; // the parser must take everything
        at += n;
    }
    while (input_parser_flush(&p, &e)) TRY(describe(&e, &buf, &paste_open));
    if (input_parser_has_pending(&p)) return CX_ERR_IO;
    *out = strbuf_str(&buf);
    return CX_OK;
}

// The events for `bytes` are `want`, whether the bytes arrive all at once,
// one at a time, or in threes.
static bool parses(Arena *a, Str bytes, Str want) {
    static const isize PIECES[] = {1 << 20, 1, 3};
    usize i;
    bool ok = true;
    for (i = 0; i < ARRAY_COUNT(PIECES) && ok; i++) {
        ArenaMark mark = arena_mark(a);
        Str got = {0};
        if (run(a, bytes, PIECES[i], &got) != CX_OK || !str_eq(got, want)) {
            fprintf(stderr, "  input test (pieces of %d): got  \"%.*s\"\n", (int)PIECES[i],
                    (int)got.len, (const char *)got.ptr);
            fprintf(stderr, "                             want \"%.*s\"\n", (int)want.len,
                    (const char *)want.ptr);
            ok = false;
        }
        arena_rewind(mark);
    }
    return ok;
}

#define PARSES(bytes, want) parses(&a, S(bytes), S(want))

void test_input(void) {
    Arena a;
    CHECK(arena_init(&a, MB(8)) == CX_OK);

    // --- Characters ---
    CHECK(PARSES("abc", "a b c"));
    CHECK(PARSES("aB;", "a B ;"));
    CHECK(PARSES(" ", "space"));
    CHECK(PARSES("\xC3\xA9\xE6\x97\xA5\xF0\x9F\x98\x80", "\xC3\xA9 \xE6\x97\xA5 \xF0\x9F\x98\x80"));
    CHECK(PARSES("a\xFF" "b", "a <unknown> b"));
    CHECK(PARSES("\xE2\x82", "<unknown>")); // a character that never completed

    // --- Control characters ---
    CHECK(PARSES("\r", "enter"));
    CHECK(PARSES("\t", "tab"));
    CHECK(PARSES("\x7F", "backspace"));
    CHECK(PARSES("\x01\x03\x1A", "C-a C-c C-z"));
    CHECK(PARSES("\x08\n", "C-h C-j"));
    CHECK(PARSES("\0", "C-space"));
    CHECK(PARSES("\x1C\x1D\x1E\x1F", "C-\\ C-] C-^ C-_"));

    // --- Escape and Alt ---
    CHECK(PARSES("\x1B", "esc"));           // alone, after the wait
    CHECK(PARSES("\x1B" "a", "A-a"));
    CHECK(PARSES("\x1B" "A", "A-A"));
    CHECK(PARSES("\x1B\r", "A-enter"));
    CHECK(PARSES("\x1B\x7F", "A-backspace"));
    CHECK(PARSES("\x1B\x01", "C-A-a"));
    CHECK(PARSES("\x1B\xC3\xA9", "A-\xC3\xA9"));
    CHECK(PARSES("\x1B\x1B", "esc esc"));
    CHECK(PARSES("\x1B\x1B[A", "esc up"));
    CHECK(PARSES("\x1B[", "A-["));          // ESC [ and then nothing
    CHECK(PARSES("\x1BO", "A-O"));

    // --- Cursor and editing keys ---
    CHECK(PARSES("\x1B[A\x1B[B\x1B[C\x1B[D", "up down right left"));
    CHECK(PARSES("\x1B[H\x1B[F", "home end"));
    CHECK(PARSES("\x1BOA\x1BOB\x1BOH\x1BOF", "up down home end"));
    CHECK(PARSES("\x1B[1~\x1B[4~\x1B[7~\x1B[8~", "home end home end"));
    CHECK(PARSES("\x1B[2~\x1B[3~\x1B[5~\x1B[6~", "insert del pageup pagedown"));
    CHECK(PARSES("\x1B[Z", "S-tab"));
    CHECK(PARSES("\x1B[E\x1BOE\x1B[1;5E", "begin begin C-begin")); // keypad 5, num lock off

    // --- Modifiers on them ---
    CHECK(PARSES("\x1B[1;2A", "S-up"));
    CHECK(PARSES("\x1B[1;3B", "A-down"));
    CHECK(PARSES("\x1B[1;5C", "C-right"));
    CHECK(PARSES("\x1B[1;6D", "C-S-left"));
    CHECK(PARSES("\x1B[1;8H", "C-A-S-home"));
    CHECK(PARSES("\x1B[3;5~", "C-del"));
    CHECK(PARSES("\x1B[5;3~", "A-pageup"));
    CHECK(PARSES("\x1B[1;9A", "W-up"));

    // --- Function keys ---
    CHECK(PARSES("\x1BOP\x1BOQ\x1BOR\x1BOS", "f1 f2 f3 f4"));
    CHECK(PARSES("\x1B[11~\x1B[12~\x1B[13~\x1B[14~\x1B[15~", "f1 f2 f3 f4 f5"));
    CHECK(PARSES("\x1B[17~\x1B[18~\x1B[19~\x1B[20~\x1B[21~", "f6 f7 f8 f9 f10"));
    CHECK(PARSES("\x1B[23~\x1B[24~", "f11 f12"));
    CHECK(PARSES("\x1B[1;2P\x1B[1;5S\x1B[15;2~", "S-f1 C-f4 S-f5"));
    CHECK(PARSES("\x1B[R\x1B[1;2R", "f3 S-f3"));

    // --- kitty keyboard protocol ---
    CHECK(PARSES("\x1B[97u", "a"));
    CHECK(PARSES("\x1B[97;5u", "C-a"));
    CHECK(PARSES("\x1B[97;2u", "A"));           // shift + a, no alternate given
    CHECK(PARSES("\x1B[97:65;2u", "A"));        // with the shifted key reported
    CHECK(PARSES("\x1B[49:33;2u", "!"));        // shift + 1 is "!"
    CHECK(PARSES("\x1B[49;2u", "S-1"));         // and without the alternate
    CHECK(PARSES("\x1B[97;6u", "C-A"));
    CHECK(PARSES("\x1B[27u", "esc"));           // Escape is unambiguous here
    CHECK(PARSES("\x1B[13;5u", "C-enter"));
    CHECK(PARSES("\x1B[9;5u", "C-tab"));
    CHECK(PARSES("\x1B[127;5u", "C-backspace"));
    CHECK(PARSES("\x1B[32;5u", "C-space"));
    CHECK(PARSES("\x1B[104;5u\x1B[105;5u", "C-h C-i")); // distinct from backspace and tab
    CHECK(PARSES("\x1B[233;3u", "A-\xC3\xA9"));
    CHECK(PARSES("\x1B[57376u\x1B[57387u", "f13 f24"));
    CHECK(PARSES("\x1B[57400u\x1B[57414u\x1B[57419u\x1B[57427u", "1 enter up begin")); // keypad
    CHECK(PARSES("\x1B[57358u", "<unknown>"));  // caps lock on its own
    CHECK(PARSES("\x1B[97;1:3u", ""));          // key release: ignored
    CHECK(PARSES("\x1B[97;1:2u", "a"));         // key repeat
    CHECK(PARSES("\x1B[1;5:3A", ""));           // release of ctrl+up
    CHECK(PARSES("\x1B[27;5;13~", "C-enter"));  // xterm modifyOtherKeys

    // --- Bracketed paste ---
    CHECK(PARSES("\x1B[200~hello\x1B[201~", "<paste:hello> <paste-end>"));
    CHECK(PARSES("x\x1B[200~\x1B[201~y", "x <paste-end> y"));
    // Pasted escape sequences and control characters are text, not keys.
    CHECK(PARSES("\x1B[200~\x1B[A\r\x1B[201~z", "<paste:\x1B[A\r> <paste-end> z"));
    // Text that looks like the start of the end marker, and an ESC right
    // before the real one.
    CHECK(PARSES("\x1B[200~a\x1B[20b\x1B\x1B[201~", "<paste:a\x1B[20b\x1B> <paste-end>"));
    // A paste that is never closed still delivers its text, up to what may
    // be the start of the end marker.
    CHECK(PARSES("\x1B[200~abc\x1B[2", "<paste:abc>"));
    // The wait for the rest of an escape sequence can run out part of the
    // way through the end marker; the paste still ends when the rest comes.
    {
        InputParser p;
        InputEvent e;
        StrBuf buf;
        bool paste_open = false;
        bool ok = true;
        Str first = S("\x1B[200~abc\x1B[20"), rest = S("1~x");
        strbuf_init(&buf, &a);
        input_parser_init(&p);
        while (ok && input_parser_next(&p, &first, &e)) {
            ok = describe(&e, &buf, &paste_open) == CX_OK;
        }
        while (ok && input_parser_flush(&p, &e)) ok = describe(&e, &buf, &paste_open) == CX_OK;
        while (ok && input_parser_next(&p, &rest, &e)) {
            ok = describe(&e, &buf, &paste_open) == CX_OK;
        }
        if (!str_eq(strbuf_str(&buf), S("<paste:abc> <paste-end> x"))) {
            fprintf(stderr, "  got \"%.*s\"\n", (int)buf.len, (const char *)buf.ptr);
            ok = false;
        }
        CHECK(ok && !p.in_paste);
    }

    // --- Mouse (SGR) ---
    CHECK(PARSES("\x1B[<0;10;5M", "<left press 9,4>"));
    CHECK(PARSES("\x1B[<0;10;5m", "<left release 9,4>"));
    CHECK(PARSES("\x1B[<2;1;1M", "<right press 0,0>"));
    CHECK(PARSES("\x1B[<1;3;4M", "<middle press 2,3>"));
    CHECK(PARSES("\x1B[<32;11;5M", "<left drag 10,4>"));
    CHECK(PARSES("\x1B[<35;11;5M", "<none move 10,4>"));
    CHECK(PARSES("\x1B[<64;2;2M\x1B[<65;2;2M", "<wheel-up press 1,1> <wheel-down press 1,1>"));
    CHECK(PARSES("\x1B[<16;7;8M", "<left press 6,7 C>"));
    CHECK(PARSES("\x1B[<12;7;8M", "<left press 6,7 A S>"));

    // --- Focus and replies ---
    CHECK(PARSES("\x1B[I\x1B[O", "<focus-in> <focus-out>"));
    CHECK(PARSES("\x1B[?62;22c", "<reply ?c 62 22>")); // device attributes
    CHECK(PARSES("\x1B[?1u", "<reply ?u 1 0>"));       // kitty flags
    CHECK(PARSES("\x1B[?2026;2$y", "<reply ?y 2026 2>")); // mode report
    CHECK(PARSES("\x1B[24;80R", "<reply R 24 80>"));   // cursor position

    // --- String replies ---
    CHECK(PARSES("\x1B]11;rgb:1/2/3\x1B\\", "<string ] 11 rgb:1/2/3>"));
    CHECK(PARSES("\x1B]11;rgb:1/2/3\x07" "a", "<string ] 11 rgb:1/2/3> a"));
    CHECK(PARSES("\x1B]52;c;\x1B\\", "<string ] 52 c;>"));
    CHECK(PARSES("\x1BP>|name 1.0\x1B\\" "b", "<string P 0 >|name 1.0> b"));
    CHECK(PARSES("\x1BP>|a\x07", "<unknown> C-g")); // BEL ends only an OSC
    CHECK(PARSES("\x1B]11;rgb\r", "<unknown> enter")); // broken off by a control byte
    CHECK(PARSES("\x1B]11;x\x1B[A", "<unknown> up"));  // and by another sequence
    CHECK(PARSES("\x1B]11;x", "")); // never ended: nothing is reported, nothing typed
    CHECK(PARSES("\x1B]", "A-]"));
    CHECK(PARSES("\x1BP", "A-P"));
    {
        // A string longer than the parser holds is dropped; what follows it
        // is read as it comes.
        StrBuf long_string, want;
        i32 i;
        strbuf_init(&long_string, &a);
        strbuf_init(&want, &a);
        CHECK(strbuf_append(&long_string, S("\x1B]")) == CX_OK);
        for (i = 0; i < 300; i++) CHECK(strbuf_append_byte(&long_string, 'x') == CX_OK);
        CHECK(strbuf_append(&long_string, S("ab")) == CX_OK);
        CHECK(strbuf_append(&want, S("<unknown>")) == CX_OK);
        for (i = 0; i < 46; i++) CHECK(strbuf_append(&want, S(" x")) == CX_OK);
        CHECK(strbuf_append(&want, S(" a b")) == CX_OK);
        CHECK(parses(&a, strbuf_str(&long_string), strbuf_str(&want)));
    }
    {
        // The wait for an Escape key does not cut a string in two; an Escape
        // typed in the middle of one, with nothing after it, is the key.
        InputParser p;
        InputEvent e;
        StrBuf buf;
        bool paste_open = false;
        bool ok = true;
        Str first = S("\x1B]11;rgb:1/"), second = S("2/3\x1B\\"), third = S("\x1B]1;x\x1B");
        strbuf_init(&buf, &a);
        input_parser_init(&p);
        while (ok && input_parser_next(&p, &first, &e)) ok = false;
        ok = ok && !input_parser_has_pending(&p) && !input_parser_flush(&p, &e);
        while (ok && input_parser_next(&p, &second, &e)) {
            ok = describe(&e, &buf, &paste_open) == CX_OK;
        }
        while (ok && input_parser_next(&p, &third, &e)) ok = false;
        ok = ok && input_parser_has_pending(&p);
        while (ok && input_parser_flush(&p, &e)) ok = describe(&e, &buf, &paste_open) == CX_OK;
        if (!str_eq(strbuf_str(&buf), S("<string ] 11 rgb:1/2/3> <unknown> esc"))) {
            fprintf(stderr, "  got \"%.*s\"\n", (int)buf.len, (const char *)buf.ptr);
            ok = false;
        }
        CHECK(ok && !input_parser_has_pending(&p));
    }

    // --- Unknown and malformed sequences never become typing ---
    CHECK(PARSES("\x1B[99~", "<unknown>"));
    CHECK(PARSES("\x1B[5x", "<unknown>"));
    CHECK(PARSES("\x1B[>1;2;3x" "a", "<unknown> a"));
    CHECK(PARSES("\x1B[12" "\r", "<unknown> enter"));  // broken by a control byte
    CHECK(PARSES("\x1B[12", "<unknown>"));             // never finished
    CHECK(PARSES("\x1BOz", "<unknown>"));

    // --- A mixture, as a real session might send it ---
    CHECK(PARSES("i" "hi" "\x1B" "\x1B[1;5C" "\x1B[<0;1;1M" "\x1B[<0;1;1m" ":w\r",
                 "i h i esc C-right <left press 0,0> <left release 0,0> : w enter"));

    // --- Robustness: any bytes at all are consumed without harm ---
    {
        InputParser p;
        InputEvent e;
        u8 noise[4096];
        u64 seed = 99;
        int round, bad = 0;
        // Bytes weighted towards the ones that mean something.
        static const u8 ALPHABET[] = {0x1B, 0x1B, '[', '[', 'O', '<', '?', ';', ':', '~', 'M', 'm', 'u',
                                      '0', '1', '2', '5', '9', 'A', 'R', 'a', ' ', '\r', 0x7F, 0x00,
                                      ']', 'P', 0x07, '\\', 0xC3, 0xA9, 0xE2, 0x82, 0xF0, 0xFF, '$', 'y'};
        input_parser_init(&p);
        for (round = 0; round < 300 && !bad; round++) {
            isize len = (isize)(test_rand(&seed) % sizeof noise), i, events = 0;
            Str input;
            for (i = 0; i < len; i++) {
                noise[i] = test_rand(&seed) % 4 == 0 ? (u8)test_rand(&seed)
                                                     : ALPHABET[test_rand(&seed) % sizeof ALPHABET];
            }
            input = (Str){noise, len};
            while (input_parser_next(&p, &input, &e)) {
                if (++events > len + 300) bad = 1; // no more events than bytes seen
                if ((unsigned)e.kind > INPUT_UNKNOWN) bad = 2;
            }
            if (input.len != 0) bad = 3;
            if (p.pending_len < 0 || p.pending_len > (i32)sizeof p.pending) bad = 4;
            if (round % 7 == 0) {
                while (input_parser_flush(&p, &e)) {
                    if (++events > len + 300) bad = 5;
                }
                if (input_parser_has_pending(&p)) bad = 6;
            }
        }
        if (bad) fprintf(stderr, "input robustness: failure %d in round %d\n", bad, round);
        CHECK(!bad);
    }

    arena_destroy(&a);
}
