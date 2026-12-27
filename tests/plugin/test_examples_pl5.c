// Tests for the PL5 proof plugins in examples/: conform-lint, flash, session.
#include "plugin/api_internal.h"

#include "core/decoration.h"
#include "core/path.h"
#include "core/strbuf.h"
#include "editor/cursor.h"
#include "platform/os.h"

#include "plugin_fixture.h"

#define ROOT "examples_pl5_test"

static Str lasting(Fixture *f, const char *text) {
    Str copy = {0};
    CHECK(str_copy(&f->perm, str_from_cstr(text), &copy) == CX_OK);
    return copy;
}

static bool start_code(Fixture *f, Plugins *p, const char *dir, const char *file, Str code) {
    char dirs[3][128], path[256];
    const char *tree[3] = {dirs[0], dirs[1], dirs[2]};
    PluginsPaths paths;
    Err err = {0};
    bool ok;

    snprintf(dirs[0], sizeof dirs[0], ROOT "/");
    snprintf(dirs[1], sizeof dirs[1], ROOT "/%s/", dir);
    snprintf(dirs[2], sizeof dirs[2], ROOT "/%s/plugins/", dir);
    snprintf(path, sizeof path, ROOT "/%s/plugins/%s", dir, file);
    ok = code.len > 0 && test_make_tree(&f->check, tree, 3) &&
         test_write_file(&f->check, str_from_cstr(path), code);
    snprintf(path, sizeof path, ROOT "/%s/plugins", dir);
    paths.plugins = lasting(f, path);
    snprintf(path, sizeof path, ROOT "/%s/installed", dir);
    paths.installed = lasting(f, path);
    snprintf(path, sizeof path, ROOT "/%s/plugins.log", dir);
    paths.log = lasting(f, path);
    ok = ok && plugins_start(p, &f->ed, &f->perm, &paths, &err) == CX_OK && p->problems == 0;
    if (p->problems > 0) fprintf(stderr, "  a problem: %s\n", p->first_problem);
    CHECK(ok);
    return ok;
}

static void test_example_conform_lint(void) {
    static Fixture f;
    static Plugins plugins;
    Str code = {0};
    StrBuf wrapped;

    if (!start_with(&f, "hello\nworld\n")) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    CHECK(test_read_file(&f.perm, S(EXAMPLES_DIR "/conform-lint.lua"), &code));
    if (code.len == 0) {
        fixture_end(&f);
        return;
    }
    strbuf_init(&wrapped, &f.perm);
    CHECK(strbuf_appendf(&wrapped,
                         "local e = (function()\n%.*s\nend)()\n"
                         "e.opts = {\n"
                         "    formatter = { [=[%s]=], 'upper' },\n"
                         "    linter = { [=[%s]=], 'both', '2:3:warning:unused var\\n' },\n"
                         "}\n"
                         "return e\n",
                         (int)code.len, (const char *)code.ptr, TEST_CHILD_PATH, TEST_CHILD_PATH) ==
          CX_OK);
    if (start_code(&f, &plugins, "conform", "conform_lint.lua", strbuf_str(&wrapped))) {
        command(&f, "conform_format");
        CHECK(loop_run(f.loop) == CX_OK);
        CHECK(text_is(&f, "HELLO\nWORLD\n"));

        command(&f, "conform_lint");
        CHECK(loop_run(f.loop) == CX_OK);
        CHECK(f.ed.doc->diagnostics.count == 1);
        if (f.ed.doc->diagnostics.count == 1) {
            const Diagnostic *d = &f.ed.doc->diagnostics.items[0];
            CHECK(d->severity == DIAGNOSTIC_WARNING);
            CHECK(str_find(d->message, S("unused var")) >= 0);
        }
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_example_flash(void) {
    static Fixture f;
    static Plugins plugins;
    Str code = {0};
    DecorationList overlays = {0};

    if (!start_with(&f, "one foo two foo\n")) return;
    editor_resize(&f.ed, 80, 10);
    CHECK(test_read_file(&f.perm, S(EXAMPLES_DIR "/flash.lua"), &code));
    if (start_code(&f, &plugins, "flash", "flash.lua", code)) {
        command(&f, "flash foo");
        CHECK(f.ed.mode == MODE_PROMPT);
        CHECK(screen_has(&f, "one aoo two soo", true));
        CHECK(decoration_collect(&f.ed.doc->decorations, &f.check, DECORATION_OVERLAY, 0,
                                 f.ed.doc->text.len, &overlays) == CX_OK &&
              overlays.count == 2);

        type(&f, "s");
        press(&f, "enter");
        CHECK(f.ed.mode == MODE_NORMAL);
        CHECK(decoration_collect(&f.ed.doc->decorations, &f.check, DECORATION_OVERLAY, 0,
                                 f.ed.doc->text.len, &overlays) == CX_OK &&
              overlays.count == 0);
        CHECK(screen_has(&f, "one foo two foo", true));
        CHECK(cursor_pos(f.ed.doc->text, selection_primary(&f.ed.doc->selection)) == 12);

        // Cancelling the prompt clears overlay labels without moving the cursor.
        command(&f, "flash foo");
        CHECK(f.ed.mode == MODE_PROMPT && screen_has(&f, "one aoo two soo", true));
        press(&f, "esc");
        CHECK(plugins_tick(&plugins));
        CHECK(decoration_collect(&f.ed.doc->decorations, &f.check, DECORATION_OVERLAY, 0,
                                 f.ed.doc->text.len, &overlays) == CX_OK &&
              overlays.count == 0);
        CHECK(cursor_pos(f.ed.doc->text, selection_primary(&f.ed.doc->selection)) == 12);
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_example_session(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/sess/",
        ROOT "/sess/a.txt=alpha one\nalpha two\nalpha three\n",
        ROOT "/sess/b.txt=beta one\nbeta two\nbeta three\n",
    };
    static Fixture f1;
    static Fixture f2;
    static Plugins p1;
    static Plugins p2;
    Str cwd = {0}, file_a = {0}, file_b = {0}, sess_file = {0}, code = {0}, json = {0};
    StrBuf wrapped1, wrapped2;
    Err err = {0};

    if (!fixture_start(&f1)) return;
    CHECK(test_make_tree(&f1.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(os_cwd(&f1.check, &cwd) == CX_OK);
    CHECK(path_join(&f1.perm, cwd, S(ROOT "/sess/a.txt"), &file_a) == CX_OK);
    CHECK(path_join(&f1.perm, cwd, S(ROOT "/sess/b.txt"), &file_b) == CX_OK);
    CHECK(path_join(&f1.perm, cwd, S(ROOT "/sess/session.json"), &sess_file) == CX_OK);
    CHECK(test_read_file(&f1.perm, S(EXAMPLES_DIR "/session.lua"), &code));
    if (code.len == 0) {
        fixture_end(&f1);
        return;
    }

    CHECK(editor_open(&f1.ed, file_a, &err) == CX_OK);
    press(&f1, "j");
    CHECK(editor_open(&f1.ed, file_b, &err) == CX_OK);
    press(&f1, "2 j");

    strbuf_init(&wrapped1, &f1.perm);
    CHECK(strbuf_appendf(&wrapped1,
                         "local e = (function()\n%.*s\nend)()\n"
                         "e.opts = { file = [=[%.*s]=] }\n"
                         "return e\n",
                         (int)code.len, (const char *)code.ptr, (int)sess_file.len,
                         (const char *)sess_file.ptr) == CX_OK);
    if (start_code(&f1, &p1, "sess1", "session.lua", strbuf_str(&wrapped1))) {
        plugins_before_quit(&p1);
        CHECK(test_read_file(&f1.check, sess_file, &json));
        CHECK(str_find(json, S("a.txt")) >= 0 && str_find(json, S("b.txt")) >= 0);
    }
    plugins_destroy(&p1);

    if (fixture_start(&f2)) {
        strbuf_init(&wrapped2, &f2.perm);
        CHECK(strbuf_appendf(&wrapped2,
                             "local e = (function()\n%.*s\nend)()\n"
                             "e.opts = { file = [=[%.*s]=] }\n"
                             "return e\n",
                             (int)code.len, (const char *)code.ptr, (int)sess_file.len,
                             (const char *)sess_file.ptr) == CX_OK);
        if (start_code(&f2, &p2, "sess2", "session.lua", strbuf_str(&wrapped2))) {
            Buffer *buf_a;
            command(&f2, "session_restore");
            CHECK(f2.ed.buffer_count == 2);
            CHECK(text_is(&f2, "beta one\nbeta two\nbeta three\n"));
            CHECK(f2.ed.doc->selection.items[f2.ed.doc->selection.primary].head == 19);
            buf_a = editor_buffer_for_path(&f2.ed, file_a);
            CHECK(buf_a != NULL);
            if (buf_a) {
                CHECK(buf_a->doc.selection.items[buf_a->doc.selection.primary].head == 11);
            }
        }
        plugins_destroy(&p2);
        fixture_end(&f2);
    }
    fixture_end(&f1);
}

void test_examples_pl5(void) {
    Arena scratch;
    CHECK(arena_init(&scratch, MB(1)) == CX_OK);
    CHECK(test_remove_all(&scratch, S(ROOT)));
    test_example_conform_lint();
    test_example_flash();
    test_example_session();
    CHECK(test_remove_all(&scratch, S(ROOT)));
    arena_destroy(&scratch);
}
