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
    FILE_READ,  // must exist
    FILE_CREATE // created if missing, emptied if not; for writing
} FileMode;

// CX_ERR_NOT_FOUND, CX_ERR_ACCESS, CX_ERR_BUSY (in use by another program)
// or CX_ERR_IO, with the path and reason in `err`.
MUST_CHECK Status file_open(Arena *scratch, Str path, FileMode mode, File *out, Err *err);
// Safe on a file that is not open.
void file_close(File *f);

// Reads up to `cap` bytes. `*out_len` is 0 at the end of the file.
MUST_CHECK Status file_read(File *f, u8 *buf, isize cap, isize *out_len);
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
// of each. Both must be on the same volume.
MUST_CHECK Status file_replace(Arena *scratch, Str from, Str to, Err *err);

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
