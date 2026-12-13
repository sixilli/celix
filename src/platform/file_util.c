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

// What dir_count_all and dir_remove_all carry down a tree.
typedef struct TreeWalk {
    bool remove;
    isize count;
    isize limit;
    bool capped;
} TreeWalk;

// Goes through the directory at `dir`, `depth` levels below the first: counts
// its entries, or removes them and then the directory. A link met here, where
// the listing of its parent said otherwise (it was replaced meanwhile), is
// taken as a link and not entered.
static Status tree_visit(Arena *scratch, Str dir, i32 depth, TreeWalk *w, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    DirList list = {0};
    isize i;
    Status st = CX_OK;

    if (file_is_link(scratch, dir)) {
        if (!w->remove) return CX_OK;
        st = file_remove(scratch, dir);
        if (st != CX_OK) st = dir_remove(scratch, dir);
        return st == CX_OK ? st
                           : ERR(err, st, "cannot delete '%.*s': %s", (int)dir.len,
                                 (const char *)dir.ptr, status_name(st));
    }
    if (depth > DIR_TREE_DEPTH_MAX) {
        return ERR(err, CX_ERR_OVERFLOW, "'%.*s' is nested too deeply", (int)dir.len,
                   (const char *)dir.ptr);
    }
    st = dir_read(scratch, dir, &list, err);
    if (st == CX_OK && !w->remove) {
        w->count += list.len;
        w->capped = w->count > w->limit;
    }
    for (i = 0; st == CX_OK && i < list.len && !w->capped; i++) {
        Str child;
        st = path_join(scratch, dir, list.items[i].name, &child);
        if (st != CX_OK) break;
        if (list.items[i].is_dir) {
            st = tree_visit(scratch, child, depth + 1, w, err);
        } else if (w->remove) {
            st = file_remove(scratch, child);
            if (st != CX_OK && list.items[i].is_link) st = dir_remove(scratch, child);
            if (st != CX_OK) {
                st = ERR(err, st, "cannot delete '%.*s': %s", (int)child.len,
                         (const char *)child.ptr, status_name(st));
            }
        }
    }
    if (st == CX_OK && w->remove) {
        st = dir_remove(scratch, dir);
        if (st != CX_OK) {
            st = ERR(err, st, "cannot delete '%.*s': %s", (int)dir.len, (const char *)dir.ptr,
                     status_name(st));
        }
    }
    arena_rewind(mark);
    if (st != CX_OK && err && err->msg[0] == 0) {
        return ERR(err, st, "cannot go through '%.*s': %s", (int)dir.len, (const char *)dir.ptr,
                   status_name(st));
    }
    return st;
}

Status dir_count_all(Arena *scratch, Str path, isize limit, isize *out_count, bool *out_capped,
                     Err *err) {
    TreeWalk w = {false, 0, limit, false};
    Status st = tree_visit(scratch, path, 0, &w, err);
    *out_count = st == CX_OK ? w.count : 0;
    *out_capped = st == CX_OK && w.capped;
    return st;
}

Status dir_remove_all(Arena *scratch, Str path, Err *err) {
    TreeWalk w = {true, 0, 0, false};
    return tree_visit(scratch, path, 0, &w, err);
}
