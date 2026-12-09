// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/file.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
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

Status file_flush(File *f) {
    ASSERT(f->open);
    return fsync((int)f->handle) == 0 ? CX_OK : errno_status(errno);
}

// The rename is a change to the directory, which fsync on the file does not
// cover: until the directory is synced too, a power cut can undo it. If the
// directory cannot be opened for that, or its file system does not sync
// directories (EINVAL), nothing more can be done; the rename stands.
Status file_replace(Arena *scratch, Str from, Str to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Str dir = path_dir(to);
    char *cfrom, *cto, *cdir;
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

bool file_same(Arena *scratch, Str a, Str b) {
    ArenaMark mark = arena_mark(scratch);
    char *ca, *cb;
    struct stat sa, sb;
    bool same = str_to_cstr(scratch, a, &ca) == CX_OK && str_to_cstr(scratch, b, &cb) == CX_OK &&
                stat(ca, &sa) == 0 && stat(cb, &sb) == 0 && sa.st_dev == sb.st_dev &&
                sa.st_ino == sb.st_ino;
    arena_rewind(mark);
    return same;
}

Status dir_read(Arena *a, Str path, DirList *out, Err *err) {
    char *cpath;
    DIR *dir;
    struct dirent *e;
    Status st;

    *out = (DirList){0};
    st = str_to_cstr(a, path, &cpath);
    if (st != CX_OK) return fail(err, EINVAL, "list", path);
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
