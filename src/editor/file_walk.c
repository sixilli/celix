#include "editor/file_walk.h"

#include "core/array.h"
#include "core/ignore.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "platform/file.h"

// Deeper than any real tree; a guard against one built to be endless.
#define FILE_WALK_MAX_DEPTH 64
#define IGNORE_FILE_MAX_BYTES MB(1)

typedef struct Walker {
    Arena *a;
    Arena *scratch;
    Str root;
    isize max_files;
    FileWalkStopFn stop;
    void *stop_user;
    IgnoreSet ignore;
    ARRAY_OF(Str) found; // grows in scratch; copied to `a` at the end
    bool truncated;
} Walker;

static int by_name(const void *a, const void *b, void *ctx) {
    const DirEntry *x = a, *y = b;
    isize n = x->name.len < y->name.len ? x->name.len : y->name.len;
    int c = n > 0 ? memcmp(x->name.ptr, y->name.ptr, (usize)n) : 0;
    (void)ctx;
    if (c != 0) return c;
    return x->name.len < y->name.len ? -1 : x->name.len > y->name.len;
}

// `rel` below the root, as a path that can be opened.
static Status full_path(Walker *w, Str rel, Str *out) {
    if (rel.len == 0) {
        *out = w->root;
        return CX_OK;
    }
    return path_join(w->scratch, w->root, rel, out);
}

// Adds the rules of the ignore file called `name` in directory `rel`, if
// there is one. An ignore file that cannot be read is as good as absent.
static Status add_ignore_file(Walker *w, Str rel, Str name) {
    Str child, path, text;
    TRY(rel.len > 0 ? path_join(w->scratch, rel, name, &child) : str_copy(w->scratch, name, &child));
    TRY(full_path(w, child, &path));
    if (file_read_all(w->scratch, path, (isize)IGNORE_FILE_MAX_BYTES, &text, NULL) != CX_OK) {
        return CX_OK;
    }
    return ignore_add(w->scratch, &w->ignore, rel, text);
}

// Everything allocated here stays in scratch until the walk is over: the
// ignore rules of a directory are in use for as long as anything below it
// is being visited.
static Status walk_dir(Walker *w, Str rel, int depth, Err *err) {
    isize rules_before = w->ignore.len, i;
    DirList list;
    Str path;
    Status st;

    if (w->stop && w->stop(w->stop_user)) return CX_ERR_CANCELLED;
    TRY(full_path(w, rel, &path));
    st = dir_read(w->scratch, path, &list, depth == 0 ? err : NULL);
    if (st != CX_OK) return depth == 0 || st == CX_ERR_OOM ? st : CX_OK;
    sort_array(list.items, list.len, sizeof list.items[0], by_name, NULL);

    for (i = 0; i < list.len; i++) {
        Str name = list.items[i].name;
        if (list.items[i].is_dir) continue;
        if (str_eq(name, S(".gitignore")) || str_eq(name, S(".ignore"))) {
            TRY(add_ignore_file(w, rel, name));
        }
    }
    for (i = 0; i < list.len && !w->truncated; i++) {
        const DirEntry *e = &list.items[i];
        Str child;
        if (e->name.len == 0 || e->name.ptr[0] == '.') continue; // hidden
        if (rel.len > 0) {
            Str with_slash;
            TRY(str_concat(w->scratch, rel, S("/"), &with_slash));
            TRY(str_concat(w->scratch, with_slash, e->name, &child));
        } else {
            child = e->name;
        }
        if (ignore_matches(&w->ignore, child, e->is_dir)) continue;
        if (e->is_dir) {
            if (depth + 1 < FILE_WALK_MAX_DEPTH) TRY(walk_dir(w, child, depth + 1, err));
            continue;
        }
        if (e->is_link) {
            // A link to a directory is not followed, and not a file either.
            Str target;
            DirList inside;
            ArenaMark mark = arena_mark(w->scratch);
            bool is_dir = full_path(w, child, &target) == CX_OK &&
                          dir_read(w->scratch, target, &inside, NULL) == CX_OK;
            arena_rewind(mark);
            if (is_dir) continue;
        }
        if (w->found.len == w->max_files) {
            w->truncated = true;
            break;
        }
        TRY(ARRAY_PUSH(w->scratch, &w->found, &child));
    }
    w->ignore.len = rules_before;
    return CX_OK;
}

Status file_walk(Arena *a, Arena *scratch, Str root, isize max_files, FileWalkStopFn stop,
                 void *stop_user, FileWalk *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Walker w = {0};
    Status st;
    isize i;

    ASSERT(a != scratch);
    *out = (FileWalk){0};
    w.a = a;
    w.scratch = scratch;
    w.root = root;
    w.max_files = max_files;
    w.stop = stop;
    w.stop_user = stop_user;
    st = walk_dir(&w, (Str){0}, 0, err);
    if (st == CX_OK && w.found.len > 0) {
        out->paths = ARENA_ARRAY(a, Str, w.found.len);
        if (!out->paths) st = CX_ERR_OOM;
        for (i = 0; st == CX_OK && i < w.found.len; i++) {
            st = str_copy(a, w.found.items[i], &out->paths[i]);
        }
        if (st == CX_OK) out->count = w.found.len;
    }
    if (st == CX_OK) out->truncated = w.truncated;
    arena_rewind(mark);
    if (st != CX_OK) {
        *out = (FileWalk){0};
        if (err && err->msg[0] == 0) {
            return ERR(err, st, "cannot list the files: %s", status_name(st));
        }
    }
    return st;
}
