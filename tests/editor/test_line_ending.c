// Line endings belong to the document: every line break a command writes is
// the document's own, text put in is made to match, and a text whose lines
// end in "\r\n" moves, selects and changes as its "\n" twin does.
#include "core/text.h"

#include "editor_fixture.h"

#define TWIN_MAX 256

// What a run of keys left behind: the text and the selection.
typedef struct TwinResult {
    char text[TWIN_MAX];
    isize len;
    Range ranges[8];
    isize count;
} TwinResult;

// Starts an editor with `text`, presses `keys`, runs the command line `line`
// if there is one, and records the outcome.
static bool twin_run(const char *text, const char *keys, const char *line, TwinResult *out) {
    static Fixture f; // too big for the stack
    const Selection *sel;
    Str flat;
    bool ok;
    if (!start_with(&f, text)) return false;
    press(&f, keys);
    if (line) command(&f, line);
    sel = &f.ed.doc->selection;
    ok = rope_to_str(&f.check, f.ed.doc->text, &flat) == CX_OK && flat.len < TWIN_MAX &&
         sel->len <= (isize)ARRAY_COUNT(out->ranges);
    if (ok) {
        memcpy(out->text, flat.ptr, (usize)flat.len);
        out->len = flat.len;
        memcpy(out->ranges, sel->items, (usize)sel->len * sizeof *sel->items);
        out->count = sel->len;
    }
    fixture_end(&f);
    return ok;
}

// `p` in the LF text, as a position in its CRLF twin: one more for every
// line break before it.
static isize twin_position(const TwinResult *lf, isize p) {
    isize i, moved = p;
    for (i = 0; i < p; i++) moved += lf->text[i] == '\n';
    return moved;
}

// The same keys on an LF text and on its CRLF twin end in twin texts with
// twin selections.
static bool twins_agree(const char *lf_text, const char *keys, const char *line) {
    static TwinResult lf, crlf;
    char crlf_text[TWIN_MAX], want[2 * TWIN_MAX];
    isize i, n = 0, w = 0;
    bool ok;
    for (i = 0; lf_text[i] && n + 2 < TWIN_MAX; i++) {
        if (lf_text[i] == '\n') crlf_text[n++] = '\r';
        crlf_text[n++] = lf_text[i];
    }
    crlf_text[n] = 0;
    if (!twin_run(lf_text, keys, line, &lf) || !twin_run(crlf_text, keys, line, &crlf)) {
        return false;
    }
    for (i = 0; i < lf.len; i++) {
        if (lf.text[i] == '\n') want[w++] = '\r';
        want[w++] = lf.text[i];
    }
    ok = w == crlf.len && memcmp(want, crlf.text, (usize)w) == 0 && lf.count == crlf.count;
    for (i = 0; ok && i < lf.count; i++) {
        ok = crlf.ranges[i].anchor == twin_position(&lf, lf.ranges[i].anchor) &&
             crlf.ranges[i].head == twin_position(&lf, lf.ranges[i].head);
    }
    if (!ok) {
        fprintf(stderr, "  \"%s\" %s%s: CRLF gave \"", keys, line ? ":" : "", line ? line : "");
        for (i = 0; i < crlf.len; i++) {
            if (crlf.text[i] == '\r') fputs("\\r", stderr);
            else if (crlf.text[i] == '\n') fputs("\\n", stderr);
            else fputc(crlf.text[i], stderr);
        }
        fprintf(stderr, "\"");
        for (i = 0; i < crlf.count; i++) {
            fprintf(stderr, " %d-%d", (int)crlf.ranges[i].anchor, (int)crlf.ranges[i].head);
        }
        fprintf(stderr, "\n");
    }
    return ok;
}

// What writes a line break writes the document's, and `t enter` stops short
// of the whole "\r\n".
static void test_twins(void) {
    static const struct {
        const char *text;
        const char *keys;
        const char *line;
    } CASES[] = {
        {"one two\n\nthree four\n", "t enter", NULL},
        {"one two\n\nthree four\n", "o x esc", NULL},
        {"one two\n\nthree four\n", "O x esc", NULL},
        {"one two\n\nthree four\n", "g l a enter x esc", NULL},
        {"one two\n\nthree four\n", "] space", NULL},
        {"one two\n\nthree four\n", "[ space", NULL},
        {"one two\n\nthree four\n", "w r enter", NULL},
        {"one two\n\nthree four\n", "x", "reflow 4"},
        {"(a)\n", "l m r ( enter", NULL},
        // A last line with no line break is yanked as a line, and a line is
        // pasted after it.
        {"ab\ncd", "j x y p", NULL},
        {"ab\ncd", "x y G p", NULL},
    };
    isize i;
    for (i = 0; i < (isize)ARRAY_COUNT(CASES); i++) {
        CHECK(twins_agree(CASES[i].text, CASES[i].keys, CASES[i].line));
    }
}

// Text put in from outside takes the document's line breaks: a terminal's
// paste, and a register filled elsewhere.
static void test_put_in(void) {
    static Fixture f;
    Str value = S("x\ny\r\n");
    if (!start_with(&f, "a\r\n")) return;
    press(&f, "i");
    editor_handle_paste(&f.ed, S("p\nq\rr"));
    press(&f, "esc");
    CHECK(text_is(&f, "p\r\nq\r\nra\r\n"));
    CHECK(registers_set(&f.ed.registers, 'a', &value, 1) == CX_OK);
    press(&f, "g e \" a p");
    CHECK(text_is(&f, "p\r\nq\r\nra\r\nx\r\ny\r\n"));
    fixture_end(&f);
}

// Several selections yanked to the clipboard are joined by the document's
// line break.
static void test_yank_joined(void) {
    static Fixture f;
    if (!start_with(&f, "ab\r\ncd\r\n")) return;
    f.ed.terminal_clipboard = true;
    press(&f, "C space y");
    CHECK(f.ed.doc->selection.len == 2);
    CHECK(str_eq(strbuf_str(&f.ed.terminal_out), S("\x1B]52;c;YQ0KYw==\x1B\\")));
    fixture_end(&f);
}

// :line-ending says which, or sets it and rewrites the text to match as one
// undo step, the selection keeping to its characters; the status line names
// CRLF.
static void test_line_ending_command(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor;
    char row[512];
    if (!start_with(&f, "ab\ncd\n")) return;
    command(&f, "line-ending");
    CHECK(message_text(&f, "Line endings: LF"));
    CHECK(draw(&f, &g, &cursor) && row_text(&g, f.ed.height - 2, row) && !strstr(row, "CRLF"));
    press(&f, "g l l");
    command(&f, "line-ending crlf");
    CHECK(text_is(&f, "ab\r\ncd\r\n") && sel_is(&f, "2-4"));
    CHECK(message_text(&f, "Line endings: CRLF"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, f.ed.height - 2, "CRLF"));
    press(&f, "u");
    CHECK(text_is(&f, "ab\ncd\n") && f.ed.doc->line_ending == TEXT_LINE_ENDING_CRLF);
    press(&f, "U");
    command(&f, "line-ending LF");
    CHECK(text_is(&f, "ab\ncd\n") && f.ed.doc->line_ending == TEXT_LINE_ENDING_LF);
    command(&f, "line-ending cr");
    CHECK(f.ed.message_is_error && message_text(&f, "lf or crlf"));
    fixture_end(&f);
}

void test_line_ending(void) {
    test_twins();
    test_put_in();
    test_yank_joined();
    test_line_ending_command();
}
