// FileLoad: a large file read into its document in the background, a piece
// at a time, so that the editor goes on drawing and taking keys meanwhile.
//
// A file of FILE_LOAD_BACKGROUND_BYTES or more is opened with an empty text,
// and a job (platform/job.h) reads FILE_LOAD_STEP_BYTES of it at a time into
// rope nodes of the shared pool; each step's piece is handed to the document
// on the main thread, which asks for a frame and starts the next step. The
// worker has an arena of its own for its buffers and touches nothing else.
// Until the last piece the document is `partial`: it may be read, moved about
// in and searched, but not changed or saved. Memory stays that of the text
// itself and a few buffers: the file is never held whole a second time.
//
// The encoding comes out as document_load judges it (encoding_detect): the
// first bytes are sniffed, and each piece is checked or decoded as it comes.
// A file found not to be wholly in the encoding it was taken to be in is read
// again from its start in the next one encoding_detect would try (UTF-16 ->
// UTF-8 -> Windows-1252), the text shown so far being replaced.
//
// The document may close while its file is being read: the step going on is
// cancelled, and the record, which belongs to the editor and not to the
// document, is let go when the job has ended.
#ifndef CELIX_EDITOR_FILE_LOAD_H
#define CELIX_EDITOR_FILE_LOAD_H

#include "base/base.h"
#include "mem/pool.h"
#include "platform/file.h"

typedef struct Editor Editor;
typedef struct Document Document;
typedef struct FileLoad FileLoad;

// The size from which a file is read in the background.
#define FILE_LOAD_BACKGROUND_BYTES ((i64)MB(8))
// How much of the file is read synchronously before the first frame.
#define FILE_LOAD_PRIME_BYTES ((i64)KB(256))
// How much of the file one step reads before handing it over.
#define FILE_LOAD_STEP_BYTES ((i64)MB(4))

// What the editor keeps for all the files being read.
typedef struct FileLoads {
    Pool pool; // the records, in the editor's `perm`
    bool pool_ready;
    isize running; // steps on worker threads whose `done` has not run
} FileLoads;

// Makes `d`, freshly initialised, the document of the file at `path`, which
// `disk` describes, and has its text read in the background: at once if the
// editor has an event loop, else from file_load_resume. On failure `d` is
// as it was.
MUST_CHECK Status file_load_start(Editor *ed, Document *d, Str path, const FileStat *disk,
                                  Err *err);

// Starts reading the files that were opened before the editor had an event
// loop. What cannot be started is said in the message line, and the document
// keeps the empty text it has.
void file_load_resume(Editor *ed);

// Reads the first FILE_LOAD_PRIME_BYTES of `d->load` synchronously (before
// an event loop is attached) so the initial frame can show the top of a
// large file at once while the rest is read in the background later.
MUST_CHECK Status file_load_prime(Editor *ed, Document *d, Err *err);

// True while `load` still has an unfulfilled startup cursor target
// (file_load_goto) whose line has not yet arrived.
bool file_load_seeking(const FileLoad *load);

// The line file_load_goto takes for the file's last, as "go to last line"
// has it (text_last_line_start): known only when the file has ended.
#define FILE_LOAD_LAST_LINE ((isize)-1)

// Asks for the cursor of `d`, the document of `load`, to go to `line` and
// `column` (as editor_place_cursor) when that line has been read, or the file
// has ended. It does not if the selection of `d` has been changed by then
// from what it is now. A second call replaces the first; a `line` of 0 asks
// for nothing.
void file_load_goto(FileLoad *load, const Document *d, isize line, isize column);

// The document of `load` is going: the read is stopped, and nothing it
// brings back is looked at.
void file_load_cancel(FileLoad *load);

// How much of the file the document has been given, in percent, from 0 to 99.
i32 file_load_percent(const FileLoad *load);

// The lines the whole file will have, guessed from `lines`, those of what
// the document has been given so far, as if the rest were like it: for the
// width of the line numbers, which is not to change as the rest comes in.
// `lines` while nothing has come.
isize file_load_lines_expected(const FileLoad *load, isize lines);

#endif
