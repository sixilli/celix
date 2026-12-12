#include "editor/workspace.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"

// .git is a file, not a directory, in a worktree or a submodule.
static const Str MARKERS[] = {
    S_INIT(".git"), S_INIT(".hg"), S_INIT(".jj"), S_INIT(".svn"), S_INIT(".celix"),
};

static bool has_marker(Arena *scratch, Str dir) {
    ArenaMark mark = arena_mark(scratch);
    bool found = false;
    usize i;
    for (i = 0; i < ARRAY_COUNT(MARKERS) && !found; i++) {
        Str path;
        if (path_join(scratch, dir, MARKERS[i], &path) != CX_OK) break;
        found = dir_exists(scratch, path) || file_exists(scratch, path);
    }
    arena_rewind(mark);
    return found;
}

Status workspace_root(Arena *a, Arena *scratch, Str start, Str *out) {
    Str dir = start;
    *out = start;
    // Up one directory at a time, until there is no further up to go.
    while (dir.len > 0) {
        Str parent = path_dir(dir);
        if (has_marker(scratch, dir)) return str_copy(a, dir, out);
        if (parent.len >= dir.len) break;
        dir = parent;
    }
    return CX_OK;
}

Status workspace_config_path(Arena *a, Arena *scratch, Str start, Str *out) {
    Str root, dir;
    *out = (Str){0};
    TRY(workspace_root(a, scratch, start, &root));
    TRY(path_join(a, root, S(".celix"), &dir));
    return path_join(a, dir, S("config.toml"), out);
}
