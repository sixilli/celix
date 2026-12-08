#include "platform/file.h"

#include "test.h"

// Test files are made in the current directory (the build directory, when
// run by ctest) and removed again.
#define TEST_FILE "celix_test_file.tmp"
#define TEST_FILE_2 "celix_test_file_2.tmp"
// A name outside ASCII: paths are UTF-8 on every platform.
#define TEST_FILE_UNICODE "celix_test_\xC3\xA9\xE6\x97\xA5.tmp"

void test_file(void) {
    Arena a;
    File f = {0};
    Err err = {0};
    Str content;
    u8 byte;
    isize n = -1;

    CHECK(arena_init(&a, MB(64)) == CX_OK);

    // Start clean, whatever an earlier run left behind.
    test_remove_file(&a, S(TEST_FILE));
    test_remove_file(&a, S(TEST_FILE_2));
    test_remove_file(&a, S(TEST_FILE_UNICODE));

    // A file that is not there.
    CHECK(!file_exists(&a, S(TEST_FILE)));
    CHECK(file_open(&a, S(TEST_FILE), FILE_READ, &f, &err) == CX_ERR_NOT_FOUND);
    CHECK(!f.open && err.code == CX_ERR_NOT_FOUND && strstr(err.msg, TEST_FILE) != NULL);
    CHECK(file_remove(&a, S(TEST_FILE)) == CX_ERR_NOT_FOUND);
    CHECK(file_open(&a, S(""), FILE_READ, &f, &err) != CX_OK);
    CHECK(file_open(&a, S("no_such_directory_celix/x.txt"), FILE_CREATE, &f, &err) == CX_ERR_NOT_FOUND);

    // Write, read back, overwrite.
    CHECK(test_write_file(&a, S(TEST_FILE), S("first\nsecond\n")));
    CHECK(file_exists(&a, S(TEST_FILE)));
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && str_eq(content, S("first\nsecond\n")));
    CHECK(test_write_file(&a, S(TEST_FILE), S("x")));
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && str_eq(content, S("x")));
    CHECK(test_write_file(&a, S(TEST_FILE), S("")));
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && content.len == 0);

    // Bytes are written as given: no newline translation.
    CHECK(test_write_file(&a, S(TEST_FILE), S("a\r\nb\n\0c")));
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && str_eq(content, S("a\r\nb\n\0c")));

    // Creating a new file leaves one that is already there as it was.
    CHECK(file_open(&a, S(TEST_FILE), FILE_CREATE_NEW, &f, &err) == CX_ERR_EXISTS && !f.open);
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && str_eq(content, S("a\r\nb\n\0c")));
    CHECK(file_open(&a, S(TEST_FILE_2), FILE_CREATE_NEW, &f, &err) == CX_OK);
    CHECK(file_write(&f, S("new")) == CX_OK);
    file_close(&f);
    CHECK(test_read_file(&a, S(TEST_FILE_2), &content) && str_eq(content, S("new")));
    CHECK(file_remove(&a, S(TEST_FILE_2)) == CX_OK);

    // What says whether a file has changed.
    {
        FileStat stat = {1, 1, true};
        CHECK(file_stat(&a, S(TEST_FILE), &stat) == CX_OK && stat.size == 7 && stat.mtime_ns > 0);
        CHECK(stat.writable);
        CHECK(file_stat(&a, S(TEST_FILE_2), &stat) == CX_ERR_NOT_FOUND);
        CHECK(stat.size == 0 && stat.mtime_ns == 0 && !stat.writable);
    }

    // A file that may not be written says so; it cannot be opened for
    // writing, but another file can still be put in its place.
    {
        FileStat stat;
        CHECK(test_set_writable(&a, S(TEST_FILE), false));
        CHECK(file_stat(&a, S(TEST_FILE), &stat) == CX_OK);
        if (stat.writable) {
            fprintf(stderr, "  (this user or file system may write a read-only file: "
                            "refusing to is not tested)\n");
        } else {
            CHECK(file_open(&a, S(TEST_FILE), FILE_CREATE, &f, &err) == CX_ERR_ACCESS && !f.open);
        }
        CHECK(test_write_file(&a, S(TEST_FILE_2), S("new")));
        CHECK(file_replace(&a, S(TEST_FILE_2), S(TEST_FILE), &err) == CX_OK);
        CHECK(test_file_is(&a, S(TEST_FILE), S("new")));
        CHECK(test_set_writable(&a, S(TEST_FILE), true));
        CHECK(file_stat(&a, S(TEST_FILE), &stat) == CX_OK && stat.writable);
    }

    // Reading at the end gives nothing, repeatedly.
    CHECK(file_open(&a, S(TEST_FILE), FILE_READ, &f, &err) == CX_OK);
    while (file_read(&f, &byte, 1, &n) == CX_OK && n == 1) {}
    CHECK(n == 0);
    CHECK(file_read(&f, &byte, 1, &n) == CX_OK && n == 0);
    file_close(&f);
    CHECK(!f.open);
    file_close(&f); // closing twice is harmless

    // Replace: the target takes on the source's content and the source goes.
    CHECK(test_write_file(&a, S(TEST_FILE), S("old")));
    CHECK(test_write_file(&a, S(TEST_FILE_2), S("new")));
    CHECK(file_replace(&a, S(TEST_FILE_2), S(TEST_FILE), &err) == CX_OK);
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && str_eq(content, S("new")));
    CHECK(!file_exists(&a, S(TEST_FILE_2)));
    // And creates the target if there was none.
    CHECK(file_replace(&a, S(TEST_FILE), S(TEST_FILE_2), &err) == CX_OK);
    CHECK(file_exists(&a, S(TEST_FILE_2)) && !file_exists(&a, S(TEST_FILE)));
    CHECK(file_replace(&a, S(TEST_FILE), S(TEST_FILE_2), &err) == CX_ERR_NOT_FOUND);

    // Two names for one file. (TEST_FILE_2 exists here; TEST_FILE does not.)
    CHECK(file_same(&a, S(TEST_FILE_2), S(TEST_FILE_2)));
    CHECK(file_same(&a, S(TEST_FILE_2), S("./" TEST_FILE_2)));
    CHECK(file_same(&a, S("./" TEST_FILE_2), S("././" TEST_FILE_2)));
    CHECK(!file_same(&a, S(TEST_FILE_2), S(TEST_FILE)));
    CHECK(!file_same(&a, S(TEST_FILE), S(TEST_FILE))); // a missing file is the same as nothing
    CHECK(test_write_file(&a, S(TEST_FILE), S("new"))); // same content, another file
    CHECK(!file_same(&a, S(TEST_FILE_2), S(TEST_FILE)));
    CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);

    // Names outside ASCII.
    CHECK(test_write_file(&a, S(TEST_FILE_UNICODE), S("unicode name")));
    CHECK(file_exists(&a, S(TEST_FILE_UNICODE)));
    CHECK(test_read_file(&a, S(TEST_FILE_UNICODE), &content) && str_eq(content, S("unicode name")));
    CHECK(file_remove(&a, S(TEST_FILE_UNICODE)) == CX_OK);
    CHECK(!file_exists(&a, S(TEST_FILE_UNICODE)));

    // The file functions give back the scratch memory they use.
    {
        usize used = a.used;
        FileStat stat;
        CHECK(file_open(&a, S(TEST_FILE_2), FILE_READ, &f, &err) == CX_OK);
        file_close(&f);
        CHECK(file_stat(&a, S(TEST_FILE_2), &stat) == CX_OK);
        CHECK(file_exists(&a, S(TEST_FILE_2)));
        CHECK(file_replace(&a, S(TEST_FILE_2), S(TEST_FILE), &err) == CX_OK);
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_ERR_NOT_FOUND);
        CHECK(a.used == used);
    }
    arena_destroy(&a);
}
