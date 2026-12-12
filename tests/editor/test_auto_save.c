// Auto-save: the buffers with changes written when the terminal loses focus
// or after they have been left alone, through the save path of `:write`.
#include "editor/auto_save.h"

#include "platform/file.h"

#include "editor_fixture.h"

#define SAVED "celix_auto_save.txt"

static void stop_loop(void *user) {
    loop_stop(user);
}

static void test_auto_save_focus_lost(void) {
    static Fixture f;
    Str text;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(SAVED));
    CHECK(test_write_file(&f.check, S(SAVED), S("one\n")));
    command(&f, "o " SAVED);
    press(&f, "i X esc");

    // Off by default.
    CHECK(!auto_save_focus_lost(&f.ed));
    CHECK(test_read_file(&f.check, S(SAVED), &text) && str_eq(text, S("one\n")));

    f.ed.auto_save_focus_lost = true;
    CHECK(auto_save_focus_lost(&f.ed));
    CHECK(test_read_file(&f.check, S(SAVED), &text) && str_eq(text, S("Xone\n")));
    CHECK(!document_is_modified(f.ed.doc));

    // A file another program changed is not written over, and the refusal is
    // said once.
    press(&f, "i Y esc");
    CHECK(test_write_file(&f.check, S(SAVED), S("another program\n")));
    f.ed.message[0] = 0;
    CHECK(auto_save_focus_lost(&f.ed));
    CHECK(f.ed.message_is_error && message_text(&f, "Auto-save: ") &&
          message_text(&f, "changed on disk"));
    f.ed.message[0] = 0;
    CHECK(auto_save_focus_lost(&f.ed) && f.ed.message[0] == 0);
    CHECK(test_read_file(&f.check, S(SAVED), &text) && str_eq(text, S("another program\n")));
    CHECK(document_is_modified(f.ed.doc));

    test_remove_file(&f.check, S(SAVED));
    fixture_end(&f);
}

static void test_auto_save_idle(void) {
    static Fixture f;
    LoopTimer *stop = NULL;
    Str text;
    Err err = {0};
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(SAVED));
    CHECK(test_write_file(&f.check, S(SAVED), S("one\n")));
    command(&f, "o " SAVED);
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    f.ed.auto_save_delay_ms = 60;
    auto_save_update(&f.ed);
    CHECK(f.ed.auto_save_timer != NULL);
    press(&f, "i X esc");
    CHECK(loop_timer_start(f.loop, 600, 0, stop_loop, f.loop, &stop, &err) == CX_OK);
    CHECK(loop_run(f.loop) == CX_OK);
    loop_timer_cancel(stop);
    CHECK(test_read_file(&f.check, S(SAVED), &text) && str_eq(text, S("Xone\n")));

    f.ed.auto_save_delay_ms = 0;
    auto_save_update(&f.ed);
    CHECK(f.ed.auto_save_timer == NULL);
    test_remove_file(&f.check, S(SAVED));
    fixture_end(&f);
}

void test_auto_save(void) {
    test_auto_save_focus_lost();
    test_auto_save_idle();
}
