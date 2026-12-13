// Undo log: a document's history (core/history) kept in a file, in the
// format of core/history_log, so that it is there again when the file is
// opened in a later session, and so that old revisions can leave memory
// (history_spill) and be read back when undo reaches them.
//
// Where: one log per file, in the `undo` directory of the state directory
// (STD_DIR_STATE; tests give their own), named by a hash of the file's full
// path. The log's root record holds that path, so a log is used only for the
// file it was written for.
//
// Writing. Nothing on the path of a key touches the disk: a commit only adds
// to the history in memory, which is the queue. undo_log_flush appends the
// revisions committed since it last ran, in one write; it runs for every
// buffer each UNDO_LOG_FLUSH_MS from the application's timer, after a save
// (with a record of the file as saved), and when a buffer is closed. A log
// is made only once its document has a revision to put in it. It runs on the
// main thread: what it writes is what was typed since the last tick, a few
// hundred bytes, appended to a file already there, which costs less than
// handing a job its own copy of the changes; and the history it reads is
// the main thread's, so a job would need that copy. When the history is
// dropped and started again (document_commit), the log is written anew in
// one step (file_write_replacing) at the next flush.
//
// Reading. undo_log_open, once, when a file is opened (the editor puts it
// off until after the first frame for the files opened before it). Only the
// metadata of each revision is kept: every revision read back is spilled,
// and its changes are read from the log when undo reaches it
// (undo_log_fetch, one seek and read per revision). A log is read whole, so
// it is bounded: revisions stop being added to a log at UNDO_LOG_MAX bytes,
// after which they stay in memory only, and a larger file is not read.
//
// Trust. A log is used only if its last "seen" record matches the file as
// it is now: its size, its time and a hash of its text. Otherwise (the file
// was changed by another program, or the log is not of this version) the
// log is put aside, renamed to its name with UNDO_LOG_ASIDE after it
// (replacing what was put aside before), and the caller is told. A log cut
// short or damaged keeps its whole records: the rest is dropped, and the
// file rewritten without it.
//
// Clean-up. When a session that wrote a log ends, logs and put-aside logs
// not written for UNDO_LOG_KEEP_DAYS are removed, and of the rest only the
// UNDO_LOG_FILES_MAX most recently written are kept.
//
// What it does not do: the position of the cursor is not kept; after a
// reopen, redo follows the newest branch from each revision; two sessions
// editing one file at once spoil each other's log (the next one to open it
// keeps what comes before the first clash).
#ifndef CELIX_EDITOR_UNDO_LOG_H
#define CELIX_EDITOR_UNDO_LOG_H

#include "base/base.h"
#include "core/array.h"
#include "core/history.h"
#include "core/rope.h"
#include "mem/arena.h"
#include "platform/file.h"

typedef struct Editor Editor;
typedef struct Document Document;

#define UNDO_LOG_MAX MB(64)
#define UNDO_LOG_FLUSH_MS 1000
#define UNDO_LOG_KEEP_DAYS 30
#define UNDO_LOG_FILES_MAX 256
#define UNDO_LOG_ASIDE ".aside"

// The undo log of one document. Zeroed is a document with no log.
typedef struct UndoLog {
    Str path; // the log, in `arena`; empty while there is none
    Str file; // the full path of the file it is of, in `arena`
    Arena arena;
    ArenaMark after_paths; // where `offsets` begin in `arena`
    // offsets.items[i]: where revision i's record begins in the log (the
    // root record for revision 0). Revisions [0, offsets.len) are in it.
    ARRAY_OF(i64) offsets;
    i64 size;    // bytes in the log
    isize drops; // the document's history_drops its revisions belong to
    bool started; // the log has its header and root record
    bool full;    // UNDO_LOG_MAX reached: no more revisions are added
    bool frozen;  // nothing more is written to it, but it is still read
    bool wanted;  // to be opened once the first frame is out (undo_log_attach)
    // A "seen" record waits to be written: the file was `seen_size` bytes
    // at `seen_mtime_ns`, with a text hashing to `seen_hash`, at revision
    // `seen_revision`.
    bool seen_due;
    isize seen_revision;
    isize seen_drops;
    i64 seen_size;
    i64 seen_mtime_ns;
    u64 seen_hash;
    // Write failures, for the editor to report: how many, the last, and how
    // many it has told of. A failed write freezes the log.
    isize problems;
    isize problems_told;
    Err problem;
} UndoLog;

// --- One document's log ----------------------------------------------------

// Opens the log of the file `file` (its path as the document has it) in
// `dir`, for a document whose text `text` was just read from that file, as
// `disk` says it stood, and whose history `h` is fresh (its arena holds it
// alone). If a log is there and may be trusted, the history is made anew in
// its arena from the log, its revisions spilled, and its current revision is
// the one whose text the file has: `*out_restored` is set. If one is there
// and may not be trusted, it is put aside and `*out_aside` set. Either way
// the log is ready to be written from then on. `drops` is the document's
// history_drops. Failures to read or put aside are returned, with `err`
// filled, and leave the document with no log.
MUST_CHECK Status undo_log_open(UndoLog *l, Arena *scratch, Str dir, Str file, History *h,
                                Rope text, const FileStat *disk, isize drops, i64 now_ms,
                                bool *out_restored, bool *out_aside, Err *err);

// Writes what the log lacks of `h`, whose drop count is `drops`: the
// revisions committed since the last flush, a "seen" record if one is due,
// or the whole history again if it was dropped and started since. A failure
// is kept in `problems` and `problem`, for whoever reports them, and
// freezes the log.
MUST_CHECK Status undo_log_flush(UndoLog *l, Arena *scratch, const History *h, isize drops,
                                 i64 now_ms);

// Notes that the file now stands as `disk` says, its text that of
// `revision` (of a history with drop count `drops`) and hashing to `hash`,
// for the next flush to write.
void undo_log_saw(UndoLog *l, isize revision, isize drops, const FileStat *disk, u64 hash);

// How many of the first revisions of a history with drop count `drops`
// are in the log, to be fetched back if spilled (history_spill's `stored`).
isize undo_log_stored(const UndoLog *l, isize drops);

// Reads back the revisions `fetch` lists (history_fetch_wanted) into it, in
// `a`. CX_ERR_INVALID_ARG if the log no longer holds them as written.
MUST_CHECK Status undo_log_fetch(UndoLog *l, Arena *a, HistoryFetch *fetch, Err *err);

// While `frozen`, nothing more is written to the log; it is still read. For
// a document whose file is now another.
void undo_log_freeze(UndoLog *l, bool frozen);

// Gives back the log's memory. Safe on a zeroed one.
void undo_log_destroy(UndoLog *l);

// --- The editor's logs -----------------------------------------------------

// Keeps the logs in the state directory from now on. Reads nothing.
// CX_ERR_NOT_FOUND if the system gives no place for it.
MUST_CHECK Status undo_log_keep(Editor *ed);

// Gives the document `d`, whose file was just read, its log, if the
// `undo-file` setting is on, logs are kept, and its history is still as the
// file left it. Before the first frame it is only marked, and opened by
// undo_log_attach_waiting. What went wrong, and a log put aside, are said.
void undo_log_attach(Editor *ed, Document *d);
// Opens the logs undo_log_attach marked.
void undo_log_attach_waiting(Editor *ed);

// Flushes every buffer's log: the application calls it every
// UNDO_LOG_FLUSH_MS. Says once what has gone wrong with any log, and
// returns whether it said anything.
bool undo_log_flush_all(Editor *ed);

// Removes old logs (see the top), if this session wrote one. Called as the
// editor ends.
void undo_log_clean(Editor *ed);

#endif
