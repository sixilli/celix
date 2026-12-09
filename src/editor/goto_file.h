// Go to file: opening the files that the selections name.
#ifndef CELIX_EDITOR_GOTO_FILE_H
#define CELIX_EDITOR_GOTO_FILE_H

#include "base/base.h"

typedef struct Editor Editor;

// Where each file opens: in the window being edited, or each in a new window
// split off it (editor_split) to its right or below it.
typedef enum GotoFileWhere { GOTO_FILE_HERE, GOTO_FILE_BESIDE, GOTO_FILE_BELOW } GotoFileWhere;

// Opens the file named by each selection: the selected text, without the
// blanks around it, taken as a path. A selection of one character stands for
// the run of path-like characters around it (path_around in core/path.h),
// so a cursor anywhere on a path will do. A path is looked for relative to
// the directory of the current buffer's file, then relative to the current
// directory; "~" is the home directory. Each file is a jump. A path that is
// not a file is named in the message line and opens nothing; so is a
// selection with no path in it.
MUST_CHECK Status goto_file_open(Editor *ed, GotoFileWhere where);

#endif
