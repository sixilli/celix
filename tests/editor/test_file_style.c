// How a file is written: its byte order mark, the tidying a save does, and
// the .editorconfig files above it.
#include "core/str.h"
#include "platform/file.h"

#include "editor_fixture.h"

#define FILE_STYLE_FILE "celix_test_style.txt"
#define BOM "\xEF\xBB\xBF"

static bool file_holds(Fixture *f, const char *want) {
    return test_file_is(&f->check, S(FILE_STYLE_FILE), str_from_cstr(want));
}

static bool open_file(Fixture *f, const char *path) {
    Err err = {0};
    Status st = editor_open(&f->ed, str_from_cstr(path), &err);
    if (st != CX_OK) fprintf(stderr, "  cannot open %s: %s\n", path, err.msg);
    return st == CX_OK;
}

static void test_bom(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 8);
    test_remove_file(&f.check, S(FILE_STYLE_FILE));

    // The mark is taken out of the text on load and shown in the status line.
    CHECK(test_write_file(&f.check, S(FILE_STYLE_FILE), S(BOM "hello\n")));
    CHECK(open_file(&f, FILE_STYLE_FILE));
    CHECK(text_is(&f, "hello\n") && f.ed.doc->bom && !document_is_modified(f.ed.doc));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "BOM"));

    // And written back, first, by a save, along with the edit.
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    command(&f, "w");
    CHECK(file_holds(&f, BOM "Xhello\n"));

    // :bom off drops it, and counts as a change that wants saving.
    command(&f, "bom off");
    CHECK(!f.ed.doc->bom && document_is_modified(f.ed.doc) && message_text(&f, "off"));
    command(&f, "w");
    CHECK(file_holds(&f, "Xhello\n") && !document_is_modified(f.ed.doc));
    command(&f, "bom on");
    command(&f, "w");
    CHECK(file_holds(&f, BOM "Xhello\n"));
    command(&f, "bom maybe");
    CHECK(f.ed.message_is_error && f.ed.doc->bom);

    // A reload reads the mark again.
    CHECK(test_write_file(&f.check, S(FILE_STYLE_FILE), S("plain\n")));
    command(&f, "reload!");
    CHECK(text_is(&f, "plain\n") && !f.ed.doc->bom);
    CHECK(test_write_file(&f.check, S(FILE_STYLE_FILE), S(BOM "again\n")));
    command(&f, "reload!");
    CHECK(text_is(&f, "again\n") && f.ed.doc->bom);

    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    fixture_end(&f);
}

// Files in UTF-16 or Windows-1252 are read as text, shown as such, and
// written back in their encoding; :encoding reads one again in another.
static void test_encodings(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 8);
    test_remove_file(&f.check, S(FILE_STYLE_FILE));

    // UTF-16 with its mark: the text is UTF-8, the mark and encoding kept.
    CHECK(test_write_file(&f.check, S(FILE_STYLE_FILE), S("\xFF\xFE" "h\0\xE9\0\n\0")));
    CHECK(open_file(&f, FILE_STYLE_FILE));
    CHECK(text_is(&f, "h\xC3\xA9\n") && f.ed.doc->bom && f.ed.doc->encoding == ENCODING_UTF16LE);
    CHECK(!document_is_modified(f.ed.doc));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "utf-16le") && row_has(&g, 6, "BOM"));
    press(&f, "g g i");
    type(&f, "\xE2\x82\xAC");
    press(&f, "esc");
    command(&f, "w");
    CHECK(test_file_is(&f.check, S(FILE_STYLE_FILE), S("\xFF\xFE\xAC\x20h\0\xE9\0\n\0")));
    CHECK(message_text(&f, "Wrote 10 bytes"));

    // Invalid UTF-8 is Windows-1252, and a character it has no byte for fails
    // the save, naming the line; the buffer and the file stay as they were.
    CHECK(test_write_file(&f.check, S(FILE_STYLE_FILE), S("one\ncaf\xE9s\x80\n")));
    command(&f, "reload!");
    CHECK(text_is(&f, "one\ncaf\xC3\xA9s\xE2\x82\xAC\n") && !f.ed.doc->bom &&
          f.ed.doc->encoding == ENCODING_WINDOWS_1252);
    press(&f, "g g j i");
    type(&f, "\xE6\x97\xA5");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(f.ed.message_is_error && message_text(&f, "line 2"));
    CHECK(text_is(&f, "one\n\xE6\x97\xA5" "caf\xC3\xA9s\xE2\x82\xAC\n") &&
          document_is_modified(f.ed.doc) && file_holds(&f, "one\ncaf\xE9s\x80\n"));
    press(&f, "u");
    command(&f, "bom on");
    CHECK(f.ed.message_is_error && !f.ed.doc->bom);

    // :encoding reads an unmodified file again in the encoding named, and keeps
    // to it on a reload, unless the file is not in it; a modified one keeps its
    // text for the next save.
    command(&f, "encoding utf-8");
    CHECK(text_is(&f, "one\ncaf\xE9s\x80\n") && !document_is_modified(f.ed.doc));
    command(&f, "reload!");
    CHECK(f.ed.doc->encoding == ENCODING_UTF8 && text_is(&f, "one\ncaf\xE9s\x80\n"));
    command(&f, "encoding utf-16be");
    CHECK(f.ed.message_is_error && f.ed.doc->encoding == ENCODING_UTF8);
    command(&f, "encoding windows-1252");
    press(&f, "g g d");
    command(&f, "encoding utf-16be");
    CHECK(text_is(&f, "ne\ncaf\xC3\xA9s\xE2\x82\xAC\n") && f.ed.doc->bom &&
          message_text(&f, "utf-16be"));
    command(&f, "w");
    CHECK(test_file_is(&f.check, S(FILE_STYLE_FILE),
                       S("\xFE\xFF\0n\0e\0\n\0c\0a\0f\0\xE9\0s\x20\xAC\0\n")));
    command(&f, "encoding klingon");
    CHECK(f.ed.message_is_error);

    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    fixture_end(&f);
}

static void test_save_tidy(void) {
    static Fixture f;
    if (!start_with(&f, "a  \nb \t")) return;
    test_remove_file(&f.check, S(FILE_STYLE_FILE));

    // Both off by default: the text is written as it is.
    command(&f, "w " FILE_STYLE_FILE);
    CHECK(file_holds(&f, "a  \nb \t") && text_is(&f, "a  \nb \t"));

    // The final newline alone.
    command(&f, "set insert-final-newline true");
    command(&f, "w");
    CHECK(file_holds(&f, "a  \nb \t\n") && text_is(&f, "a  \nb \t\n"));

    // Trimming too, once, as one undo step, with the cursor carried through.
    command(&f, "set trim-trailing-whitespace true");
    cursor_at(&f, 4);
    command(&f, "w");
    CHECK(file_holds(&f, "a\nb\n") && text_is(&f, "a\nb\n") && sel_is(&f, "2-3"));
    press(&f, "u");
    CHECK(text_is(&f, "a  \nb \t\n"));
    command(&f, "w!");
    CHECK(file_holds(&f, "a\nb\n"));
    press(&f, "u");
    CHECK(text_is(&f, "a  \nb \t\n"));

    // A read-only document is not touched.
    f.ed.doc->read_only = true;
    command(&f, "w");
    CHECK(text_is(&f, "a  \nb \t\n") && file_holds(&f, "a  \nb \t\n"));
    f.ed.doc->read_only = false;

    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    fixture_end(&f);
}

// A save refused because the file changed on disk has not touched the text,
// whether it was asked for with :w or :wa.
static void test_save_refused_does_not_tidy(void) {
    static Fixture f;
    isize steps;
    if (!start_with(&f, "a  \nb")) return;
    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    command(&f, "w " FILE_STYLE_FILE);
    command(&f, "set insert-final-newline true");
    command(&f, "set trim-trailing-whitespace true");
    press(&f, "g g i");
    type(&f, "x");
    press(&f, "esc");
    steps = f.ed.doc->history.len;
    CHECK(test_write_file(&f.check, S(FILE_STYLE_FILE), S("other\n")));

    command(&f, "w");
    CHECK(asking(&f, "changed on disk"));
    press(&f, "n");
    CHECK(text_is(&f, "xa  \nb") && f.ed.doc->history.len == steps && file_holds(&f, "other\n"));
    command(&f, "wa");
    CHECK(f.ed.message_is_error && message_text(&f, "changed on disk"));
    CHECK(text_is(&f, "xa  \nb") && f.ed.doc->history.len == steps && file_holds(&f, "other\n"));

    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    fixture_end(&f);
}

static void test_save_tidy_line_ending(void) {
    static Fixture f;
    if (!start_with(&f, "a \r\nb")) return;
    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    command(&f, "set insert-final-newline true");
    command(&f, "set trim-trailing-whitespace true");
    command(&f, "w " FILE_STYLE_FILE);
    CHECK(file_holds(&f, "a\r\nb\r\n") && text_is(&f, "a\r\nb\r\n"));
    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    fixture_end(&f);
}

static void test_save_tidy_settings_and_languages(void) {
    static Fixture f;
    Language *c;
    LanguageInfo info = {.name = S_INIT("tidy"), .file_types = S_INIT("tidy"),
                         .insert_final_newline = LANGUAGE_SWITCH_ON,
                         .trim_trailing_whitespace = LANGUAGE_SWITCH_OFF};
    if (!start_with(&f, "a \nb")) return;
    test_remove_file(&f.check, S(FILE_STYLE_FILE));

    // The settings come from the configuration file's [editor] table.
    CHECK(load_config(&f, "[editor]\ninsert-final-newline = true\ntrim-trailing-whitespace = true\n"
                          "editorconfig = false\n"));
    CHECK(f.ed.insert_final_newline && f.ed.trim_trailing_whitespace && !f.ed.editorconfig);
    command(&f, "w " FILE_STYLE_FILE);
    CHECK(file_holds(&f, "a\nb\n"));

    // A language that says otherwise has the say, whatever the settings.
    CHECK(languages_add(&f.ed.languages, &info) == CX_OK);
    c = languages_by_name(&f.ed.languages, S("tidy"));
    CHECK(c != NULL);
    f.ed.doc->language_chosen = c;
    command(&f, "set insert-final-newline false");
    press(&f, "u");
    CHECK(text_is(&f, "a \nb"));
    command(&f, "w");
    CHECK(file_holds(&f, "a \nb\n"));

    test_remove_file(&f.check, S(FILE_STYLE_FILE));
    fixture_end(&f);
}

static const char *const STYLE_TREE[] = {
    "celix_test_ec/",
    "celix_test_ec/.editorconfig=root = true\n[*]\nindent_style = space\nindent_size = 3\n"
    "end_of_line = crlf\ncharset = utf-8-bom\ninsert_final_newline = true\n"
    "trim_trailing_whitespace = true\n[*.tabs]\nindent_style = tab\ntab_width = 6\n"
    "[sub/*.deep]\nindent_size = 5\n[*.off]\ninsert_final_newline = false\n"
    "trim_trailing_whitespace = unset\n",
    "celix_test_ec/sub/",
    "celix_test_ec/sub/.editorconfig=[*.deep]\nindent_size = 2\ntab_width = 4\n",
    "celix_test_ec/plain.txt=one\ntwo",
    "celix_test_ec/outer/",
    "celix_test_ec/outer/.editorconfig=[*]\nindent_size = 7\n",
    "celix_test_ec/outer/inner/",
    "celix_test_ec/outer/inner/.editorconfig=root = true\n[*]\ntab_width = 3\n",
    "celix_test_ec/bad/",
    "celix_test_ec/bad/.editorconfig=[*]\nindent_size = wide\ntab_width = 2\n",
};

static void test_editorconfig_files(void) {
    static Fixture f;
    if (!fixture_start(&f)) return;
    f.ed.editorconfig = true;
    test_remove_tree(&f.check, STYLE_TREE, ARRAY_COUNT(STYLE_TREE));
    CHECK(test_make_tree(&f.check, STYLE_TREE, ARRAY_COUNT(STYLE_TREE)));

    // A new file takes the line ending, the mark and the indentation; its
    // directory's file adds to the root's, and the nearer wins.
    CHECK(open_file(&f, "celix_test_ec/new.txt"));
    CHECK(editor_indent(&f.ed) == 3 && editor_tab_width(&f.ed) == 3 && f.ed.doc->bom);
    CHECK(f.ed.doc->line_ending == TEXT_LINE_ENDING_CRLF);
    CHECK(open_file(&f, "celix_test_ec/sub/x.deep"));
    CHECK(editor_indent(&f.ed) == 2 && editor_tab_width(&f.ed) == 4);
    CHECK(open_file(&f, "celix_test_ec/a.tabs"));
    CHECK(editor_indent(&f.ed) == 0 && editor_tab_width(&f.ed) == 6 &&
          editor_indent_width(&f.ed) == 6);

    // A section can take a property back, and leave one to the settings.
    CHECK(open_file(&f, "celix_test_ec/z.off"));
    CHECK(f.ed.doc->style_final_newline == LANGUAGE_SWITCH_OFF &&
          f.ed.doc->style_trim_whitespace == LANGUAGE_SWITCH_UNSET);

    // An existing file keeps the line break it has; the other properties apply.
    CHECK(open_file(&f, "celix_test_ec/plain.txt"));
    CHECK(f.ed.doc->line_ending == TEXT_LINE_ENDING_LF && text_is(&f, "one\ntwo"));
    CHECK(editor_indent(&f.ed) == 3);

    // Saved with the final newline, the trimming and the mark the files ask for.
    press(&f, "g g i");
    type(&f, "x  \n");
    press(&f, "esc");
    command(&f, "w");
    CHECK(test_file_is(&f.check, S("celix_test_ec/plain.txt"), S(BOM "x\none\ntwo\n")));

    // Nothing above a file that says root = true is read.
    CHECK(open_file(&f, "celix_test_ec/outer/inner/f.txt"));
    CHECK(editor_tab_width(&f.ed) == 3 && editor_indent(&f.ed) == 0 && !f.ed.doc->bom);
    CHECK(open_file(&f, "celix_test_ec/outer/g.txt"));
    CHECK(editor_indent(&f.ed) == 7 && f.ed.doc->bom);

    // A file that is not understood is said, and the rest of it is used.
    CHECK(open_file(&f, "celix_test_ec/bad/h.txt"));
    CHECK(message_text(&f, "not understood") && editor_tab_width(&f.ed) == 2);

    // With the setting off, nothing is read.
    command(&f, "set editorconfig false");
    CHECK(open_file(&f, "celix_test_ec/new2.txt"));
    CHECK(editor_indent(&f.ed) != 3 && !f.ed.doc->bom && f.ed.doc->style_tab_width == 0);

    CHECK(test_remove_tree(&f.check, STYLE_TREE, ARRAY_COUNT(STYLE_TREE)));
    fixture_end(&f);
}

void test_file_style(void) {
    test_bom();
    test_encodings();
    test_save_tidy();
    test_save_refused_does_not_tidy();
    test_save_tidy_line_ending();
    test_save_tidy_settings_and_languages();
    test_editorconfig_files();
}
