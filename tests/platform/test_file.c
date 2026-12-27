#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "platform/file.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "core/path.h"
#include "test.h"

// Test files are made in the current directory (the build directory, when
// run by ctest) and removed again.
#define TEST_FILE "celix_test_file.tmp"
#define TEST_FILE_2 "celix_test_file_2.tmp"
#define TEST_LINK "celix_test_link.tmp"
#define TEST_LINK_2 "celix_test_link_2.tmp"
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

    // Appending keeps what is there, and makes the file if it is not.
    CHECK(file_open(&a, S(TEST_FILE_2), FILE_APPEND, &f, &err) == CX_OK);
    CHECK(file_write(&f, S(" more")) == CX_OK);
    file_close(&f);
    CHECK(test_file_is(&a, S(TEST_FILE_2), S("new more")));
    CHECK(file_remove(&a, S(TEST_FILE_2)) == CX_OK);
    CHECK(file_open(&a, S(TEST_FILE_2), FILE_APPEND, &f, &err) == CX_OK);
    file_close(&f);
    CHECK(test_file_is(&a, S(TEST_FILE_2), S("")));
    CHECK(file_remove(&a, S(TEST_FILE_2)) == CX_OK);

    // Directories made with those they go in; one there already is no matter,
    // a file in the way is.
    CHECK(test_remove_all(&a, S("celix_test_dirs")));
    CHECK(dir_create_all(&a, S("celix_test_dirs/a/b")) == CX_OK &&
          dir_exists(&a, S("celix_test_dirs/a/b")));
    CHECK(dir_create_all(&a, S("celix_test_dirs/a/b")) == CX_OK);
    CHECK(test_write_file(&a, S("celix_test_dirs/file"), S("")));
    CHECK(dir_create_all(&a, S("celix_test_dirs/file/c")) == CX_ERR_EXISTS);
    CHECK(test_remove_all(&a, S("celix_test_dirs")));

    // What says whether a file has changed.
    {
        FileStat fs = {1, 1, true, true};
        CHECK(file_stat(&a, S(TEST_FILE), &fs) == CX_OK && fs.size == 7 && fs.mtime_ns > 0);
        CHECK(fs.writable && !fs.is_dir);
        CHECK(file_stat(&a, S("."), &fs) == CX_OK && fs.is_dir);
        CHECK(file_stat(&a, S(TEST_FILE_2), &fs) == CX_ERR_NOT_FOUND);
        CHECK(fs.size == 0 && fs.mtime_ns == 0 && !fs.writable);
    }

    // A file that may not be written says so; it cannot be opened for
    // writing, but another file can still be put in its place.
    {
        FileStat fs;
        CHECK(test_set_writable(&a, S(TEST_FILE), false));
        CHECK(file_stat(&a, S(TEST_FILE), &fs) == CX_OK);
        if (fs.writable) {
            fprintf(stderr, "  (this user or file system may write a read-only file: "
                            "refusing to is not tested)\n");
        } else {
            CHECK(file_open(&a, S(TEST_FILE), FILE_CREATE, &f, &err) == CX_ERR_ACCESS && !f.open);
        }
        CHECK(test_write_file(&a, S(TEST_FILE_2), S("new")));
        CHECK(file_replace(&a, S(TEST_FILE_2), S(TEST_FILE), &err) == CX_OK);
        CHECK(test_file_is(&a, S(TEST_FILE), S("new")));
        CHECK(test_set_writable(&a, S(TEST_FILE), true));
        CHECK(file_stat(&a, S(TEST_FILE), &fs) == CX_OK && fs.writable);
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

    // Rename never goes over another file, moves a directory with what is in
    // it, and may change only the letter case of a name.
    CHECK(test_remove_all(&a, S("celix_test_rename")));
    CHECK(test_write_file(&a, S(TEST_FILE), S("other")));
    CHECK(file_rename(&a, S(TEST_FILE_2), S(TEST_FILE), &err) == CX_ERR_EXISTS);
    CHECK(test_file_is(&a, S(TEST_FILE), S("other")) && test_file_is(&a, S(TEST_FILE_2), S("new")));
    CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
    CHECK(dir_create_all(&a, S("celix_test_rename/sub")) == CX_OK);
    CHECK(file_rename(&a, S(TEST_FILE_2), S("celix_test_rename/sub/Moved.tmp"), &err) == CX_OK);
    CHECK(file_rename(&a, S("celix_test_rename/sub/Moved.tmp"), S("celix_test_rename/sub/moved.tmp"),
                      &err) == CX_OK);
    CHECK(file_rename(&a, S("celix_test_rename/sub"), S("celix_test_rename/dir"), &err) == CX_OK);
    CHECK(test_file_is(&a, S("celix_test_rename/dir/moved.tmp"), S("new")));
    CHECK(file_rename(&a, S("celix_test_rename/dir/moved.tmp"), S(TEST_FILE_2), &err) == CX_OK);
    CHECK(file_rename(&a, S("celix_test_rename/sub"), S("celix_test_rename/x"), &err) ==
          CX_ERR_NOT_FOUND);
    CHECK(test_remove_all(&a, S("celix_test_rename")));

    // Two names for one file. (TEST_FILE_2 exists here; TEST_FILE does not.)
    CHECK(file_same(&a, S(TEST_FILE_2), S(TEST_FILE_2)));
    CHECK(file_same(&a, S(TEST_FILE_2), S("./" TEST_FILE_2)));
    CHECK(file_same(&a, S("./" TEST_FILE_2), S("././" TEST_FILE_2)));
    CHECK(!file_same(&a, S(TEST_FILE_2), S(TEST_FILE)));
    CHECK(!file_same(&a, S(TEST_FILE), S(TEST_FILE))); // a missing file is the same as nothing
    CHECK(test_write_file(&a, S(TEST_FILE), S("new"))); // same content, another file
    CHECK(!file_same(&a, S(TEST_FILE_2), S(TEST_FILE)));
    CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);

    // A lock file has one holder at a time, in one process as between two;
    // released, it is gone; closed without that, as by a process ending, it
    // stays, and the next taker is told.
    {
        File lock = {0}, second = {0};
        bool left = true;
        CHECK(file_lock_take(&a, S("celix_test.lock"), &lock, &left, &err) == CX_OK && !left);
        CHECK(file_lock_take(&a, S("celix_test.lock"), &second, &left, &err) == CX_ERR_BUSY);
        CHECK(!second.open);
        file_lock_release(&a, S("celix_test.lock"), &lock);
        CHECK(!lock.open && !file_exists(&a, S("celix_test.lock")));
        CHECK(file_lock_take(&a, S("celix_test.lock"), &lock, &left, &err) == CX_OK && !left);
        file_close(&lock);
        CHECK(file_lock_take(&a, S("celix_test.lock"), &lock, &left, &err) == CX_OK && left);
        file_lock_release(&a, S("celix_test.lock"), &lock);
        CHECK(!file_exists(&a, S("celix_test.lock")));
    }

    // A hard link is a second name for one file; a copy is not.
    {
        FileId id, id_link, id_other;
        CHECK(file_id(&a, S(TEST_FILE), &id) == CX_ERR_NOT_FOUND);
        CHECK(file_link(&a, S(TEST_FILE_2), S(TEST_FILE)) == CX_OK);
        CHECK(file_link(&a, S(TEST_FILE_2), S(TEST_FILE)) == CX_ERR_EXISTS);
        CHECK(file_same(&a, S(TEST_FILE_2), S(TEST_FILE)));
        CHECK(file_id(&a, S(TEST_FILE_2), &id) == CX_OK);
        CHECK(file_id(&a, S(TEST_FILE), &id_link) == CX_OK);
        CHECK(id.volume == id_link.volume && id.index == id_link.index);
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
        CHECK(test_write_file(&a, S(TEST_FILE), S("new")));
        CHECK(file_id(&a, S(TEST_FILE), &id_other) == CX_OK);
        CHECK(id.index != id_other.index || id.volume != id_other.volume);
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
    }

    // A symbolic link, and a link to it, lead to the file, whose state is
    // what they report. Not tested where this user may not make links.
    {
        Str to;
        FileStat fs;
        Status made;
        test_remove_file(&a, S(TEST_LINK));
        test_remove_file(&a, S(TEST_LINK_2));
        CHECK(test_write_file(&a, S(TEST_FILE), S("target")));
        CHECK(file_follow_links(&a, S(TEST_FILE), &to) == CX_OK && str_eq(to, S(TEST_FILE)));
        CHECK(file_follow_links(&a, S(TEST_LINK), &to) == CX_ERR_NOT_FOUND && to.len == 0);
        made = file_symlink(&a, S(TEST_FILE), S(TEST_LINK));
        if (made == CX_ERR_ACCESS) {
            fprintf(stderr, "  (this user may not make symbolic links: following them is not "
                            "tested)\n");
        } else {
            CHECK(made == CX_OK);
            CHECK(file_symlink(&a, S(TEST_LINK), S(TEST_LINK_2)) == CX_OK);
            CHECK(file_symlink(&a, S(TEST_FILE), S(TEST_LINK)) == CX_ERR_EXISTS);
            CHECK(file_follow_links(&a, S(TEST_LINK_2), &to) == CX_OK &&
                  str_eq(path_base(to), S(TEST_FILE)) && file_same(&a, to, S(TEST_FILE)));
            CHECK(file_stat(&a, S(TEST_LINK_2), &fs) == CX_OK && fs.size == 6);
            CHECK(file_remove(&a, S(TEST_LINK_2)) == CX_OK);
            CHECK(file_remove(&a, S(TEST_LINK)) == CX_OK);
        }
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
    }

    // A tree is counted, to a limit, and removed whole; a link inside it is
    // taken as a link: what it leads to, outside the tree, stays.
    {
        static const char *const TREE[] = {
            "celix_test_tree/", "celix_test_tree/a=1", "celix_test_tree/d/", "celix_test_tree/d/b=2",
            "celix_test_tree/d/e/", "celix_test_tree/d/e/c=3", "celix_test_outside/",
            "celix_test_outside/keep=k"};
        isize count;
        bool capped;
        Status made;
        CHECK(test_remove_all(&a, S("celix_test_tree")) && test_remove_all(&a, S("celix_test_outside")));
        CHECK(test_make_tree(&a, TREE, ARRAY_COUNT(TREE)));
        CHECK(dir_count_all(&a, S("celix_test_tree"), 100, &count, &capped, &err) == CX_OK &&
              count == 5 && !capped);
        CHECK(dir_count_all(&a, S("celix_test_tree"), 3, &count, &capped, &err) == CX_OK && capped &&
              count > 3 && count <= 5);
        CHECK(dir_count_all(&a, S("celix_test_none"), 3, &count, &capped, &err) == CX_ERR_NOT_FOUND &&
              count == 0 && !capped && err.msg[0]);
        made = file_symlink(&a, S("../../../celix_test_outside"), S("celix_test_tree/d/e/out"));
        if (made == CX_ERR_ACCESS) {
            fprintf(stderr, "  (this user may not make symbolic links: removing a tree with one "
                            "is not tested)\n");
        } else {
            CHECK(made == CX_OK);
            CHECK(file_is_link(&a, S("celix_test_tree/d/e/out")) &&
                  !file_is_link(&a, S("celix_test_tree/d")));
            CHECK(dir_count_all(&a, S("celix_test_tree"), 100, &count, &capped, &err) == CX_OK &&
                  count == 6);
        }
        CHECK(dir_remove_all(&a, S("celix_test_tree"), &err) == CX_OK);
        CHECK(!dir_exists(&a, S("celix_test_tree")) &&
              file_exists(&a, S("celix_test_outside/keep")));
        CHECK(dir_remove_all(&a, S("celix_test_tree"), &err) == CX_ERR_NOT_FOUND && err.msg[0]);
        CHECK(test_remove_all(&a, S("celix_test_outside")));
    }

    // Names outside ASCII.
    CHECK(test_write_file(&a, S(TEST_FILE_UNICODE), S("unicode name")));
    CHECK(file_exists(&a, S(TEST_FILE_UNICODE)));
    CHECK(test_read_file(&a, S(TEST_FILE_UNICODE), &content) && str_eq(content, S("unicode name")));
    CHECK(file_remove(&a, S(TEST_FILE_UNICODE)) == CX_OK);
    CHECK(!file_exists(&a, S(TEST_FILE_UNICODE)));

    // A whole file written in one step replaces what was there and leaves no
    // file of its own behind; a directory that is not there is an error.
    CHECK(test_write_file(&a, S(TEST_FILE), S("old content")));
    CHECK(file_write_replacing(&a, S(TEST_FILE), S("new"), &err) == CX_OK);
    CHECK(test_read_file(&a, S(TEST_FILE), &content) && str_eq(content, S("new")));
    CHECK(!file_exists(&a, S(TEST_FILE ".celix-tmp")));
    CHECK(file_write_replacing(&a, S("celix_no_such_dir/x"), S("new"), &err) == CX_ERR_NOT_FOUND);
    CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);

    // file_write_replacing writes through a symlink without clobbering it.
    {
        Status made;
        test_remove_file(&a, S(TEST_LINK));
        CHECK(test_write_file(&a, S(TEST_FILE), S("before")));
        made = file_symlink(&a, S(TEST_FILE), S(TEST_LINK));
        if (made == CX_ERR_ACCESS) {
            fprintf(stderr, "  (this user may not make symbolic links: writing through one "
                            "is not tested)\n");
        } else {
            CHECK(made == CX_OK);
            CHECK(file_write_replacing(&a, S(TEST_LINK), S("after"), &err) == CX_OK);
            CHECK(file_is_link(&a, S(TEST_LINK)));
            CHECK(test_file_is(&a, S(TEST_FILE), S("after")));
            CHECK(test_file_is(&a, S(TEST_LINK), S("after")));
            CHECK(file_remove(&a, S(TEST_LINK)) == CX_OK);
        }
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
    }

    // file_write_replacing preserves permissions/mode of the existing target.
    {
        FileStat fs;
        bool was_writable = true;
        CHECK(test_write_file(&a, S(TEST_FILE), S("mode old")));
#ifndef _WIN32
        {
            struct stat sb;
            if (chmod(TEST_FILE, 0750) == 0 && stat(TEST_FILE, &sb) == 0 &&
                (sb.st_mode & 07777) == 0750) {
                CHECK(file_write_replacing(&a, S(TEST_FILE), S("mode new"), &err) == CX_OK);
                CHECK(test_file_is(&a, S(TEST_FILE), S("mode new")));
                CHECK(stat(TEST_FILE, &sb) == 0 && (sb.st_mode & 07777) == 0750);
            }
        }
#endif
        CHECK(test_set_writable(&a, S(TEST_FILE), false));
        CHECK(file_stat(&a, S(TEST_FILE), &fs) == CX_OK);
        was_writable = fs.writable;
        CHECK(file_write_replacing(&a, S(TEST_FILE), S("ro new"), &err) == CX_OK);
        CHECK(test_file_is(&a, S(TEST_FILE), S("ro new")));
        CHECK(file_stat(&a, S(TEST_FILE), &fs) == CX_OK);
        if (!was_writable) CHECK(!fs.writable);
        CHECK(test_set_writable(&a, S(TEST_FILE), true));
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
    }

    // The file functions give back the scratch memory they use.
    {
        usize used = a.used;
        FileStat fs;
        CHECK(file_open(&a, S(TEST_FILE_2), FILE_READ, &f, &err) == CX_OK);
        file_close(&f);
        CHECK(file_stat(&a, S(TEST_FILE_2), &fs) == CX_OK);
        CHECK(file_exists(&a, S(TEST_FILE_2)));
        CHECK(file_replace(&a, S(TEST_FILE_2), S(TEST_FILE), &err) == CX_OK);
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_OK);
        CHECK(file_remove(&a, S(TEST_FILE)) == CX_ERR_NOT_FOUND);
        CHECK(a.used == used);
    }
    arena_destroy(&a);
}
