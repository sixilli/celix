// Uri: the names a language server knows files by, to and from the paths
// the editor knows them by.
//
//   /home/me/a b.c          file:///home/me/a%20b.c
//   C:\src\main.c           file:///C:/src/main.c
//
// Only files are handled: a name of any other kind (untitled:, http:) is
// not a path.
#ifndef CELIX_LSP_URI_H
#define CELIX_LSP_URI_H

#include "base/base.h"
#include "mem/arena.h"

// The name of the file at `path`, which must be a full path, in `a`.
// CX_ERR_INVALID_ARG if it is not one.
MUST_CHECK Status lsp_uri_from_path(Arena *a, Str path, Str *out);

// The path of the file `uri` names, in `a`, with the separators the system
// uses. CX_ERR_UNSUPPORTED if it does not name a file on this machine;
// CX_ERR_INVALID_ARG if it is not well formed.
MUST_CHECK Status lsp_uri_to_path(Arena *a, Str uri, Str *out);

#endif
