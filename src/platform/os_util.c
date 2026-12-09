// The parts of platform/os.h that are the same on every platform, because
// they are built from the others.
#include "platform/os.h"

#include <uv.h>

#include "core/path.h"
#include "core/str.h"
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
