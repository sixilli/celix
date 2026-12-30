// The parts of platform/os.h that are the same on every platform, because
// they are built from the others.
#include "platform/os.h"

#include "core/array.h"
#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"

#include <uv.h>

#include "platform/uv_status.h"

// The endings of the programs that can be started, as opposed to opened
// with something else (.vbs, .js, .py are in PATHEXT on many machines).
static bool can_start(Str ending) {
    return str_eq_ascii_case(ending, S(".exe")) || str_eq_ascii_case(ending, S(".com")) ||
           str_eq_ascii_case(ending, S(".cmd")) || str_eq_ascii_case(ending, S(".bat"));
}

// `name` + each ending in `endings` that can be started, in the directory
// `dir` (or where it stands, if `dir` is empty): the first that is there.
static Status find_in(Arena *a, Str dir, Str name, Str endings, Str *out) {
    Str ending;
    isize cursor = 0;
    while (path_list_next(endings, &cursor, &ending)) {
        ArenaMark mark = arena_mark(a);
        Str file, candidate;
        if (!can_start(ending)) continue;
        TRY(str_concat(a, name, ending, &file));
        TRY(dir.len > 0 ? path_join(a, dir, file, &candidate) : str_copy(a, file, &candidate));
        if (os_is_executable_file(a, candidate)) {
            *out = candidate;
            return CX_OK;
        }
        arena_rewind(mark);
    }
    return CX_ERR_NOT_FOUND;
}

Status os_find_command(Arena *a, Str name, Str *out) {
    Str endings = {0}, path_var = {0}, dir;
    isize cursor = 0;
    Status st;
    bool has_directory = path_base(name).len != name.len;

    *out = (Str){0};
    if (name.len == 0) return CX_ERR_NOT_FOUND;
    // Anywhere but Windows, or a name that has an ending of its own: as
    // given. (On Windows a file with no ending is no program.)
    if (!CX_BACKSLASH_IS_SEP || path_extension(name).len > 0) {
        if (!has_directory) {
            st = os_find_program(a, name, out);
        } else if (!os_is_executable_file(a, name)) {
            st = CX_ERR_NOT_FOUND;
        } else {
            st = str_copy(a, name, out);
        }
        if (st != CX_ERR_NOT_FOUND || !CX_BACKSLASH_IS_SEP) return st;
    }
    // Windows: as the command interpreter looks, a directory at a time,
    // and in each, the name with each ending that it may have, in the
    // user's order (PATHEXT), or the usual one.
    if (os_env_get(a, S("PATHEXT"), &endings) != CX_OK) endings = S(".COM;.EXE;.BAT;.CMD");
    if (has_directory) return find_in(a, (Str){0}, name, endings, out);
    if (os_env_get(a, S("PATH"), &path_var) != CX_OK) return CX_ERR_NOT_FOUND;
    while (path_list_next(path_var, &cursor, &dir)) {
        st = find_in(a, dir, name, endings, out);
        if (st != CX_ERR_NOT_FOUND) return st;
    }
    return CX_ERR_NOT_FOUND;
}

// Trims trailing directory separators from a PATH entry for deduplication,
// keeping a root ("/", "C:\") intact.
static Str trim_dir_sep(Str dir) {
    while (dir.len > 1 && path_is_sep(dir.ptr[dir.len - 1])) {
        if (CX_BACKSLASH_IS_SEP && dir.len == 3 && dir.ptr[1] == ':') break;
        dir.len--;
    }
    return dir;
}

static bool same_path_name(Str a, Str b) {
    return CX_BACKSLASH_IS_SEP ? str_eq_ascii_case(a, b) : str_eq(a, b);
}

typedef ARRAY_OF(Str) DirArray;

// One unique bare command being sought by os_find_commands.
typedef struct FindTarget {
    Str name;
    isize index;  // index into caller's `out`
    bool has_ext; // Windows: name already has an extension
    bool done;    // exact match found (or bare Windows match found)
    Str fallback; // Windows `has_ext`: first PATHEXT match in perm, if any
} FindTarget;

Status os_find_commands(Arena *perm, Arena *scratch, const Str *names, isize count, Str *out) {
    ArenaMark mark;
    FindTarget *targets;
    isize *same_as;
    isize target_count = 0, remaining = 0, i;
    Str path_var = {0}, endings_var = {0}, endings[8], dir;
    isize ending_count = 0, cursor = 0;
    DirArray seen = {0};
    Status st = CX_OK;

    ASSERT(perm != scratch);
    for (i = 0; i < count; i++) out[i] = (Str){0};
    if (count <= 0) return CX_OK;

    mark = arena_mark(scratch);
    targets = ARENA_ARRAY(scratch, FindTarget, count);
    same_as = ARENA_ARRAY(scratch, isize, count);
    if (!targets || !same_as) {
        arena_rewind(mark);
        return CX_ERR_OOM;
    }

    for (i = 0; i < count; i++) {
        Str name = names[i];
        isize k;
        same_as[i] = -1;
        if (name.len == 0) continue;
        for (k = 0; k < i; k++) {
            if (same_path_name(names[k], name)) {
                same_as[i] = k;
                break;
            }
        }
        if (same_as[i] >= 0) continue;
        if (path_base(name).len != name.len) {
            ArenaMark local = arena_mark(scratch);
            Str found = {0};
            st = os_find_command(scratch, name, &found);
            if (st == CX_OK) st = str_copy(perm, found, &out[i]);
            else if (st == CX_ERR_NOT_FOUND) st = CX_OK;
            arena_rewind(local);
            if (st != CX_OK) goto done;
            continue;
        }
        targets[target_count++] = (FindTarget){
            .name = name,
            .index = i,
            .has_ext = CX_BACKSLASH_IS_SEP && path_extension(name).len > 0,
        };
        remaining++;
    }
    if (remaining > 0) {
        if (CX_BACKSLASH_IS_SEP) {
            Str ending;
            isize ec = 0;
            if (os_env_get(scratch, S("PATHEXT"), &endings_var) != CX_OK) {
                endings_var = S(".COM;.EXE;.BAT;.CMD");
            }
            while (ending_count < (isize)ARRAY_COUNT(endings) &&
                   path_list_next(endings_var, &ec, &ending)) {
                if (can_start(ending)) endings[ending_count++] = ending;
            }
        }
        if (os_env_get(scratch, S("PATH"), &path_var) != CX_OK) remaining = 0;
    }

    while (remaining > 0 && path_list_next(path_var, &cursor, &dir)) {
        Str key = trim_dir_sep(dir);
        ArenaMark dir_mark;
        DirList list = {0};
        Status read_st;
        bool duplicate = false;
        isize k;

        if (key.len == 0) continue;
        for (k = 0; k < seen.len; k++) {
            if (same_path_name(seen.items[k], key)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        st = ARRAY_PUSH(scratch, &seen, &key);
        if (st != CX_OK) goto done;

        dir_mark = arena_mark(scratch);
        read_st = dir_read(scratch, dir, &list, NULL);
        if (read_st == CX_ERR_OOM) {
            st = CX_ERR_OOM;
            goto done;
        }
        if (read_st == CX_ERR_ACCESS) {
            // An execute-only directory cannot be listed, yet files inside
            // may still be reached by name.
            for (k = 0; k < target_count; k++) {
                FindTarget *t = &targets[k];
                Str cand = {0};
                if (t->done) continue;
                if (!CX_BACKSLASH_IS_SEP || t->has_ext) {
                    st = path_join(scratch, dir, t->name, &cand);
                    if (st != CX_OK) goto done;
                    if (os_is_executable_file(scratch, cand)) {
                        st = str_copy(perm, cand, &out[t->index]);
                        if (st != CX_OK) goto done;
                        t->done = true;
                        remaining--;
                        continue;
                    }
                }
                if (CX_BACKSLASH_IS_SEP && (!t->has_ext || t->fallback.len == 0)) {
                    Status fst = find_in(scratch, dir, t->name, endings_var, &cand);
                    if (fst == CX_OK) {
                        Str *dest = t->has_ext ? &t->fallback : &out[t->index];
                        st = str_copy(perm, cand, dest);
                        if (st != CX_OK) goto done;
                        if (!t->has_ext) {
                            t->done = true;
                            remaining--;
                        }
                    } else if (fst != CX_ERR_NOT_FOUND) {
                        st = fst;
                        goto done;
                    }
                }
            }
            arena_rewind(dir_mark);
            continue;
        }
        if (read_st != CX_OK) {
            arena_rewind(dir_mark);
            continue;
        }

        if (!CX_BACKSLASH_IS_SEP) {
            for (i = 0; i < list.len && remaining > 0; i++) {
                const DirEntry *e = &list.items[i];
                if (e->is_dir) continue;
                for (k = 0; k < target_count; k++) {
                    FindTarget *t = &targets[k];
                    Str cand;
                    if (t->done || e->name.len != t->name.len) continue;
                    if (memcmp(e->name.ptr, t->name.ptr, (usize)e->name.len) != 0) continue;
                    st = path_join(scratch, dir, e->name, &cand);
                    if (st != CX_OK) goto done;
                    if (os_is_executable_file(scratch, cand)) {
                        st = str_copy(perm, cand, &out[t->index]);
                        if (st != CX_OK) goto done;
                        t->done = true;
                        remaining--;
                    }
                    break;
                }
            }
        } else {
            isize *best_ext = ARENA_ARRAY(scratch, isize, target_count);
            Str *best_name = ARENA_ARRAY(scratch, Str, target_count);
            if (!best_ext || !best_name) {
                st = CX_ERR_OOM;
                goto done;
            }
            for (k = 0; k < target_count; k++) {
                best_ext[k] = ending_count;
                best_name[k] = (Str){0};
            }
            for (i = 0; i < list.len && remaining > 0; i++) {
                const DirEntry *e = &list.items[i];
                if (e->is_dir) continue;
                for (k = 0; k < target_count; k++) {
                    FindTarget *t = &targets[k];
                    if (t->done || e->name.len < t->name.len) continue;
                    if (str_ascii_lower(e->name.ptr[0]) != str_ascii_lower(t->name.ptr[0])) {
                        continue;
                    }
                    if (t->has_ext && e->name.len == t->name.len &&
                        str_eq_ascii_case(e->name, t->name)) {
                        Str cand;
                        st = path_join(scratch, dir, e->name, &cand);
                        if (st != CX_OK) goto done;
                        if (os_is_executable_file(scratch, cand)) {
                            st = str_copy(perm, cand, &out[t->index]);
                            if (st != CX_OK) goto done;
                            t->done = true;
                            remaining--;
                        }
                        continue;
                    }
                    if (e->name.len > t->name.len && e->name.ptr[t->name.len] == '.' &&
                        (!t->has_ext || t->fallback.len == 0) &&
                        str_eq_ascii_case((Str){e->name.ptr, t->name.len}, t->name)) {
                        Str suffix = {e->name.ptr + t->name.len, e->name.len - t->name.len};
                        isize p;
                        for (p = 0; p < best_ext[k]; p++) {
                            if (str_eq_ascii_case(suffix, endings[p])) {
                                Str cand;
                                st = path_join(scratch, dir, e->name, &cand);
                                if (st != CX_OK) goto done;
                                if (os_is_executable_file(scratch, cand)) {
                                    best_ext[k] = p;
                                    best_name[k] = e->name;
                                }
                                break;
                            }
                        }
                    }
                }
            }
            for (k = 0; k < target_count; k++) {
                FindTarget *t = &targets[k];
                if (t->done || best_name[k].len == 0) continue;
                if (!t->has_ext) {
                    st = path_join(perm, dir, best_name[k], &out[t->index]);
                    if (st != CX_OK) goto done;
                    t->done = true;
                    remaining--;
                } else if (t->fallback.len == 0) {
                    st = path_join(perm, dir, best_name[k], &t->fallback);
                    if (st != CX_OK) goto done;
                }
            }
        }
        arena_rewind(dir_mark);
    }

    for (i = 0; i < target_count; i++) {
        if (!targets[i].done && targets[i].fallback.len > 0) {
            out[targets[i].index] = targets[i].fallback;
        }
    }
    for (i = 0; i < count; i++) {
        if (same_as[i] >= 0) out[i] = out[same_as[i]];
    }

done:
    arena_rewind(mark);
    if (st != CX_OK) {
        for (i = 0; i < count; i++) out[i] = (Str){0};
    }
    return st;
}

Status os_find_program(Arena *a, Str name, Str *out) {
    Str path_var = {0}, dir;
    isize cursor = 0;

    *out = (Str){0};
    if (os_env_get(a, S("PATH"), &path_var) != CX_OK) return CX_ERR_NOT_FOUND;
    while (path_list_next(path_var, &cursor, &dir)) {
        ArenaMark mark = arena_mark(a);
        Str candidate;
        TRY(path_join(a, dir, name, &candidate));
        if (os_is_executable_file(a, candidate)) {
            *out = candidate;
            return CX_OK;
        }
        arena_rewind(mark);
    }
    return CX_ERR_NOT_FOUND;
}

Status os_env_set(Arena *scratch, Str name, Str value, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *cname = NULL, *cvalue = NULL;
    Status st = str_to_cstr(scratch, name, &cname);
    if (st == CX_OK) st = str_to_cstr(scratch, value, &cvalue);
    if (st == CX_OK) {
        st = uv_fail(err, uv_os_setenv(cname, cvalue), "cannot set an environment variable");
    } else {
        st = ERR(err, st, "cannot use that environment variable");
    }
    arena_rewind(mark);
    return st;
}

Status os_chdir(Arena *scratch, Str path, Err *err) {
    ArenaMark mark = arena_mark(scratch);
    char *text;
    Status st = str_to_cstr(scratch, path, &text);
    if (st != CX_OK) return ERR(err, st, "cannot use that directory name");
    st = uv_fail(err, uv_chdir(text), "cannot change directory");
    arena_rewind(mark);
    return st;
}

Status os_full_path(Arena *a, Str path, Str *out) {
    ArenaMark mark = arena_mark(a);
    Str cwd, joined;
    *out = (Str){0};
    if (path_is_absolute(path)) return path_normalize(a, path, out);
    TRY(os_cwd(a, &cwd));
    TRY(path_join(a, cwd, path, &joined));
    // The plain path is never longer than the joined one: written over it.
    TRY(path_normalize(a, joined, &joined));
    arena_rewind(mark);
    {
        u8 *p = arena_push(a, (usize)joined.len, 1);
        if (!p) return CX_ERR_OOM;
        memmove(p, joined.ptr, (usize)joined.len);
        *out = (Str){p, joined.len};
    }
    return CX_OK;
}
