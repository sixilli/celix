// Settings: what a language's `config` table in languages.toml says, as the
// JSON a language server is given: once at the start as its initialisation
// options, and later for each section it asks for. Also the allocator that
// lets JSON be built in an arena.
#ifndef CELIX_LSP_SETTINGS_H
#define CELIX_LSP_SETTINGS_H

#include <tomlc17.h>
#include <yyjson.h>

#include "base/base.h"
#include "mem/arena.h"

// An allocator for yyjson that hands out memory from `a` and frees nothing:
// whatever is made with it goes when the arena is reset.
yyjson_alc lsp_json_alc(Arena *a);

// The TOML table as the text of a JSON object, in `a`, laid over `base`
// (the text of a JSON object, or empty for none) key by key: a key that is
// an object in `base` and a table in `table` is laid over in the same way;
// any other key of `table` takes the place of what `base` had under it.
// Integers, floats, booleans, strings, arrays and tables become their JSON
// kind. `out` is empty on failure: CX_ERR_UNSUPPORTED if `table` holds what
// JSON has no value for (a date or time, infinity, not-a-number),
// CX_ERR_INVALID_ARG if `base` is not a JSON object, CX_ERR_OOM.
MUST_CHECK Status lsp_settings_from_toml(Arena *a, Str base, toml_datum_t table, Str *out);

// A copy, as a value of `doc`, of the part of `settings` (a JSON object, or
// NULL for none) that `section` names: a key, or keys joined by dots to go
// down through objects. JSON null if there is no such part; all of
// `settings` if `section` is empty. `out` is NULL on failure
// (CX_ERR_OOM).
MUST_CHECK Status lsp_settings_section(yyjson_mut_doc *doc, yyjson_val *settings, Str section,
                                       yyjson_mut_val **out);

#endif
