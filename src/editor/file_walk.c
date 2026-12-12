#include "editor/file_walk.h"

#include "core/array.h"
#include "core/gitconfig.h"
#include "core/ignore.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

// Deeper than any real tree; a guard against one built to be endless.
#define FILE_WALK_MAX_DEPTH 64
#define IGNORE_FILE_MAX_BYTES MB(1)

// A directory being read: its entries, and how far through them the walk is.
typedef struct WalkFrame {
    Str rel;
    DirList list;
    isize at;
    isize rules_before;
    int depth;
} WalkFrame;

struct FileWalker {
    Arena *scratch;
    Str root;
    Str prefix; // the root's path below the top of its repository, '/' between steps; "" if none
    isize max_files;
    isize total; // files found so far, over all batches
    bool show_hidden;
    FileWalkStopFn stop;
    void *stop_user;
    IgnoreSet ignore;
    ARRAY_OF(WalkFrame) stack; // the directories being walked, outermost first
    ARRAY_OF(Str) found;       // this batch, in scratch
    bool truncated;
};

typedef struct FileWalker Walker;

static int by_name(const void *a, const void *b, void *ctx) {
    const DirEntry *x = a, *y = b;
    (void)ctx;
    return str_compare(x->name, y->name);
}

// `rel` below the root, as a path that can be opened.
static Status full_path(Walker *w, Str rel, Str *out) {
    if (rel.len == 0) {
        *out = w->root;
        return CX_OK;
    }
    return path_join(w->scratch, w->root, rel, out);
}

// `rel` below the root as a path from the top of the repository, which is
// what the rules are written against; `rel` itself when the root is the top.
static Status top_path(Walker *w, Str rel, Str *out) {
    Str parts[2] = {w->prefix, rel};
    if (w->prefix.len == 0 || rel.len == 0) {
        *out = rel.len == 0 ? w->prefix : rel;
        return CX_OK;
    }
    return str_join(w->scratch, parts, 2, S("/"), out);
}

// Adds the rules in the file at `path`, as for the directory `base` (from
// the top of the repository). A file that cannot be read is as good as
// absent.
static Status add_rules_from(Walker *w, Str path, Str base) {
    Str text;
    if (file_read_all(w->scratch, path, (isize)IGNORE_FILE_MAX_BYTES, &text, NULL) != CX_OK) {
        return CX_OK;
    }
    return ignore_add(w->scratch, &w->ignore, base, text);
}

// Adds the rules of the ignore file called `name` in directory `rel`, if
// there is one.
static Status add_ignore_file(Walker *w, Str rel, Str name) {
    Str child, path, base;
    TRY(rel.len > 0 ? path_join(w->scratch, rel, name, &child) : str_copy(w->scratch, name, &child));
    TRY(full_path(w, child, &path));
    TRY(top_path(w, rel, &base));
    return add_rules_from(w, path, base);
}

// Adds the rules that apply to the root from outside it, as git and
// ripgrep see them inside a repository: the user's global excludes file
// (the `core.excludesFile` of the user's configuration, `git/config` under
// `$XDG_CONFIG_HOME` or `~/.config` and `~/.gitconfig`, or of the
// repository's `.git/config`, the last one given counting, a relative one
// taken from the top of the repository; else
// `git/ignore` under the same place), `.git/info/exclude` (when
// `.git` is a directory, which it is not in a linked worktree), and the
// `.gitignore` and `.ignore` files of the directories from the top of the
// repository down to the root's parent. Sets `prefix`. Does nothing where
// no `.git` is found above the root. A rule that ignores the root itself
// is not applied.
static Status add_outer_rules(Walker *w) {
    static const Str names[] = {S_INIT(".gitignore"), S_INIT(".ignore")};
    Str dir = w->root, top = {0}, rel, path, base;
    Str home = {0}, config_home = {0}, excludes = {0};
    Str parts[2];
    bool excludes_set = false;
    u8 *prefix;
    isize i, j;

    if (!path_is_absolute(dir)) {
        Str cwd;
        TRY(os_cwd(w->scratch, &cwd));
        TRY(path_join(w->scratch, cwd, dir, &dir));
    }
    TRY(path_normalize(w->scratch, dir, &dir));
    for (path = dir; path.len > 0 && top.len == 0;) {
        Str parent = path_dir(path);
        TRY(path_join(w->scratch, path, S(".git"), &base));
        if (dir_exists(w->scratch, base) || file_exists(w->scratch, base)) top = path;
        if (parent.len >= path.len) break;
        path = parent;
    }
    if (top.len == 0) return CX_OK;

    if (!path_relative(dir, top, &rel)) return CX_OK;
    if (rel.len == 1 && rel.ptr[0] == '.') rel.len = 0;
    prefix = arena_push(w->scratch, (usize)rel.len + 1, 1);
    if (!prefix) return CX_ERR_OOM;
    for (i = 0; i < rel.len; i++) prefix[i] = path_is_sep(rel.ptr[i]) ? '/' : rel.ptr[i];
    w->prefix = (Str){prefix, rel.len};

    if (os_home_dir(w->scratch, &home) != CX_OK) home = (Str){0};
    if (os_env_get(w->scratch, S("XDG_CONFIG_HOME"), &config_home) != CX_OK ||
        config_home.len == 0) {
        config_home = (Str){0};
        if (home.len > 0) TRY(path_join(w->scratch, home, S(".config"), &config_home));
    }
    {
        // The configuration files, the one with most say last: the user's
        // two places, then the repository's own.
        Str files[3] = {{0}, {0}, {0}};
        isize n;
        if (config_home.len > 0) TRY(path_join(w->scratch, config_home, S("git/config"), &files[0]));
        if (home.len > 0) TRY(path_join(w->scratch, home, S(".gitconfig"), &files[1]));
        TRY(path_join(w->scratch, top, S(".git/config"), &files[2]));
        for (n = 0; n < 3; n++) {
            Str text = {0}, value = {0};
            bool found = false;
            if (files[n].len == 0 ||
                file_read_all(w->scratch, files[n], (isize)IGNORE_FILE_MAX_BYTES, &text, NULL) !=
                    CX_OK) {
                continue;
            }
            TRY(gitconfig_excludes_file(w->scratch, text, &value, &found));
            if (found) {
                excludes = value;
                excludes_set = true;
            }
        }
    }
    if (excludes_set) {
        TRY(path_expand_home(w->scratch, excludes, home, &excludes));
        if (!path_is_absolute(excludes)) TRY(path_join(w->scratch, top, excludes, &excludes));
        TRY(add_rules_from(w, excludes, (Str){0}));
    } else if (config_home.len > 0) {
        TRY(path_join(w->scratch, config_home, S("git/ignore"), &path));
        TRY(add_rules_from(w, path, (Str){0}));
    }
    TRY(path_join(w->scratch, top, S(".git/info/exclude"), &path));
    TRY(add_rules_from(w, path, (Str){0}));

    for (i = 0; i < w->prefix.len; i++) {
        if (i > 0 && prefix[i] != '/') continue;
        base = (Str){prefix, i};
        parts[0] = top;
        parts[1] = base;
        TRY(i > 0 ? str_join(w->scratch, parts, 2, S("/"), &path) : str_copy(w->scratch, top, &path));
        for (j = 0; j < (isize)ARRAY_COUNT(names); j++) {
            Str file;
            TRY(path_join(w->scratch, path, names[j], &file));
            TRY(add_rules_from(w, file, base));
        }
    }
    return CX_OK;
}

// Reads directory `rel` and makes it the innermost on the stack, with the
// rules of its ignore files added. A directory that cannot be read is
// passed over, unless it is the root.
static Status walk_enter(Walker *w, Str rel, int depth, Err *err) {
    WalkFrame f = {0};
    Str path;
    Status st;
    isize i;

    if (w->stop && w->stop(w->stop_user)) return CX_ERR_CANCELLED;
    TRY(full_path(w, rel, &path));
    st = dir_read(w->scratch, path, &f.list, depth == 0 ? err : NULL);
    if (st != CX_OK) return depth == 0 || st == CX_ERR_OOM ? st : CX_OK;
    sort_array(f.list.items, f.list.len, sizeof f.list.items[0], by_name, NULL);
    f.rel = rel;
    f.depth = depth;
    f.rules_before = w->ignore.len;
    for (i = 0; i < f.list.len; i++) {
        Str name = f.list.items[i].name;
        if (f.list.items[i].is_dir) continue;
        if (str_eq(name, S(".gitignore")) || str_eq(name, S(".ignore"))) {
            TRY(add_ignore_file(w, rel, name));
        }
    }
    return ARRAY_PUSH(w->scratch, &w->stack, &f);
}

Status file_walker_begin(Arena *scratch, Str root, isize max_files, bool show_hidden,
                         FileWalkStopFn stop, void *stop_user, FileWalker **out, Err *err) {
    Walker *w = ARENA_NEW(scratch, Walker);
    Status st;

    *out = NULL;
    if (!w) return ERR(err, CX_ERR_OOM, "cannot list the files: out of memory");
    w->scratch = scratch;
    w->max_files = max_files;
    w->show_hidden = show_hidden;
    w->stop = stop;
    w->stop_user = stop_user;
    st = str_copy(scratch, root, &w->root);
    if (st == CX_OK) st = add_outer_rules(w);
    if (st == CX_OK) st = walk_enter(w, (Str){0}, 0, err);
    if (st != CX_OK) {
        return err && err->msg[0] == 0 ? ERR(err, st, "cannot list the files: %s", status_name(st))
                                       : st;
    }
    *out = w;
    return CX_OK;
}

Status file_walker_next(FileWalker *w, Arena *a, isize max_batch, FileWalk *out, bool *out_done,
                        Err *err) {
    Status st = CX_OK;
    isize i;

    ASSERT(a != w->scratch);
    *out = (FileWalk){0};
    *out_done = false;
    w->found.len = 0;
    while (w->stack.len > 0 && !w->truncated && (max_batch == 0 || w->found.len < max_batch)) {
        WalkFrame *f = &w->stack.items[w->stack.len - 1];
        const DirEntry *e;
        Str child, from_top = {0};
        int depth = f->depth;

        if (f->at >= f->list.len) {
            w->ignore.len = f->rules_before;
            w->stack.len--;
            continue;
        }
        e = &f->list.items[f->at++];
        if (e->name.len == 0) continue;
        if (e->name.ptr[0] == '.' && (!w->show_hidden || str_eq(e->name, S(".git")))) continue;
        if (f->rel.len > 0) {
            Str parts[2] = {f->rel, e->name};
            st = str_join(w->scratch, parts, 2, S("/"), &child);
        } else {
            child = e->name;
        }
        if (st == CX_OK) st = top_path(w, child, &from_top);
        if (st != CX_OK) break;
        if (ignore_matches(&w->ignore, from_top, e->is_dir)) continue;
        if (e->is_dir) {
            if (depth + 1 < FILE_WALK_MAX_DEPTH) st = walk_enter(w, child, depth + 1, err);
            if (st != CX_OK) break;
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
        if (w->max_files > 0 && w->total == w->max_files) {
            w->truncated = true;
            break;
        }
        st = ARRAY_PUSH(w->scratch, &w->found, &child);
        if (st != CX_OK) break;
        w->total++;
    }
    if (st == CX_ERR_OOM) {
        w->truncated = true;
        st = CX_OK;
    }
    if (st == CX_OK && w->found.len > 0) {
        out->paths = ARENA_ARRAY(a, Str, w->found.len);
        if (!out->paths) st = CX_ERR_OOM;
        for (i = 0; st == CX_OK && i < w->found.len; i++) {
            st = str_copy(a, w->found.items[i], &out->paths[i]);
        }
        if (st == CX_OK) out->count = w->found.len;
    }
    if (st != CX_OK) {
        *out = (FileWalk){0};
        return err && err->msg[0] == 0 ? ERR(err, st, "cannot list the files: %s", status_name(st))
                                       : st;
    }
    *out_done = w->stack.len == 0 || w->truncated;
    out->truncated = w->truncated;
    return CX_OK;
}

Status file_walk(Arena *a, Arena *scratch, Str root, isize max_files, bool show_hidden,
                 FileWalkStopFn stop, void *stop_user, FileWalk *out, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    FileWalker *w;
    bool done;
    Status st;

    ASSERT(a != scratch);
    *out = (FileWalk){0};
    st = file_walker_begin(scratch, root, max_files, show_hidden, stop, stop_user, &w, err);
    if (st == CX_OK) st = file_walker_next(w, a, 0, out, &done, err);
    arena_rewind(mark);
    return st;
}

Status file_walk_dir(Arena *a, Arena *scratch, Str root, Str rel, bool show_hidden, DirList *out,
                     Err *err) {
    ArenaMark mark = arena_mark(scratch);
    Walker w = {0};
    Str path = {0};
    isize i, kept = 0;
    Status st;

    ASSERT(a != scratch);
    *out = (DirList){0};
    w.scratch = scratch;
    w.root = root;
    st = add_outer_rules(&w);
    // The ignore files of the root and of each directory down to `rel`.
    for (i = 0; st == CX_OK && i <= rel.len; i++) {
        Str step = {rel.ptr, i};
        if (i > 0 && i < rel.len && rel.ptr[i] != '/') continue;
        st = add_ignore_file(&w, step, S(".gitignore"));
        if (st == CX_OK) st = add_ignore_file(&w, step, S(".ignore"));
    }
    if (st == CX_OK) st = full_path(&w, rel, &path);
    if (st == CX_OK) st = dir_read(a, path, out, err);
    for (i = 0; st == CX_OK && i < out->len; i++) {
        DirEntry e = out->items[i];
        Str child = e.name, from_top = {0};
        if (e.name.len == 0) continue;
        if (e.name.ptr[0] == '.' && (!show_hidden || str_eq(e.name, S(".git")))) continue;
        if (rel.len > 0) {
            Str parts[2] = {rel, e.name};
            st = str_join(scratch, parts, 2, S("/"), &child);
        }
        if (st == CX_OK) st = top_path(&w, child, &from_top);
        if (st == CX_OK && !ignore_matches(&w.ignore, from_top, e.is_dir)) out->items[kept++] = e;
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        *out = (DirList){0};
        return err && err->msg[0] == 0 ? ERR(err, st, "cannot list '%.*s': %s", (int)rel.len,
                                             (const char *)rel.ptr, status_name(st))
                                       : st;
    }
    out->len = kept;
    return CX_OK;
}
