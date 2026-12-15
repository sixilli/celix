#include "editor/recovery.h"

#include "core/path.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

// The file `name` in `dir`, in `a`.
static Str in_dir(Arena *a, Str dir, const char *name) {
    Str path = {0};
    CHECK(path_join(a, dir, str_from_cstr(name), &path) == CX_OK);
    return path;
}

void test_recovery(void) {
    Str dir = S("celix_recovery_test");
    Str kept, edited, third, recovery, scratch_name;
    static Fixture f; // too big for the stack
    Err err = {0};
    isize written = 0;
    char name[64];

    if (!fixture_start(&f)) return;
    CHECK(test_remove_all(&f.check, dir));
    CHECK(dir_create_all(&f.check, dir) == CX_OK);
    f.ed.log_path = in_dir(&f.perm, dir, "editor.log");
    kept = in_dir(&f.check, dir, "kept.txt");
    edited = in_dir(&f.check, dir, "edited.txt");
    third = in_dir(&f.check, dir, "third.txt");
    CHECK(test_write_file(&f.check, kept, S("kept\n")));
    CHECK(test_write_file(&f.check, edited, S("old\n")));

    // Every buffer with unsaved changes, and only those: a file's beside
    // it, leaving the file as it was; one with no file in the directory
    // given, named by the process and the buffer.
    type(&f, "iscratch text");
    press(&f, "esc");
    CHECK(editor_open(&f.ed, kept, &err) == CX_OK);
    CHECK(editor_open(&f.ed, edited, &err) == CX_OK);
    type(&f, "inew ");
    press(&f, "esc");
    CHECK(recovery_write_all(&f.ed, dir, &written) == CX_OK && written == 2);
    CHECK(test_file_is(&f.check, edited, S("old\n")));
    CHECK(recovery_path(&f.check, edited, &recovery) == CX_OK);
    CHECK(test_file_is(&f.check, recovery, S("new old\n")));
    CHECK(recovery_path(&f.check, kept, &recovery) == CX_OK);
    CHECK(!file_exists(&f.check, recovery));
    snprintf(name, sizeof name, "scratch-%lld-%d" RECOVERY_SUFFIX, (long long)os_process_id(),
             (int)f.ed.buffers[0]->id);
    scratch_name = in_dir(&f.check, dir, name);
    CHECK(test_file_is(&f.check, scratch_name, S("scratch text")));

    // Opening a file that has one says so.
    CHECK(test_write_file(&f.check, third, S("third\n")));
    CHECK(recovery_path(&f.check, third, &recovery) == CX_OK);
    CHECK(test_write_file(&f.check, recovery, S("third, changed\n")));
    CHECK(editor_open(&f.ed, third, &err) == CX_OK);
    CHECK(message_text(&f, "Unsaved changes from an earlier session are in"));

    fixture_end(&f);
    {
        Arena a;
        CHECK(arena_init(&a, MB(1)) == CX_OK);
        CHECK(test_remove_all(&a, dir));
        arena_destroy(&a);
    }
}
