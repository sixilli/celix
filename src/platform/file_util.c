// The parts of platform/file.h that are the same on every platform,
// because they are built from the others.
#include "platform/file.h"

#include "core/path.h"
#include "core/strbuf.h"

// Read this much at a time. The size of each read matters: the operating
// system prepares the whole of the buffer it is offered, so offering
// megabytes to read a few hundred bytes costs a measurable part of a
// millisecond (see bench/results.md).
#define FILE_READ_STEP KB(16)

Status file_read_to_end(Arena *a, File *f, isize max_bytes, Str *out) {
    ArenaMark mark = arena_mark(a);
    u8 *buf;
    isize cap = (isize)FILE_READ_STEP, total = 0, n = 0;
    Status st;

    *out = (Str){0};
    buf = arena_push(a, (usize)cap, 1);
    st = buf ? CX_OK : CX_ERR_OOM;
    while (st == CX_OK) {
        if (total == cap) {
            // Full: grow in place. Nothing else has been allocated since,
            // so the buffer is still the newest block in the arena.
            if (!arena_try_extend(a, buf, (usize)cap, (usize)cap * 2)) {
                st = CX_ERR_OOM;
                break;
            }
            cap *= 2;
        }
        st = file_read(f, buf + total, cap - total, &n);
        if (st != CX_OK || n == 0) break;
        total += n;
        if (total > max_bytes) st = CX_ERR_OVERFLOW;
    }
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    *out = (Str){buf, total};
    return CX_OK;
}

bool file_same(Arena *scratch, Str a, Str b) {
    FileId ia, ib;
    return file_id(scratch, a, &ia) == CX_OK && file_id(scratch, b, &ib) == CX_OK &&
           ia.volume == ib.volume && ia.index == ib.index;
}

Status dir_create_all(Arena *scratch, Str path) {
    Str parent = path_dir(path);
    Status st = dir_create(scratch, path);
    if (st == CX_ERR_NOT_FOUND && parent.len > 0 && parent.len < path.len) {
        TRY(dir_create_all(scratch, parent));
        st = dir_create(scratch, path);
    }
    return st == CX_ERR_EXISTS && dir_exists(scratch, path) ? CX_OK : st;
}

Status file_read_all(Arena *a, Str path, isize max_bytes, Str *out, Err *err) {
    File f = {0};
    Status st;

    *out = (Str){0};
    TRY(file_open(a, path, FILE_READ, &f, err));
    st = file_read_to_end(a, &f, max_bytes, out);
    file_close(&f);
    if (st != CX_OK) {
        return ERR(err, st, "cannot read '%.*s': %s", (int)path.len, (const char *)path.ptr,
                   st == CX_ERR_OVERFLOW ? "the file is too large" : status_name(st));
    }
    return CX_OK;
}

Status file_write_replacing(Arena *scratch, Str path, Str bytes, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    StrBuf temp;
    File f = {0};
    Status st;

    strbuf_init(&temp, scratch);
    st = strbuf_appendf(&temp, "%.*s.celix-tmp", (int)path.len, (const char *)path.ptr);
    if (st == CX_OK) st = file_open(scratch, strbuf_str(&temp), FILE_CREATE, &f, err);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    st = file_write(&f, bytes);
    if (st == CX_OK) st = file_flush(&f);
    file_close(&f);
    if (st == CX_OK) {
        st = file_replace(scratch, strbuf_str(&temp), path, err);
    } else {
        st = ERR(err, st, "cannot write '%.*s': %s", (int)path.len, (const char *)path.ptr,
                 status_name(st));
    }
    if (st != CX_OK) {
        Status cleanup = file_remove(scratch, strbuf_str(&temp));
        (void)cleanup;
    }
    arena_rewind(mark);
    return st;
}
