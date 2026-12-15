// Undo log: a document's history (core/history) kept in a file, in the
// format of core/history_log, so that it is there again when the file is
// opened in a later session, so that old revisions can leave memory
// (history_spill) and be read back when undo reaches them, and so that what
// a session did not live to save can be had again.
//
// Where: one log per file, in the `undo` directory of the state directory
// (STD_DIR_STATE; tests give their own), named by a hash of the file's full
// path. The log's root record holds that path, so a log is used only for the
// file it was written for.
//
// Writing. Nothing on the path of a key touches the disk: a commit only adds
// to the history in memory, which is the queue. undo_log_flush appends the
// revisions committed since it last ran, in one write, and has the system
// put them on the disk (file_flush); it runs for every buffer each
// UNDO_LOG_FLUSH_MS from the application's timer, after a save (with a
// record of the file as saved), and when a buffer is closed or the session
// ends. The write is the main thread's: what was typed since the last tick,
// a few hundred bytes, appended to a file already there, read from a
// history that is the main thread's. Putting it on the disk is what can
// take long, and on the timer's flush that is a job's (platform/job.h): the
// handle just written through is handed to it, to flush and close, and the
// main thread never uses that handle again. One such flush of a log is in
// flight at a time. A tick that writes while one is keeps its handle
// (`unsynced`), and that is handed over when the one in flight comes back,
// so what was written meanwhile is flushed next. So a session that dies
// loses at most the last UNDO_LOG_FLUSH_MS of its edits and what two flushes
// take. After a save, at a close and at the session's end the flush is made
// in place, before undo_log_flush returns.
//
// The first write. A log that is new, or whose history was dropped and
// started again (document_commit), is written whole in one step
// (file_write_replacing: a file beside it, flushed, then given its name),
// at the next flush. On the timer's flush that too is a job's, by the same
// record: it gets a copy of the bytes. Until it is back (`replacing`) the
// main thread writes nothing to the log, since an append would go to a file
// about to be replaced: the timer's flushes leave what is committed
// meanwhile in the history, where it waits as it does between any two
// ticks, and nothing counts as stored (undo_log_stored), so that no
// revision is spilled to a file that is not there yet. A flush that must be
// made in place, and everything listed below that waits for a flush, waits
// for this first, or makes the write itself if no worker has begun it.
//
// Where the history stood. Each revision record says that its revision was
// current when made, and each "seen" record that the one it names was. When
// the history has been moved since by undo or redo, a flush that finds it
// at a revision other than the log's last word (`stood`) appends a
// "current" record. So a log's end says where its history stood, to within
// UNDO_LOG_FLUSH_MS. The record is not written to a full log, nor for a
// history that came back with a question about what a session left and has
// not been moved or added to since: a session that dies with the question
// unasked or unanswered, or after Cancel alone, leaves it for the next.
//
// Versions. A log of version 1 (no "current" records) is opened and read as
// one of version 2 is, and appended to as it is for as long as nothing but
// revisions and "seen" records go to it. The first flush that has a
// "current" record for it writes the whole log again with the header of
// version 2, in place (file_write_replacing, so that the log is the old or
// the new and never part of each). A new log is of version 2. A celix that
// knows version 1 only takes a version-2 log for one it may not trust: it
// reads nothing of it, renames it to its name with UNDO_LOG_ASIDE after it
// (over whatever it had put aside for that file before), says that the
// file's history was put aside, and starts a version-1 log. The history is
// then in the put-aside file, whole, and no celix reads that file by
// itself: to have it back, end the session, rename the put-aside file over
// the log and open the file, unchanged, in a celix that knows version 2.
//
// A flush in flight and the log's file. Writing to a file through one handle
// while another thread flushes it through another is sound on every system:
// write and fsync (POSIX), WriteFile and FlushFileBuffers (Windows) may be
// called from any thread, each on its own handle here, and the system orders
// them on the file; a write that races a flush is covered by it or by the
// next. What cannot be done under a flush is to rename the log or put
// another file in its place: Windows refuses both while a handle is open
// that does not share that. So whatever does those (a log put aside,
// written anew, left for another name, or closed) first waits for the flush
// in flight, by a mutex the flusher holds while it flushes, or makes the
// flush itself if no worker has begun it. That wait is the main thread's,
// for as long as the rest of one flush takes, and only there. After it the
// job's result, when it comes, finds its log gone and touches nothing.
//
// One writer. A log has a lock file beside it (its name with UNDO_LOG_LOCK
// after it; platform/file.h, "Lock files"), taken when the log is opened and
// held until the buffer is closed or the session ends. A second session
// that opens the same file finds the lock held: it reads and writes no log,
// says so once, and keeps that buffer's history in memory only, for as long
// as the buffer lives. Staleness is the system's to tell, not a guess from
// a process id or an age: the hold ends with the process that has it,
// however it ends, so a dead session's lock is free to take at once, and
// its lock file, still there, says that the session did not close the log.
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
// (replacing what was put aside before), and the caller is told: its
// changes cannot be applied to another text. A log cut short or damaged
// keeps its whole records: the rest is dropped, and the file rewritten
// without it.
//
// The cursor. Each revision's record holds the selections before and after
// its change. A history that comes back puts the selection where the
// change that made the file's text left it, if the document's is still at
// the start of the text, where reading the file put it; undo, redo and a
// replay put it where each change they pass had it.
//
// What a session left unsaved. A "seen" record is written where it falls in
// the order things happened: before the revisions made after the file was
// seen so. So the revisions after a log's last "seen" record are what was
// done to the file after it was last saved. They always come back with the
// history, after its current revision, to be redone. When the session that
// wrote the log did not close it (its lock file was left: it died, or was
// told to end from outside with the buffer unsaved) and its history stood
// at another revision than the one the file holds, the user is asked once,
// by a dialog when the buffer is the one being edited in normal mode (as
// for a file changed on disk): to replay what lies between (`:revision N`,
// which goes to the revision that history stood at, on the branch it was
// on, undoing saved steps if that session had, and leaves the buffer
// modified with the whole history to undo through), or to put the log
// aside (`:undo-log-aside`: the history starts again from the text as it
// is, and the log is renamed as an untrusted one is); Cancel leaves them to
// be redone. The question counts the steps of that way, undone and redone.
// A version-1 log does not say where its history stood: it is taken to
// have stood at its newest revision. The question is dropped unasked if
// the history is moved or added to first. A session that ended by the
// user's word (`:q!`) closes its logs, and what it did not save is not
// asked about: it was discarded knowingly, and can still be redone.
//
// Beside the recovery files (editor/recovery.h), which hold the whole text
// of an unsaved buffer as it was when a session was told to end or failed
// an assertion. Both can exist for one file; they are told of in one place,
// undo_log_attach, and by one prompt: when the log has edits to offer, its
// dialog is the prompt and names the recovery file in its question; when it
// has none, the message line names the recovery file, as it always did.
// Neither is ever removed or read on the user's behalf: the recovery file
// is the text at the very end, the log is the way there by steps up to the
// last flush, and which to take is the user's choice.
//
// Another name. When a document is saved under a name its log is not of
// (`:w name`, or a first save of a new file), or its file is given another
// name (`:move`, a rename in the explorer), undo_log_follow gives it the
// log of that name: its own lock, and the records of the log it had, copied
// with the new path in the root record, so that the history, spilled
// revisions and all, goes with the document. The log of the old name stays
// as it was for the old file, and is let go; if the file itself was given
// the new name, there is no old file, and its log is removed. Whatever log
// the new name had is replaced, as its file was.
//
// Clean-up. When a session that wrote a log ends, logs and put-aside logs
// not written for UNDO_LOG_KEEP_DAYS are removed, and of the rest only the
// UNDO_LOG_FILES_MAX most recently written are kept. A lock file that old
// goes too, if nobody holds it.
//
// What it does not do: after a reopen, redo follows the newest branch from
// each revision but those a replay passed; a full log does not learn where
// its history is moved to afterwards.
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
typedef struct Loop Loop;
typedef struct UndoLogSync UndoLogSync; // a flush on a worker thread

#define UNDO_LOG_MAX MB(64)
#define UNDO_LOG_FLUSH_MS 1000
#define UNDO_LOG_KEEP_DAYS 30
#define UNDO_LOG_FILES_MAX 256
#define UNDO_LOG_ASIDE ".aside"
#define UNDO_LOG_LOCK ".lock"

// The undo log of one document. Zeroed, or with only `busy` set, is a
// document with no log.
typedef struct UndoLog {
    Str path;      // the log, in `arena`; empty while there is none
    Str file;      // the full path of the file it is of, in `arena`
    Str lock_path; // its lock file, in `arena`
    File lock;     // held while there is a log
    Arena arena;
    ArenaMark after_paths; // where `offsets` begin in `arena`
    // offsets.items[i]: where revision i's record begins in the log (the
    // root record for revision 0). Revisions [0, offsets.len) are in it.
    ARRAY_OF(i64) offsets;
    i64 size;    // bytes in the log
    isize drops; // the document's history_drops its revisions belong to
    bool started; // the log has its header and root record
    bool full;    // UNDO_LOG_MAX reached: no more revisions are added
    // The log's first write is a job's and not back yet (see "The first
    // write" at the top).
    bool replacing;
    i32 version; // of the log's file (core/history_log), once started
    isize stood; // the revision the log's records say the history stood at
    // Nothing more is written to it, but it is still read: a write failed,
    // or the document's file is now another whose log could not be had.
    bool frozen;
    bool wanted; // to be opened once the first frame is out (undo_log_attach)
    // The log wanted is held by another session, which has been said.
    bool busy;
    // What a session that did not close the log left unsaved, still to be
    // asked about: how many steps of undo and redo lie between the revision
    // the file holds and the one that session's history stood at, and that
    // revision. 0 steps when there is nothing to ask, or the history has
    // been moved or added to since: until then the log is left saying where
    // that session stood, asked (`left_asked`) or not.
    isize left_edits;
    isize left_revision;
    bool left_asked;
    // A "seen" record waits to be written: the file was `seen_size` bytes
    // at `seen_mtime_ns`, with a text hashing to `seen_hash`, at revision
    // `seen_revision`, when the history had `seen_made` revisions.
    // The flush in flight, if any, and the handle that has written to the
    // log since it began, open if anything has: flushed when that one ends.
    UndoLogSync *sync;
    File unsynced;
    bool seen_due;
    isize seen_revision;
    isize seen_made;
    isize seen_drops;
    i64 seen_size;
    i64 seen_mtime_ns;
    u64 seen_hash;
    // Failures, for the editor to report: how many, the last, and how many
    // it has told of. A failed write freezes the log.
    isize problems;
    isize problems_told;
    Err problem;
} UndoLog;

// What undo_log_open found.
typedef enum UndoLogFound {
    UNDO_LOG_FOUND_NONE,     // no log, or an empty one: one is ready to be written
    UNDO_LOG_FOUND_RESTORED, // the history is back from the log
    UNDO_LOG_FOUND_ASIDE,    // a log that may not be trusted, now put aside
    UNDO_LOG_FOUND_BUSY      // another session holds it: the document has no log
} UndoLogFound;

// --- One document's log ----------------------------------------------------

// Opens the log of the file `file` (its path as the document has it) in
// `dir`, which is made if missing, for a document whose text `text` was just
// read from that file, as `disk` says it stood, and whose history `h` is
// fresh (its arena holds it alone), and takes its lock. `*out` says what was
// there. If a log may be trusted, the history is made anew in its arena from
// the log, its revisions spilled, and its current revision is the one whose
// text the file has; where an unclosed session's history stood, if not
// there, is noted in `left_edits` and `left_revision`. If one may not be
// trusted, it is put aside. Either way the
// log is ready to be written from then on. If another session holds the
// lock, nothing is read, and the document has no log. `drops` is the
// document's history_drops. Failures to lock, read or put aside are
// returned, with `err` filled, and leave the document with no log.
MUST_CHECK Status undo_log_open(UndoLog *l, Arena *scratch, Str dir, Str file, History *h,
                                Rope text, const FileStat *disk, isize drops, i64 now_ms,
                                UndoLogFound *out, Err *err);

// Makes the log be that of `file`, which the document, whose history has
// drop count `drops`, was just written to, or, with `moved`, which the
// document's file was just renamed to: nothing if it is already, and
// otherwise as "Another name" at the top says. A "seen" record that waits
// goes with it. A document whose log another session held when it was
// opened stays without one. On failure (CX_ERR_BUSY if another session
// holds the lock of `file`) the log it had is frozen, and the failure kept
// in `problems` and `problem`, once for a lock held.
MUST_CHECK Status undo_log_follow(UndoLog *l, Arena *scratch, Str dir, Str file, isize drops,
                                  bool moved);

// Writes what the log lacks of `h`, whose drop count is `drops`: the
// revisions committed since the last flush, a "seen" record if one is due,
// a "current" record if the history stands elsewhere than the log says, or
// the whole history again if it was dropped and started since; and has it
// put on the disk: by a job of `loop`, after this returns (see "Writing"
// and "The first write" at the top), or before it returns if `loop` is
// NULL, the job cannot be had, or a version-1 log is made one of version 2.
// With `loop`, nothing is done while the log's first write is in flight. A
// failure, the job's included once it is back, is kept in `problems` and
// `problem`, for whoever reports them, and freezes the log.
MUST_CHECK Status undo_log_flush(UndoLog *l, Arena *scratch, const History *h, isize drops,
                                 i64 now_ms, Loop *loop);

// Notes that the file now stands as `disk` says, its text that of
// `revision` (of a history with drop count `drops`, which had `made`
// revisions when the file was seen so) and hashing to `hash`, for the next
// flush to write.
void undo_log_saw(UndoLog *l, isize revision, isize made, isize drops, const FileStat *disk,
                  u64 hash);

// How many of the first revisions of a history with drop count `drops`
// are in the log, to be fetched back if spilled (history_spill's `stored`):
// none while the log's first write is in flight.
isize undo_log_stored(const UndoLog *l, isize drops);

// Reads back the revisions `fetch` lists (history_fetch_wanted) into it, in
// `a`. CX_ERR_INVALID_ARG if the log no longer holds them as written.
MUST_CHECK Status undo_log_fetch(UndoLog *l, Arena *a, HistoryFetch *fetch, Err *err);

// Puts the log's file aside (see "Trust" at the top) and forgets what it
// held, so that the next flush starts it again. For a log whose history the
// caller is done with. Waits for a flush in flight. On failure the log is
// as it was.
MUST_CHECK Status undo_log_put_aside(UndoLog *l, Arena *scratch, Err *err);

// Gives back the log's lock, removing the lock file, and its memory, after
// waiting for a flush in flight. Safe on a zeroed one.
void undo_log_destroy(UndoLog *l);

// --- The editor's logs -----------------------------------------------------

// Keeps the logs in the state directory from now on, for the buffers there
// are as for those to come. Reads nothing. CX_ERR_NOT_FOUND if the system
// gives no place for it.
MUST_CHECK Status undo_log_keep(Editor *ed);

// Says what earlier sessions left for the document `d`, whose file was just
// read (or is new), and gives it its log, if the `undo-file` setting is on,
// logs are kept, and its history is still as the file left it. Before the
// first frame the document is only marked, and undo_log_attach_waiting does
// the rest. What went wrong, a log put aside, and a log another session
// holds are said. Unsaved edits a session left in the log are asked about
// if `d` is the document being edited, and by undo_log_flush_all once it
// is; failing those, a recovery file beside the file is named on the
// message line (see the top). Nothing is done for a document still being
// read in the background, which is attached when the reading ends.
void undo_log_attach(Editor *ed, Document *d);
// Does what undo_log_attach put off, and asks for a frame if there was any.
void undo_log_attach_waiting(Editor *ed);

// Flushes every buffer's log, putting it on the disk in the background if
// the editor has a loop: the application calls it every UNDO_LOG_FLUSH_MS.
// Says once what has gone wrong with any log, asks about
// what a session left for the buffer being edited if that is still to be
// asked, and returns whether it said or asked anything.
bool undo_log_flush_all(Editor *ed);

// The typed command `undo-log-aside`: starts the history of `d` again from
// its text as it is, and puts its log aside. Says what it did, or why not.
MUST_CHECK Status undo_log_set_aside(Editor *ed, Document *d);

// The session is ending: every buffer's log is flushed, in place, and let go, and old
// logs are removed (see the top) if this session wrote one. `asked` says
// that the user asked for the end; without it (a request from outside), the
// lock file of each buffer with unsaved changes is left as a dead session
// leaves it, so that the next session to open the file asks about them. The
// buffers have no logs afterwards.
void undo_log_end(Editor *ed, bool asked);

#endif
