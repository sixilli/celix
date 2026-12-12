// Workspace: the directory a project lives in, worked out from where the
// editor was started.
//
// It is the nearest directory, going up from the starting one, that holds
// a marker of a project's top: a version-control directory (.git, .hg,
// .jj, .svn) or a .celix directory put there to say so. With no marker
// anywhere above, the starting directory itself.
#ifndef CELIX_EDITOR_WORKSPACE_H
#define CELIX_EDITOR_WORKSPACE_H

#include "base/base.h"
#include "mem/arena.h"

// The workspace root for `start`, which must be a full path, in `a`
// (possibly `start` itself, not copied). Uses `scratch` and leaves it as
// it found it.
MUST_CHECK Status workspace_root(Arena *a, Arena *scratch, Str start, Str *out);

// The workspace's own configuration file for `start`: `.celix/config.toml`
// under its root (workspace_root), which may not exist. In `a`.
MUST_CHECK Status workspace_config_path(Arena *a, Arena *scratch, Str start, Str *out);

#endif
