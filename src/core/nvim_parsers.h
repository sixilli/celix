// nvim-treesitter's list of grammars: what its lua/nvim-treesitter/parsers.lua
// says of one, read as text. Only the plain shape of that file is understood:
//
//   zig = {
//     install_info = {
//       location = 'dir',
//       revision = '6479aa13...',
//       url = 'https://github.com/tree-sitter-grammars/tree-sitter-zig',
//       generate = true,
//     },
//   },
//
// It is a Lua file and is never run.
#ifndef CELIX_CORE_NVIM_PARSERS_H
#define CELIX_CORE_NVIM_PARSERS_H

#include "base/base.h"

// What the list says of one grammar. Each view is into the text read, and
// empty if the entry does not give it.
typedef struct NvimParser {
    Str url;      // the git repository
    Str revision; // the commit its queries are written for
    Str location; // the directory of the repository the grammar is in
    bool generate; // the repository holds no parser.c: it is made with tree-sitter generate
} NvimParser;

// Finds the entry of the grammar `name` in `text`, the contents of
// parsers.lua. False, with `*out` zeroed, if there is none or it gives no
// url or no revision.
bool nvim_parsers_find(Str text, Str name, NvimParser *out);

#endif
