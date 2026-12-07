// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/file.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/array.h"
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
    Status st;

    *out = (File){0};
    st = path.len > 0 ? str_to_cstr(scratch, path, &cpath) : CX_ERR_INVALID_ARG;
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot open '%.*s': the path is not usable", (int)path.len,
                   (const char *)path.ptr);
    }
    do {
        fd = mode == FILE_READ ? open(cpath, O_RDONLY | O_CLOEXEC)
                               : open(cpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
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

Status file_read(File *f, u8 *buf, isize cap, isize *out_len) {
    ssize_t got;
    *out_len = 0;
    if (!f->open || cap < 0) return CX_ERR_INVALID_ARG;
    do {
        got = read((int)f->handle, buf, (size_t)cap);
    } while (got < 0 && errno == EINTR);
    if (got < 0) return errno_status(errno);
    *out_len = got;
    return CX_OK;
}

Status file_write(File *f, Str bytes) {
    if (!f->open || bytes.len < 0) return CX_ERR_INVALID_ARG;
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
    if (!f->open) return CX_ERR_INVALID_ARG;
    return fsync((int)f->handle) == 0 ? CX_OK : errno_status(errno);
}

Status file_replace(Arena *scratch, Str from, Str to, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *cfrom, *cto;
    int error = 0;
    Status st = str_to_cstr(scratch, from, &cfrom);
    if (st == CX_OK) st = str_to_cstr(scratch, to, &cto);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot replace '%.*s': a path is not usable", (int)to.len,
                   (const char *)to.ptr);
    }
    if (rename(cfrom, cto) != 0) error = errno;
    arena_rewind(mark);
    if (error != 0) return fail(err, error, "replace", to);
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

bool dir_exists(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    struct stat sb;
    bool exists = str_to_cstr(scratch, path, &cpath) == CX_OK && stat(cpath, &sb) == 0 &&
                  S_ISDIR(sb.st_mode);
    arena_rewind(mark);
    return exists;
}

bool file_exists(Arena *scratch, Str path) {
    ArenaMark mark = arena_mark(scratch);
    char *cpath;
    struct stat sb;
    bool exists = str_to_cstr(scratch, path, &cpath) == CX_OK && stat(cpath, &sb) == 0 &&
                  S_ISREG(sb.st_mode);
    arena_rewind(mark);
    return exists;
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
    st = path.len > 0 ? str_to_cstr(a, path, &cpath) : CX_ERR_INVALID_ARG;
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
