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
    FILE_CREATE_NEW, // created, and must not exist already; for writing
    // Created if missing, kept if not; every write goes at its end, even
    // with another program appending to it too. Others may read it meanwhile.
    // On Windows the handle is opened without the right for others to delete,
    // so while it is open the file cannot be renamed, replaced (file_rename,
    // file_replace with it as either name) or removed, by this program or
    // another: close it first. POSIX has no such limit.
    FILE_APPEND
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

// Makes the next read or write of `f` start `offset` bytes from its start
// (0 <= offset): for reading a record from the middle of a file.
MUST_CHECK Status file_seek(File *f, i64 offset);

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

// Writes `bytes` as the whole of the file at `path` in one step: they go to
// a file of their own beside it, which is flushed and then made to be `path`
// (file_replace), so a reader sees the old content or the new, never part of
// either. The directory must exist. On failure nothing is left behind and
// `path` is as it was.
MUST_CHECK Status file_write_replacing(Arena *scratch, Str path, Str bytes, Err *err);

// Makes `to` be the file currently at `from`, replacing any existing `to`
// in one step: a reader sees either the old file or the new one, never part
// of each. Both must be on the same volume. On success the change is on the
// disk, not only the file's content. On Windows an existing `to` that is
// marked read-only is replaced all the same (the mark is taken off for the
// move, and put back if the move fails); POSIX never minds the file, only
// the directory.
MUST_CHECK Status file_replace(Arena *scratch, Str from, Str to, Err *err);

// Gives the file or directory at `from` the name `to`, on the same volume,
// and never over something else: CX_ERR_EXISTS, with nothing changed, if
// anything but `from` itself is at `to` (a change of letter case alone is a
// rename where the file system does not tell case apart). Windows looks and
// moves in one step; POSIX has no portable way to, so there `to` is looked at
// first and then rename(2) moves, and something made at `to` between the two
// is replaced. CX_ERR_NOT_FOUND if nothing is at `from`.
MUST_CHECK Status file_rename(Arena *scratch, Str from, Str to, Err *err);

// Gives the open file `to` the permissions of the file at `from`, and its
// owner and group where the system allows: for a new file that is about to
// replace `from`, so that replacing it does not change who may do what with
// it. What "permissions" are differs by platform; see each one.
// CX_ERR_NOT_FOUND if there is no file at `from`.
MUST_CHECK Status file_copy_permissions(Arena *scratch, Str from, File *to, Err *err);

// What tells whether a file has changed: its size, and when it was last
// written, in nanoseconds since 1970 (UTC). The time is only as fine as the
// file system keeps it: a nanosecond on most, two seconds on FAT. Of a
// symbolic link, these are of the file it leads to.
typedef struct FileStat {
    i64 size;
    i64 mtime_ns;
    // Whether this program may write to the file itself (not to the
    // directory it is in): on POSIX what access() says, on Windows that
    // the read-only attribute is not set.
    bool writable;
    bool is_dir; // a directory (or a link to one), whose size means nothing
} FileStat;

// CX_ERR_NOT_FOUND if there is no such file.
MUST_CHECK Status file_stat(Arena *scratch, Str path, FileStat *out);

// CX_ERR_NOT_FOUND if there is no such file.
MUST_CHECK Status file_remove(Arena *scratch, Str path);

bool file_exists(Arena *scratch, Str path);
// True if `path` names a directory (or a link to one).
bool dir_exists(Arena *scratch, Str path);

// What the file system identifies a file by, however it is named: the volume
// it is on and its number there. Two files are the same file when both parts
// are equal. Meaningful only while the file exists: a number may be reused
// after it is deleted.
typedef struct FileId {
    u64 volume;
    u64 index;
} FileId;

// CX_ERR_NOT_FOUND if there is no such file; `out` is then zero.
MUST_CHECK Status file_id(Arena *scratch, Str path, FileId *out);

// Makes `link_path` a second name for the existing file `existing`, on the
// same volume. CX_ERR_NOT_FOUND if `existing` is missing, CX_ERR_EXISTS if
// `link_path` is.
MUST_CHECK Status file_link(Arena *scratch, Str existing, Str link_path);

// Makes `link_path` a symbolic link to `target`, which is stored as given: a
// relative one is taken from the link's directory. CX_ERR_EXISTS if
// something is at `link_path`; CX_ERR_ACCESS where this user may not make
// links (Windows without the privilege or developer mode).
MUST_CHECK Status file_symlink(Arena *scratch, Str target, Str link_path);

// The path of the file `path` leads to through symbolic links, one after
// another: `path` itself when it is not a link. The result, and working
// memory, are left in `a`. CX_ERR_NOT_FOUND if nothing is at `path`.
MUST_CHECK Status file_follow_links(Arena *a, Str path, Str *out);

// True if `a` and `b` name the same existing file, however each is written:
// relative or absolute, through a link, or in different letter case where
// the file system does not tell case apart. False if either is missing.
bool file_same(Arena *scratch, Str a, Str b);

// --- Lock files ----------------------------------------------------------------
//
// A lock file says that one running program has something to itself: the
// file at `path`, which holds nothing, and a hold on it that the system
// keeps for as long as the holder has it open. The system lets go of the
// hold when the holder's process ends, however it ends, so a lock is never
// stuck; the file stays, which tells the next taker that the holder before
// it ended without releasing it. Two takers in one process exclude each
// other as two processes do. POSIX holds it with flock(2), Windows by
// opening the file with nothing shared.

// Takes the lock at `path`, making the file if it is not there (its
// directory must be). CX_ERR_BUSY, with `err` filled, if someone holds it.
// `*out_left` is set if the file was there and nobody held it: its last
// holder ended without file_lock_release.
MUST_CHECK Status file_lock_take(Arena *scratch, Str path, File *out, bool *out_left, Err *err);
// Gives the lock `f`, taken at `path`, back, and removes the file, in one
// step as far as other takers can tell. Should the file not be removable,
// the lock is still given back, and the next taker finds it left.
// file_close on a lock gives it back and leaves the file, as ending does.
void file_lock_release(Arena *scratch, Str path, File *f);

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
// Creates the directory at `path` and those it goes in that are missing.
// CX_OK if it is there already; CX_ERR_EXISTS if something that is not a
// directory is in the way.
MUST_CHECK Status dir_create_all(Arena *scratch, Str path);
// Removes the directory at `path`, which must be empty (CX_ERR_IO if not).
MUST_CHECK Status dir_remove(Arena *scratch, Str path);

// True if `path` itself is a symbolic link (on Windows, any reparse point:
// a junction too), whatever it leads to; false if it is not one or is missing.
bool file_is_link(Arena *scratch, Str path);

// Counts the entries below the directory at `path`, in all the directories
// within it, without following any link: a link is one entry, and nothing it
// leads to is counted. The count stops once it passes `limit`: `*out_count`
// is then `limit + 1` or more and `*out_capped` is true, and the directories
// not yet read are left unread, so what this costs is bounded by `limit` (and
// by the one directory being read when it is passed). Working memory is left
// in `scratch`, about a directory's listing for each level. The errors of
// dir_read; CX_ERR_OVERFLOW for a tree deeper than DIR_TREE_DEPTH_MAX.
MUST_CHECK Status dir_count_all(Arena *scratch, Str path, isize limit, isize *out_count,
                                bool *out_capped, Err *err);
// Removes `path` and everything below it. A link met on the way, or `path`
// itself if it is one, is removed as a link and what it leads to is left
// alone. Stops at the first entry that cannot be removed, leaving what had not
// been reached; what had been removed stays removed. Working memory as for
// dir_count_all, which has no limit here.
MUST_CHECK Status dir_remove_all(Arena *scratch, Str path, Err *err);
// The deepest directory dir_count_all and dir_remove_all descend into.
#define DIR_TREE_DEPTH_MAX 256

#endif
