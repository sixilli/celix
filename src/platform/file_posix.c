// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/file.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/array.h"
#include "core/path.h"
#include "core/str.h"

// The Status that best describes an errno value.
static Status errno_status(int error) {
    switch (error) {
    case 0: return CX_OK;
    case ENOENT:
    case ENOTDIR: return CX_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS: return CX_ERR_ACCESS;
    case EBUSY:
    case ETXTBSY: return CX_ERR_BUSY;
    case EEXIST: return CX_ERR_EXISTS;
    case ENOMEM: return CX_ERR_OOM;
    case EISDIR: return CX_ERR_IS_DIR;
    case ENAMETOOLONG: return CX_ERR_OVERFLOW;
    default: return CX_ERR_IO;
    }
}

// Records a failed file operation: "cannot <verb> '<path>': <reason>".
static Status fail(Err *err, int error, const char *verb, Str path) {
    Status st = errno_status(error);
    if (st == CX_OK) st = CX_ERR_IO;
    return ERR(err, st, "cannot %s '%.*s': %s", verb, (int)path.len, (const char *)path.ptr,
               status_name(st));
}

Status file_open(Arena *scratch, Str path, FileMode mode, File *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    int fd, error;
    int flags = mode == FILE_READ     ? O_RDONLY
                : mode == FILE_CREATE ? O_WRONLY | O_CREAT | O_TRUNC
                : mode == FILE_APPEND ? O_WRONLY | O_CREAT | O_APPEND
                                      : O_WRONLY | O_CREAT | O_EXCL;
    Status st;

    *out = (File){0};
    st = str_to_cstr(scratch, path, &cpath);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot open '%.*s': the path is not usable", (int)path.len,
                   (const char *)path.ptr);
    }
    do {
        fd = open(cpath, flags | O_CLOEXEC, 0666);
    } while (fd < 0 && errno == EINTR);
    error = errno;
    arena_rewind(mark);
    if (fd < 0) return fail(err, error, mode == FILE_READ ? "open" : "create", path);
    out->handle = fd;
    out->open = true;
    return CX_OK;
}

void file_close(File *f) {
    if (!f->open) return;
    (void)close((int)f->handle); // nothing useful to do if this fails
    *f = (File){0};
}

void file_stdin(File *out) {
    *out = (File){STDIN_FILENO, true};
}

Status file_read(File *f, u8 *buf, isize cap, isize *out_len) {
    ssize_t got;
    *out_len = 0;
    ASSERT(f->open && cap >= 0);
    do {
        got = read((int)f->handle, buf, (size_t)cap);
    } while (got < 0 && errno == EINTR);
    if (got < 0) return errno_status(errno);
    *out_len = got;
    return CX_OK;
}

Status file_write(File *f, Str bytes) {
    ASSERT(f->open && bytes.len >= 0);
    while (bytes.len > 0) {
        ssize_t written = write((int)f->handle, bytes.ptr, (size_t)bytes.len);
        if (written < 0) {
            if (errno == EINTR) continue;
            return errno_status(errno);
        }
        bytes.ptr += written;
        bytes.len -= written;
    }
    return CX_OK;
}

Status file_seek(File *f, i64 offset) {
    ASSERT(f->open && offset >= 0);
    return lseek((int)f->handle, (off_t)offset, SEEK_SET) >= 0 ? CX_OK : errno_status(errno);
}

Status file_flush(File *f) {
    ASSERT(f->open);
#ifdef F_FULLFSYNC
    if (fcntl((int)f->handle, F_FULLFSYNC) == 0) return CX_OK;
    if (errno != ENOTSUP && errno != EINVAL) return errno_status(errno);
#endif
    return fsync((int)f->handle) == 0 ? CX_OK : errno_status(errno);
}

// The rename is a change to the directory, which fsync on the file does not
// cover: until the directory is synced too, a power cut can undo it. If the
// directory cannot be opened for that, or its file system does not sync
// directories (EINVAL), nothing more can be done; the rename stands.
Status file_replace(Arena *scratch, Str from, Str to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Str dir = path_dir(to);
    char *cfrom = NULL, *cto = NULL, *cdir = NULL;
    int error = 0, sync_error = 0, fd;
    Status st = str_to_cstr(scratch, from, &cfrom);
    if (st == CX_OK) st = str_to_cstr(scratch, to, &cto);
    if (st == CX_OK) st = str_to_cstr(scratch, dir.len > 0 ? dir : S("."), &cdir);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot replace '%.*s': a path is not usable", (int)to.len,
                   (const char *)to.ptr);
    }
    if (rename(cfrom, cto) != 0) error = errno;
    if (error == 0) {
        do {
            fd = open(cdir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        if (fd >= 0) {
            if (fsync(fd) != 0 && errno != EINVAL) sync_error = errno;
            (void)close(fd); // read-only: closing it cannot lose anything
        }
    }
    arena_rewind(mark);
    if (error != 0) return fail(err, error, "replace", to);
    if (sync_error != 0) return fail(err, sync_error, "sync the directory of", to);
    return CX_OK;
}

Status file_rename(Arena *scratch, Str from, Str to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    struct stat from_sb, to_sb;
    char *cfrom = NULL, *cto = NULL;
    int error = 0;
    Status st = str_to_cstr(scratch, from, &cfrom);
    if (st == CX_OK) st = str_to_cstr(scratch, to, &cto);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot rename '%.*s': a path is not usable", (int)from.len,
                   (const char *)from.ptr);
    }
    if (lstat(cfrom, &from_sb) != 0) {
        error = errno;
    } else if (lstat(cto, &to_sb) == 0 &&
               (to_sb.st_dev != from_sb.st_dev || to_sb.st_ino != from_sb.st_ino)) {
        error = EEXIST;
    } else if (rename(cfrom, cto) != 0) {
        error = errno;
    }
    arena_rewind(mark);
    return error != 0 ? fail(err, error, "rename", from) : CX_OK;
}

// POSIX permissions are the mode bits, owner and group. Only the superuser
// may give a file to another owner, and an owner may only give it a group
// they belong to, so those are best effort. A bit that grants something to
// the owner or the group (set-user-ID, set-group-ID, the group's bits) is
// not passed on to an owner or group that differs from the original's: the
// group's bits become the others' instead, so the new file is open to no one
// the old one was closed to.
Status file_copy_permissions(Arena *scratch, Str from, File *to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *cfrom;
    struct stat sb;
    mode_t mode;
    int fd = (int)to->handle, error = 0;
    Status st = str_to_cstr(scratch, from, &cfrom);
    ASSERT(to->open);
    if (st == CX_OK && stat(cfrom, &sb) != 0) error = errno;
    arena_rewind(mark);
    if (st != CX_OK) {
        return ERR(err, st, "cannot copy the permissions of '%.*s': the path is not usable",
                   (int)from.len, (const char *)from.ptr);
    }
    if (error != 0) return fail(err, error, "copy the permissions of", from);
    mode = sb.st_mode & 07777;
    if (fchown(fd, sb.st_uid, sb.st_gid) != 0) {
        mode &= (mode_t)~S_ISUID;
        if (fchown(fd, (uid_t)-1, sb.st_gid) != 0) {
            mode = (mode_t)((mode & ~(mode_t)(S_ISGID | S_IRWXG)) | ((mode & S_IRWXO) << 3));
        }
    }
    if (fchmod(fd, mode) != 0) return fail(err, errno, "copy the permissions of", from);
    return CX_OK;
}

Status file_stat(Arena *scratch, Str path, FileStat *out) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    struct stat sb;
    int error = 0;
    bool writable = false;
    Status st = str_to_cstr(scratch, path, &cpath);
    *out = (FileStat){0};
    if (st == CX_OK && stat(cpath, &sb) != 0) error = errno;
    if (st == CX_OK && error == 0) writable = access(cpath, W_OK) == 0;
    arena_rewind(mark);
    if (st != CX_OK) return st;
    if (error != 0) return errno_status(error);
    out->size = (i64)sb.st_size;
    out->writable = writable;
    out->is_dir = S_ISDIR(sb.st_mode);
#ifdef __APPLE__
    out->mtime_ns = (i64)sb.st_mtimespec.tv_sec * 1000000000 + (i64)sb.st_mtimespec.tv_nsec;
#else
    out->mtime_ns = (i64)sb.st_mtim.tv_sec * 1000000000 + (i64)sb.st_mtim.tv_nsec;
#endif
    return CX_OK;
}

Status file_remove(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    int error = 0;
    Status st = str_to_cstr(scratch, path, &cpath);
    if (st == CX_OK && unlink(cpath) != 0) error = errno;
    arena_rewind(mark);
    return st != CX_OK ? st : errno_status(error);
}

// How often file_lock_take starts again when the file it opened was removed
// by a holder releasing it before the hold could be had.
#define FILE_LOCK_ATTEMPTS 16

// A holder releasing removes the file while it still has the hold, so a
// taker may open the file, wait out the holder, and then have a hold on a
// file that is no longer at `path`: it looks, and starts again if so.
Status file_lock_take(Arena *scratch, Str path, File *out, bool *out_left, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    int fd = -1, error = EBUSY, attempt;
    bool made = false, existed = false;
    Status st;

    *out = (File){0};
    *out_left = false;
    st = str_to_cstr(scratch, path, &cpath);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot lock '%.*s': the path is not usable", (int)path.len,
                   (const char *)path.ptr);
    }
    for (attempt = 0; attempt < FILE_LOCK_ATTEMPTS; attempt++) {
        struct stat held, named;
        do {
            fd = open(cpath, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
            made = fd >= 0;
            existed = fd < 0 && errno == EEXIST;
            if (existed) fd = open(cpath, O_RDWR | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        error = errno;
        if (fd < 0 && existed && error == ENOENT) {
            error = EBUSY;
            continue;
        }
        if (fd < 0) break;
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            error = errno == EWOULDBLOCK ? EBUSY : errno;
            (void)close(fd); // nothing was written through it
            fd = -1;
            break;
        }
        if (fstat(fd, &held) == 0 && stat(cpath, &named) == 0 && held.st_dev == named.st_dev &&
            held.st_ino == named.st_ino) {
            break;
        }
        (void)close(fd); // nothing was written through it
        fd = -1;
        error = EBUSY;
    }
    arena_rewind(mark);
    if (fd < 0) return fail(err, error, "lock", path);
    out->handle = fd;
    out->open = true;
    *out_left = !made;
    return CX_OK;
}

void file_lock_release(Arena *scratch, Str path, File *f) {
    Status removed;
    if (!f->open) return;
    removed = file_remove(scratch, path);
    (void)removed; // a file that stays is found left by the next taker, as the header says
    file_close(f);
}

// Whether `path` exists and is a directory (`want_dir`) or a regular file.
static bool exists_as(Arena *scratch, Str path, bool want_dir) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    struct stat sb;
    bool exists = str_to_cstr(scratch, path, &cpath) == CX_OK && stat(cpath, &sb) == 0 &&
                  (want_dir ? S_ISDIR(sb.st_mode) : S_ISREG(sb.st_mode));
    arena_rewind(mark);
    return exists;
}

bool dir_exists(Arena *scratch, Str path) {
    return exists_as(scratch, path, true);
}

bool file_exists(Arena *scratch, Str path) {
    return exists_as(scratch, path, false);
}

bool file_is_link(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    struct stat sb;
    bool link = str_to_cstr(scratch, path, &cpath) == CX_OK && lstat(cpath, &sb) == 0 &&
                S_ISLNK(sb.st_mode);
    arena_rewind(mark);
    return link;
}

Status file_id(Arena *scratch, Str path, FileId *out) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    struct stat sb;
    int error = 0;
    Status st = str_to_cstr(scratch, path, &cpath);
    *out = (FileId){0};
    if (st == CX_OK && stat(cpath, &sb) != 0) error = errno;
    arena_rewind(mark);
    if (st != CX_OK) return st;
    if (error != 0) return errno_status(error);
    out->volume = (u64)sb.st_dev;
    out->index = (u64)sb.st_ino;
    return CX_OK;
}

Status file_link(Arena *scratch, Str existing, Str link_path) {
    ArenaMark mark = arena_mark(scratch);
    char *cexisting = NULL, *clink = NULL;
    int error = 0;
    Status st = str_to_cstr(scratch, existing, &cexisting);
    if (st == CX_OK) st = str_to_cstr(scratch, link_path, &clink);
    if (st == CX_OK && link(cexisting, clink) != 0) error = errno;
    arena_rewind(mark);
    return st != CX_OK ? st : errno_status(error);
}

Status file_symlink(Arena *scratch, Str target, Str link_path) {
    ArenaMark mark = arena_mark(scratch);
    char *ctarget = NULL, *clink = NULL;
    int error = 0;
    Status st = str_to_cstr(scratch, target, &ctarget);
    if (st == CX_OK) st = str_to_cstr(scratch, link_path, &clink);
    if (st == CX_OK && symlink(ctarget, clink) != 0) error = errno;
    arena_rewind(mark);
    return st != CX_OK ? st : errno_status(error);
}

// The most links followed one after another, as Linux's own limit for a
// path (ELOOP past it).
#define FILE_LINK_HOPS 40

// A link that leads nowhere gives the path it would lead to, so that
// writing there makes the file the link names.
Status file_follow_links(Arena *a, Str path, Str *out) {
    Str at = path;
    i32 hops;
    *out = (Str){0};
    for (hops = 0; hops <= FILE_LINK_HOPS; hops++) {
        struct stat sb;
        char *cpath, *buf;
        ssize_t got;
        usize cap;
        Str target;
        TRY(str_to_cstr(a, at, &cpath));
        if (lstat(cpath, &sb) != 0) {
            if (errno == ENOENT && hops > 0) break;
            return errno_status(errno);
        }
        if (!S_ISLNK(sb.st_mode)) break;
        // st_size is the target's length, but 0 for links on some file
        // systems; a target that fills the buffer may have been cut short.
        for (cap = (usize)sb.st_size + 1;; cap *= 2) {
            buf = arena_push(a, cap, 1);
            if (!buf) return CX_ERR_OOM;
            got = readlink(cpath, buf, cap);
            if (got < 0) return errno_status(errno);
            if ((usize)got < cap) break;
        }
        target = (Str){(const u8 *)buf, (isize)got};
        if (path_is_absolute(target)) {
            at = target;
        } else {
            TRY(path_join(a, path_dir(at), target, &at));
        }
    }
    if (hops > FILE_LINK_HOPS) return CX_ERR_IO;
    *out = at;
    return CX_OK;
}

Status dir_read(Arena *a, Str path, DirList *out, Err *err) {
    char *cpath;
    DIR *dir;
    struct dirent *e;
    Status st;

    *out = (DirList){0};
    st = str_to_cstr(a, path, &cpath);
    if (st != CX_OK) {
        return ERR(err, st, "cannot list '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   status_name(st));
    }
    dir = opendir(cpath);
    if (!dir) return fail(err, errno, "list", path);
    while (st == CX_OK && (e = readdir(dir)) != NULL) {
        DirEntry entry = {0};
        Str name = {(const u8 *)e->d_name, (isize)strlen(e->d_name)};
        if (str_eq(name, S(".")) || str_eq(name, S(".."))) continue;
        if (e->d_type == DT_DIR) {
            entry.is_dir = true;
        } else if (e->d_type == DT_LNK) {
            entry.is_link = true;
        } else if (e->d_type == DT_UNKNOWN) {
            // Some file systems do not say; ask about the entry itself.
            struct stat sb;
            int fd = dirfd(dir); // -1 where the system cannot say: then it stays unknown
            if (fd >= 0 && fstatat(fd, e->d_name, &sb, AT_SYMLINK_NOFOLLOW) == 0) {
                entry.is_dir = S_ISDIR(sb.st_mode);
                entry.is_link = S_ISLNK(sb.st_mode);
            }
        }
        st = str_copy(a, name, &entry.name);
        if (st == CX_OK) st = ARRAY_PUSH(a, out, &entry);
    }
    closedir(dir);
    if (st != CX_OK) {
        *out = (DirList){0};
        return ERR(err, st, "cannot list '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   status_name(st));
    }
    return CX_OK;
}

Status dir_create(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    int error = 0;
    Status st = str_to_cstr(scratch, path, &cpath);
    if (st == CX_OK && mkdir(cpath, 0777) != 0) error = errno; // less whatever the umask takes off
    arena_rewind(mark);
    return st != CX_OK ? st : errno_status(error);
}

Status dir_remove(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    int error = 0;
    Status st = str_to_cstr(scratch, path, &cpath);
    if (st == CX_OK && rmdir(cpath) != 0) error = errno;
    arena_rewind(mark);
    return st != CX_OK ? st : errno_status(error);
}
