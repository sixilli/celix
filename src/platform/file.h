// Files: opening, reading, writing and replacing them; and directories:
// listing what is in one.
//
// These are direct, blocking operating-system calls. They work before the
// event loop exists, which is what lets a file be loaded and shown in the
// first frame. Reading or writing something large from the main thread will
// stall the editor; that work belongs in a background job, which can call
// these same functions.
//
// Paths are UTF-8 on every platform, and '/' separates directories on
// every platform (Windows takes it as readily as its own).
#ifndef CELIX_PLATFORM_FILE_H
#define CELIX_PLATFORM_FILE_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct File {
    i64 handle;
    bool open;
} File;

typedef enum FileMode {
    FILE_READ,      // must exist
    FILE_CREATE,    // created if missing, emptied if not; for writing
    FILE_CREATE_NEW // created, and must not exist already; for writing
} FileMode;

// CX_ERR_NOT_FOUND, CX_ERR_ACCESS, CX_ERR_BUSY (in use by another program),
// CX_ERR_EXISTS (FILE_CREATE_NEW only: something is already there, and it
// is left alone) or CX_ERR_IO, with the path and reason in `err`.
MUST_CHECK Status file_open(Arena *scratch, Str path, FileMode mode, File *out, Err *err);
// Safe on a file that is not open.
void file_close(File *f);

// Reads up to `cap` bytes. `*out_len` is 0 at the end of the file (of a
// pipe, when the other end is closed).
MUST_CHECK Status file_read(File *f, u8 *buf, isize cap, isize *out_len);

// Standard input as a file to read from. Closing it closes standard input.
void file_stdin(File *out);

// Reads what is left of `f` into `a`, which gets nothing on failure.
// CX_ERR_OVERFLOW if it is longer than `max_bytes`.
MUST_CHECK Status file_read_to_end(Arena *a, File *f, isize max_bytes, Str *out);
// Writes all of `bytes`.
MUST_CHECK Status file_write(File *f, Str bytes);
// Asks the operating system to put what has been written on the disk.
MUST_CHECK Status file_flush(File *f);

// Reads a whole file into `a`. For small files that are wanted in one
// piece (configuration); documents are read in chunks into a rope instead.
// CX_ERR_OVERFLOW if the file is longer than `max_bytes`. On failure `a`
// is left as it was found.
MUST_CHECK Status file_read_all(Arena *a, Str path, isize max_bytes, Str *out, Err *err);

// Makes `to` be the file currently at `from`, replacing any existing `to`
// in one step: a reader sees either the old file or the new one, never part
// of each. Both must be on the same volume. On success the change is on the
// disk, not only the file's content. On Windows an existing `to` that is
// marked read-only is replaced all the same (the mark is taken off for the
// move, and put back if the move fails); POSIX never minds the file, only
// the directory.
MUST_CHECK Status file_replace(Arena *scratch, Str from, Str to, Err *err);

// Gives the open file `to` the permissions of the file at `from`, and its
// owner and group where the system allows: for a new file that is about to
// replace `from`, so that replacing it does not change who may do what with
// it. What "permissions" are differs by platform; see each one.
// CX_ERR_NOT_FOUND if there is no file at `from`.
MUST_CHECK Status file_copy_permissions(Arena *scratch, Str from, File *to, Err *err);

// What tells whether a file has changed: its size, and when it was last
// written, in nanoseconds since 1970 (UTC). The time is only as fine as the
// file system keeps it: a nanosecond on most, two seconds on FAT.
typedef struct FileStat {
    i64 size;
    i64 mtime_ns;
    // Whether this program may write to the file itself (not to the
    // directory it is in): on POSIX what access() says, on Windows that
    // the read-only attribute is not set.
    bool writable;
} FileStat;

// CX_ERR_NOT_FOUND if there is no such file.
MUST_CHECK Status file_stat(Arena *scratch, Str path, FileStat *out);

// CX_ERR_NOT_FOUND if there is no such file.
MUST_CHECK Status file_remove(Arena *scratch, Str path);

bool file_exists(Arena *scratch, Str path);
// True if `path` names a directory (or a link to one).
bool dir_exists(Arena *scratch, Str path);

// True if `a` and `b` name the same existing file, however each is written:
// relative or absolute, through a link, or in different letter case where
// the file system does not tell case apart. False if either is missing.
bool file_same(Arena *scratch, Str a, Str b);

// --- Directories ---------------------------------------------------------------

typedef struct DirEntry {
    Str name;     // UTF-8, without the directory
    bool is_dir;  // a directory proper: never set for a link
    bool is_link; // a symbolic link (on Windows, any reparse point), to anything
} DirEntry;

typedef struct DirList {
    DirEntry *items;
    isize len;
    isize cap;
} DirList;

// Lists the directory at `path`, in whatever order the system gives, without
// "." and "..". The list and the names are allocated in `a`, where working
// memory is left behind too: pass an arena that is reset soon.
// CX_ERR_NOT_FOUND if there is no such directory, CX_ERR_ACCESS if it may
// not be read.
MUST_CHECK Status dir_read(Arena *a, Str path, DirList *out, Err *err);

// Creates the directory at `path`; the one it goes in must exist.
// CX_ERR_EXISTS if something is already there.
MUST_CHECK Status dir_create(Arena *scratch, Str path);
// Removes the directory at `path`, which must be empty (CX_ERR_IO if not).
MUST_CHECK Status dir_remove(Arena *scratch, Str path);

#endif
