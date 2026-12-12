// File style: what the .editorconfig files above a file say of how it is
// written (indentation, tab width, line ending, final newline, trailing
// whitespace, byte order mark), found when it is opened and kept in its
// document.
#ifndef CELIX_EDITOR_FILE_STYLE_H
#define CELIX_EDITOR_FILE_STYLE_H

#include "base/base.h"
#include "editor/document.h"
#include "mem/arena.h"

// Reads the .editorconfig files from the directory of the document's file
// upward, stopping after one that says `root = true` (and at 64 files), and
// applies what their sections say about the file's path to the document's
// `style_*` fields, its `bom` if it is in UTF-8 (`charset` speaks of nothing
// else), and, when it has no line break yet, its `line_ending` (a file that
// has one keeps it: it is not rewritten on open).
// `scratch` is left as it was found.
//
// Whatever can be read is applied. A file that cannot be read, or has lines
// that are not understood, makes the result the Status of the first such
// failure, with its message in `err`; a missing file is no failure.
MUST_CHECK Status file_style_apply(Document *d, Arena *scratch, Err *err);

#endif
