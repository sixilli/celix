// Recent files: the files opened lately, newest first, kept from one session
// to the next and chosen from a picker.
//
// Opening a file notes it in memory at once. The state file (`recent-files`
// in the data directory, one full path to a line) is read only when the list
// is first wanted, by the picker or the save at the end: what this session
// opened comes first, then what the file had. A missing file is an empty
// list, and a line that is not a full path is skipped. The list is written
// in one step (file_write_replacing) when the editor ends, and only if
// something was opened. Only the application points `dir` at the real data
// directory (recent_files_keep); an editor with no `dir` keeps the list in
// memory alone, which is what the tests get.
#ifndef CELIX_EDITOR_RECENT_FILES_H
#define CELIX_EDITOR_RECENT_FILES_H

#include "base/base.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;

// How many files are remembered, and the longest path that is (a longer one
// is not noted).
#define RECENT_FILES_MAX 50
#define RECENT_PATH_MAX 1024

typedef struct RecentEntry {
    isize len;
    u8 bytes[RECENT_PATH_MAX];
} RecentEntry;

typedef struct RecentFiles {
    RecentEntry *entries; // in the editor's permanent arena, made when first noted
    isize count;
    bool loaded; // the state file has been read into the list
    bool dirty;  // something was noted since the state file was read or written
    Str dir;     // the directory of the state file; empty to keep nothing
} RecentFiles;

// Keeps the list in the system's data directory (std_dir_get) from now on.
// Reads nothing. CX_ERR_NOT_FOUND if the system gives no place for it.
MUST_CHECK Status recent_files_keep(Editor *ed);

// Puts the file at `path` first in the list, relative to the working
// directory if it is not a full path. Reads nothing from disk.
MUST_CHECK Status recent_files_note(Editor *ed, Str path);

// Reads the state file into the list if that has not been done, then writes
// the list if it has changed. Nothing is done without `dir`.
MUST_CHECK Status recent_files_save(Editor *ed, Err *err);

// Opens a picker on the recent files that still exist, newest first;
// choosing one opens it.
MUST_CHECK Status recent_files_picker_open(const CommandContext *cc);

#endif
