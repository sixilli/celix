// Recent files: noted when a file is opened, kept in the state directory
// between sessions, chosen from a picker.
#include "editor/recent_files.h"

#include "core/path.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define STATE_DIR "celix_recent_test"
#define FIRST STATE_DIR "/first.txt"
#define SECOND STATE_DIR "/second.txt"

// Puts the state directory in the build directory, and returns the full
// path of the state file in `out`.
static bool prepare(Fixture *f, Str *out) {
    Str dir;
    CHECK(test_remove_all(&f->check, S(STATE_DIR)));
    CHECK(dir_create_all(&f->check, S(STATE_DIR)) == CX_OK);
    CHECK(test_write_file(&f->check, S(FIRST), S("first\n")));
    CHECK(test_write_file(&f->check, S(SECOND), S("second\n")));
    CHECK(os_full_path(&f->check, S("."), &f->ed.cwd) == CX_OK);
    CHECK(os_full_path(&f->check, S(STATE_DIR), &dir) == CX_OK);
    f->ed.recent.dir = dir;
    return path_join(&f->check, dir, S("recent-files"), out) == CX_OK;
}

void test_recent_files(void) {
    static Fixture f; // too big for the stack
    Str state, text;
    Err err = {0};

    if (!fixture_start(&f)) return;
    if (!prepare(&f, &state)) {
        fixture_end(&f);
        return;
    }

    // Opening notes the file without touching the disk; the state file is
    // written once, when the list is saved, newest first.
    CHECK(test_write_file(&f.check, state, S("/old/entry.txt\nnot a path\n")));
    command(&f, "o " FIRST);
    command(&f, "o " SECOND);
    command(&f, "o " FIRST);
    CHECK(f.ed.recent.count == 2 && !f.ed.recent.loaded);
    CHECK(recent_files_save(&f.ed, &err) == CX_OK);
    CHECK(test_read_file(&f.check, state, &text));
    CHECK(str_find(text, S("first.txt\n")) >= 0 && str_find(text, S("/old/entry.txt\n")) > 0 &&
          str_find(text, S("not a path")) < 0 &&
          str_find(text, S("first.txt\n")) < str_find(text, S("second.txt\n")) &&
          str_find(text, S("second.txt\n")) < str_find(text, S("/old/entry.txt\n")));

    // The picker lists what exists, newest first.
    press(&f, "space f r");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2 &&
          str_ends_with(f.ed.picker.items[0].text, S("first.txt")) &&
          str_ends_with(f.ed.picker.items[1].text, S("second.txt")));
    press(&f, "down enter");
    CHECK(str_ends_with(f.ed.doc->path, S("second.txt")));

    // A missing state file is no error: the list is written as it is.
    f.ed.recent.loaded = false;
    test_remove_file(&f.check, state);
    f.ed.recent.dirty = true;
    CHECK(recent_files_save(&f.ed, &err) == CX_OK);
    CHECK(test_read_file(&f.check, state, &text) && str_find(text, S("first.txt\n")) >= 0);

    f.ed.recent.dir = (Str){0};
    CHECK(test_remove_all(&f.check, S(STATE_DIR)));
    fixture_end(&f);
}
