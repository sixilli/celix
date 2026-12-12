// Key reference: the keys the editor starts with, written as Markdown.
#ifndef CELIX_EDITOR_KEY_REFERENCE_H
#define CELIX_EDITOR_KEY_REFERENCE_H

#include "base/base.h"
#include "core/strbuf.h"
#include "editor/editor.h"

// Writes to `out` a table of the key sequences bound in each keymap of `ed`,
// in key notation, with the command each runs and its documentation, and the
// name of each group of keys that leads to more. Keys kept for features still
// to come, and keys unbound on purpose, are left out. It is only the default
// keys if nothing was applied to `ed` since it was made. Uses `scratch` and
// leaves it as it found it. CX_ERR_OVERFLOW if more keys than a table can hold
// follow one prefix.
MUST_CHECK Status key_reference(const Editor *ed, Arena *scratch, StrBuf *out);

#endif
