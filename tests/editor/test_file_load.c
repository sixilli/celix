#include "editor/file_load.h"

#include "core/encoding.h"
#include "editor/document.h"

#include "editor_fixture.h"

#define BIG "celix_file_load_big.txt"

// About `size` bytes of numbered lines of 26 bytes, each with a character of
// two bytes and one of four in UTF-8, so that reading in chunks cuts through
// some. `bad`, if not 0, takes the place of a byte near the end.
static Str big_text(Arena *a, isize size, u8 bad) {
    StrBuf text;
    isize line = 0;
    strbuf_init(&text, a);
    while (text.len < size) {
        if (strbuf_appendf(&text, "line %07d caf\xC3\xA9 \xF0\x9F\x98\x81 %d\n", (int)line,
                           (int)(line % 10)) != CX_OK) {
            return (Str){0};
        }
        line++;
    }
    if (bad) text.ptr[text.len - 100] = bad;
    return strbuf_str(&text);
}

// The same text as UTF-16LE, with a byte order mark if `bom`. With `broken`,
// a line break near the end becomes a high surrogate standing alone.
static Str big_utf16(Arena *a, Str utf8, bool bom, bool broken) {
    u8 *out = ARENA_ARRAY(a, u8, utf8.len * 2 + 2);
    isize n = 0, i = 0;
    if (!out) return (Str){0};
    if (bom) {
        out[n++] = 0xFF;
        out[n++] = 0xFE;
    }
    while (i < utf8.len) {
        Utf8Decoded d = utf8_decode(utf8, i);
        u32 units[2] = {d.codepoint, 0};
        i32 count = 1, k;
        if (d.codepoint >= 0x10000) {
            units[0] = 0xD800 + ((d.codepoint - 0x10000) >> 10);
            units[1] = 0xDC00 + ((d.codepoint - 0x10000) & 0x3FF);
            count = 2;
        }
        for (k = 0; k < count; k++) {
            out[n++] = (u8)(units[k] & 0xFF);
            out[n++] = (u8)(units[k] >> 8);
        }
        i += d.len;
    }
    for (i = n - 200; broken && i > 0; i -= 2) {
        if (out[i] != '\n' || out[i + 1] != 0) continue;
        out[i] = 0x3D;
        out[i + 1] = 0xD8;
        break;
    }
    return (Str){out, n};
}

// Past a size a file is read in the background: before there is a loop the
// buffer waits with no text; then it fills a step at a time, with a mark in
// the status line, refusing edits and saves until the last step is in.
static void test_file_load_progress(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    Arena data;
    Str text;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(arena_init(&data, MB(64)) == CX_OK);
    text = big_text(&data, FILE_LOAD_BACKGROUND_BYTES + MB(1), 0);
    CHECK(text.len > 0 && test_write_file(&f.check, S(BIG), text));

    command(&f, "o " BIG);
    CHECK(f.ed.doc->load && f.ed.doc->partial && f.ed.doc->text.len == 0);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 8, "loading 0%"));

    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    while (f.ed.doc->load && f.ed.doc->text.len == 0) loop_turn(f.loop);
    CHECK(f.ed.doc->load && f.ed.doc->text.len > 0 && f.ed.doc->text.len < text.len);
    CHECK(f.wakes >= 1);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "line 0000000 caf"));
    CHECK(row_text(&g, 8, row) && strstr(row, "loading 4") && !strstr(row, "CRLF"));
    // It can be read, but not changed or written.
    press(&f, "j x");
    CHECK(sel_is(&f, "26-52"));
    press(&f, "d");
    CHECK(message_text(&f, "still being read") && !document_is_modified(f.ed.doc));
    command(&f, "w!");
    CHECK(message_text(&f, "still being read"));

    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(!f.ed.doc->load && !f.ed.doc->partial && f.ed.file_loads.running == 0);
    CHECK(test_rope_is(&f.scratch, f.ed.doc->text, text) && sel_is(&f, "26-52"));
    CHECK(f.ed.doc->encoding == ENCODING_UTF8 && !document_is_modified(f.ed.doc));
    CHECK(draw(&f, &g, &cursor) && row_text(&g, 8, row) && !strstr(row, "loading"));
    press(&f, "d");
    CHECK(document_is_modified(f.ed.doc) && f.ed.doc->text.len == text.len - 26);

    command(&f, "bc!");
    fixture_end(&f);
    test_remove_file(&data, S(BIG));
    arena_destroy(&data);
}

// Closing a buffer whose file is being read stops the reading, and what the
// worker was doing is let go when it comes back; so does ending the editor.
static void test_file_load_close(void) {
    static Fixture f; // too big for the stack
    Arena data;
    Str text;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(arena_init(&data, MB(64)) == CX_OK);
    text = big_text(&data, FILE_LOAD_BACKGROUND_BYTES + MB(1), 0);
    CHECK(text.len > 0 && test_write_file(&f.check, S(BIG), text));

    command(&f, "o " BIG);
    CHECK(f.ed.doc->load && f.ed.file_loads.running == 1);
    command(&f, "bc");
    CHECK(f.ed.buffer_count == 1 && f.ed.doc->path.len == 0);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.file_loads.running == 0 && f.wakes == 0);

    command(&f, "o " BIG);
    CHECK(f.ed.doc->load && f.ed.file_loads.running == 1);
    fixture_end(&f); // waits for the step, and finds nothing left behind
    test_remove_file(&data, S(BIG));
    arena_destroy(&data);
}

// The encoding of a file read in the background is the one document_load
// finds, and so is its text, even when that is only found out near the end:
// UTF-8 that turns out not to be (Windows-1252), UTF-16 with a byte order
// mark, and UTF-16 without one that turns out not to be, nor UTF-8 either.
static void test_file_load_encodings(void) {
    static Fixture f; // too big for the stack
    Arena data;
    isize size = FILE_LOAD_BACKGROUND_BYTES + MB(1), i;
    const struct {
        Encoding want;
        bool bom;
    } cases[] = {
        {ENCODING_WINDOWS_1252, false},
        {ENCODING_UTF16LE, true},
        {ENCODING_WINDOWS_1252, false},
    };

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(arena_init(&data, MB(256)) == CX_OK);
    for (i = 0; i < (isize)ARRAY_COUNT(cases); i++) {
        Document fore;
        Err err = {0};
        Str bytes = big_text(&data, i == 0 ? size : size * 2 / 3, i == 0 ? 0xE9 : 0), flat;
        if (i > 0) bytes = big_utf16(&data, bytes, i == 1, i == 2);
        CHECK(bytes.len >= size && test_write_file(&f.check, S(BIG), bytes));

        command(&f, "o " BIG);
        CHECK(f.ed.doc->load != NULL);
        CHECK(loop_run(f.loop) == CX_OK && !f.ed.doc->partial);
        CHECK(f.ed.doc->encoding == cases[i].want && f.ed.doc->bom == cases[i].bom);

        CHECK(document_init(&fore, &f.ed.ropes, MB(1), 0) == CX_OK);
        CHECK(document_load(&fore, &f.scratch, S(BIG), 0, &err) == CX_OK);
        CHECK(fore.encoding == cases[i].want && fore.bom == cases[i].bom);
        arena_reset(&f.check);
        CHECK(rope_to_str(&f.check, fore.text, &flat) == CX_OK &&
              test_rope_is(&f.scratch, f.ed.doc->text, flat));
        document_destroy(&fore);
        command(&f, "bc");
        arena_reset(&data);
    }
    fixture_end(&f);
    test_remove_file(&data, S(BIG));
    arena_destroy(&data);
}

// A file opened at a line that has not been read yet gets its cursor there
// when the line arrives; a cursor the person moved meanwhile stays.
static void test_file_load_goto(void) {
    static Fixture f; // too big for the stack
    Arena data;
    Str text;
    Err err = {0};
    isize pass;
    const isize line = 300000, start = (line - 1) * 26;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(arena_init(&data, MB(64)) == CX_OK);
    text = big_text(&data, FILE_LOAD_BACKGROUND_BYTES + MB(1), 0);
    CHECK(text.len > line * 26 && test_write_file(&f.check, S(BIG), text));

    for (pass = 0; pass < 2; pass++) {
        CHECK(editor_open_at(&f.ed, S(BIG), line, 1, &err) == CX_OK && f.ed.doc->load);
        while (f.ed.doc->load && f.ed.doc->text.len == 0) loop_turn(f.loop);
        CHECK(f.ed.doc->load && f.ed.doc->text.newlines < line);
        CHECK(selection_primary(&f.ed.doc->selection).anchor == 0);
        if (pass == 1) press(&f, "j x");
        CHECK(loop_run(f.loop) == CX_OK && !f.ed.doc->load);
        CHECK(selection_primary(&f.ed.doc->selection).anchor == (pass == 0 ? start : 26));
        command(&f, "bc");
    }

    // The same of a line asked for while the file is being read: the last
    // line is the file's, not that of what had arrived, and a line number
    // past what had arrived is gone to when it comes.
    for (pass = 0; pass < 3; pass++) {
        CHECK(editor_open(&f.ed, S(BIG), &err) == CX_OK && f.ed.doc->load);
        while (f.ed.doc->load && f.ed.doc->text.len == 0) loop_turn(f.loop);
        CHECK(f.ed.doc->load && f.ed.doc->text.newlines < line);
        press(&f, pass == 1 ? "3 0 0 0 0 0 g g" : "g e");
        if (pass == 2) press(&f, "g g");
        CHECK(loop_run(f.loop) == CX_OK && !f.ed.doc->load);
        CHECK(selection_primary(&f.ed.doc->selection).anchor ==
              (pass == 0 ? text.len - 26 : pass == 1 ? start : 0));
        command(&f, "bc");
    }
    fixture_end(&f);
    test_remove_file(&data, S(BIG));
    arena_destroy(&data);
}

// The line numbers of a file being read are as wide from its first step as
// once all of it is in, though the first step's lines alone would want a
// digit fewer: the text does not move as the rest comes.
static void test_file_load_gutter(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char first[512] = {0}, last[512] = {0};
    Arena data;
    StrBuf text;
    isize line = 1;
    bool ok = true;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 10);
    CHECK(arena_init(&data, MB(64)) == CX_OK);
    strbuf_init(&text, &data);
    // Lines of 50 bytes: about 84,000 in the first step, 189,000 in all.
    while (ok && text.len < FILE_LOAD_BACKGROUND_BYTES + (i64)MB(1)) {
        ok = strbuf_appendf(&text, "line %044d\n", (int)line++) == CX_OK;
    }
    CHECK(ok && test_write_file(&f.check, S(BIG), strbuf_str(&text)));
    command(&f, "o " BIG);
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    while (f.ed.doc->load && f.ed.doc->text.len == 0) loop_turn(f.loop);
    CHECK(f.ed.doc->load && rope_line_count(f.ed.doc->text) < 100000);
    CHECK(draw(&f, &g, &cursor) && row_text(&g, 0, first));
    CHECK(loop_run(f.loop) == CX_OK && !f.ed.doc->load);
    CHECK(rope_line_count(f.ed.doc->text) >= 100000);
    CHECK(draw(&f, &g, &cursor) && row_text(&g, 0, last));
    CHECK(strcmp(first, last) == 0 && strstr(last, "      1 line 000"));

    command(&f, "bc!");
    fixture_end(&f);
    test_remove_file(&data, S(BIG));
    arena_destroy(&data);
}

// Synchronous priming reads FILE_LOAD_PRIME_BYTES before a loop exists,
// fulfills a startup goto if its line already arrived, keeps seeking when it
// has not, and hands off seamlessly to file_load_resume (including fallback to
// Windows-1252 when a bad UTF-8 byte appears near the end).
static void test_file_load_prime(void) {
    static Fixture f; // too big for the stack
    Arena data;
    Str text;
    Err err = {0};

    // Startup goto within the primed head: satisfied immediately by prime.
    if (!fixture_start(&f)) return;
    CHECK(arena_init(&data, MB(64)) == CX_OK);
    text = big_text(&data, FILE_LOAD_BACKGROUND_BYTES + MB(1), 0);
    CHECK(text.len > 300000 * 26 && test_write_file(&f.check, S(BIG), text));

    CHECK(editor_open_at(&f.ed, S(BIG), 100, 1, &err) == CX_OK && f.ed.doc->load);
    CHECK(f.ed.doc->text.len == 0 && file_load_seeking(f.ed.doc->load));
    CHECK(file_load_prime(&f.ed, f.ed.doc, &err) == CX_OK);
    CHECK(f.ed.doc->load && f.ed.doc->partial);
    CHECK(f.ed.doc->text.len >= FILE_LOAD_PRIME_BYTES - UTF8_MAX_BYTES &&
          f.ed.doc->text.len <= FILE_LOAD_PRIME_BYTES + (isize)KB(64));
    CHECK(file_load_percent(f.ed.doc->load) > 0);
    CHECK(!file_load_seeking(f.ed.doc->load));
    CHECK(selection_primary(&f.ed.doc->selection).anchor == 99 * 26);
    CHECK(file_load_prime(&f.ed, f.ed.doc, &err) == CX_OK); // no-op once primed
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        test_remove_file(&data, S(BIG));
        arena_destroy(&data);
        return;
    }
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(!f.ed.doc->load && !f.ed.doc->partial && f.ed.file_loads.running == 0);
    CHECK(test_rope_is(&f.scratch, f.ed.doc->text, text));
    CHECK(selection_primary(&f.ed.doc->selection).anchor == 99 * 26);
    command(&f, "bc");
    fixture_end(&f);

    // Startup goto past the primed head (line 300,000): keeps seeking until
    // the background resume delivers that line.
    if (!fixture_start(&f)) {
        test_remove_file(&data, S(BIG));
        arena_destroy(&data);
        return;
    }
    CHECK(editor_open_at(&f.ed, S(BIG), 300000, 1, &err) == CX_OK && f.ed.doc->load);
    CHECK(file_load_prime(&f.ed, f.ed.doc, &err) == CX_OK);
    CHECK(f.ed.doc->load && f.ed.doc->text.len > 0 && f.ed.doc->text.newlines < 300000);
    CHECK(file_load_seeking(f.ed.doc->load));
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        test_remove_file(&data, S(BIG));
        arena_destroy(&data);
        return;
    }
    CHECK(loop_run(f.loop) == CX_OK && !f.ed.doc->load && !f.ed.doc->partial);
    CHECK(selection_primary(&f.ed.doc->selection).anchor == 299999 * 26);
    CHECK(test_rope_is(&f.scratch, f.ed.doc->text, text));
    command(&f, "bc");
    fixture_end(&f);

    // Primed as UTF-8, then a bad byte near the end forces Windows-1252.
    if (!fixture_start(&f)) {
        test_remove_file(&data, S(BIG));
        arena_destroy(&data);
        return;
    }
    arena_reset(&data);
    text = big_text(&data, FILE_LOAD_BACKGROUND_BYTES + MB(1), 0xE9);
    CHECK(text.len > 0 && test_write_file(&f.check, S(BIG), text));
    CHECK(editor_open(&f.ed, S(BIG), &err) == CX_OK && f.ed.doc->load);
    CHECK(file_load_prime(&f.ed, f.ed.doc, &err) == CX_OK);
    CHECK(f.ed.doc->load && f.ed.doc->text.len > 0);
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        test_remove_file(&data, S(BIG));
        arena_destroy(&data);
        return;
    }
    CHECK(loop_run(f.loop) == CX_OK && !f.ed.doc->load && !f.ed.doc->partial);
    CHECK(f.ed.doc->encoding == ENCODING_WINDOWS_1252 && !f.ed.doc->bom);
    {
        Document fore;
        Str flat;
        CHECK(document_init(&fore, &f.ed.ropes, MB(1), 0) == CX_OK);
        CHECK(document_load(&fore, &f.scratch, S(BIG), 0, &err) == CX_OK);
        arena_reset(&f.check);
        CHECK(rope_to_str(&f.check, fore.text, &flat) == CX_OK &&
              test_rope_is(&f.scratch, f.ed.doc->text, flat));
        document_destroy(&fore);
    }
    command(&f, "bc");
    fixture_end(&f);
    test_remove_file(&data, S(BIG));
    arena_destroy(&data);
}

void test_file_load(void) {
    test_file_load_goto();
    test_file_load_progress();
    test_file_load_gutter();
    test_file_load_close();
    test_file_load_encodings();
    test_file_load_prime();
}
