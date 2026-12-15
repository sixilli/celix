// History log: the bytes of an undo log, the file in which a document's
// history (core/history) is kept from one session to the next. Records in,
// bytes out; bytes in, records out. Reading and writing the file is the
// caller's (editor/undo_log).
//
// The format, version 2. Every number is little-endian whatever the
// platform; "i64" is two's complement.
//
//   file    = header record*
//   header  = "CXUNDO" u16:version                       8 bytes
//   record  = u32:n body(n bytes) u32:check
//   body    = u8:kind payload
//   check   = the low 32 bits of hash_bytes (core/hash) over the u32:n and
//             the body
//
//   kind 1, root:      i64:time_ms i64:doc_len u32:len path(len bytes)
//       The first record. The file the log belongs to (its full path, as
//       the editor spells it), and the first revision: the text as it was
//       when the log began, `doc_len` bytes long.
//   kind 2, revision:  i64:index i64:parent i64:time_ms
//                      changes:forward changes:inverse
//                      selection:before selection:after
//       Revision `index` (1, 2, 3... in the order made, each once) made
//       from revision `parent`, which is an earlier one.
//   kind 3, seen:      i64:revision i64:size i64:mtime_ns u64:hash
//       The file on disk was `size` bytes, last written at `mtime_ns`, and
//       its text, which hashes (text_hash) to `hash`, was that of
//       `revision`. The last one tells whether the log may be trusted. It
//       stands where it falls in time: the revision records after it were
//       made after the file was seen so, and so were never saved.
//   kind 4, current:   i64:revision
//       The history stood at `revision` when this was written. Every
//       revision record says as much of its own revision, which was current
//       once made, and every seen record of the one it names; this one is
//       written when the history has been moved since (undo, redo) and
//       nothing else says where to.
//
// Version 1 is version 2 without the current record: its logs are read as
// they are, and one is given the header of version 2 when a current record
// is first written to it. A reader of version 1 only (celix before version
// 2 existed) does not take a version-2 header for its own, so it reads
// nothing of such a log and never appends to it; a current record in a log
// it did read would have been the log's end to it, and what followed lost.
//
//   changes   = u32:count op*   op = u8:kind i64:len (kind 2: len bytes)
//               kind 0 retains, 1 deletes, 2 inserts the bytes that follow
//   selection = u32:count u32:primary (i64:anchor i64:head)*count
//               (count 0: none was recorded)
//
// A log is only ever appended to, so a session that ends part-way through
// a write leaves a record cut short; a disk may damage one. A record whose
// length runs past the end, whose check fails, or whose content makes no
// sense (a change that does not cover the text it applies to, a selection
// outside its text) is not decoded, and the reader takes the log to end
// before it: only the tail is lost.
#ifndef CELIX_CORE_HISTORY_LOG_H
#define CELIX_CORE_HISTORY_LOG_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/selection.h"
#include "core/strbuf.h"
#include "mem/arena.h"

#define HISTORY_LOG_VERSION 2
#define HISTORY_LOG_HEADER_LEN 8
// The bytes of a record around its body: its length before, its check after.
#define HISTORY_LOG_FRAME_LEN 8

// The byte a record's body begins with. HISTORY_LOG_NONE is never written:
// it is the kind of a HistoryLogRecord that holds no record.
typedef enum HistoryLogKind {
    HISTORY_LOG_NONE = 0,
    HISTORY_LOG_ROOT = 1,
    HISTORY_LOG_REVISION = 2,
    HISTORY_LOG_SEEN = 3,
    HISTORY_LOG_CURRENT = 4
} HistoryLogKind;

// One record. Which fields mean something depends on `kind` (see the top):
// root uses `path`, `time_ms` and `doc_len`; revision `index`, `parent`,
// `time_ms`, the changes and the selections, and decoding gives it the
// `doc_len` its forward change leaves; seen `index` (the revision), `size`,
// `mtime_ns` and `hash`; current `index` (the revision).
typedef struct HistoryLogRecord {
    HistoryLogKind kind;
    Str path;
    isize index;
    isize parent;
    i64 time_ms;
    isize doc_len;
    ChangeSet forward;
    ChangeSet inverse;
    Selection before;
    Selection after;
    i64 size;
    i64 mtime_ns;
    u64 hash;
} HistoryLogRecord;

// The header of a log of this version.
void history_log_header(u8 out[HISTORY_LOG_HEADER_LEN]);
// The version of the log `bytes` begins with the header of, if it is one
// that is read here (1 to HISTORY_LOG_VERSION); 0 if not.
i32 history_log_version(Str bytes);

// Appends the bytes of `r` to `out`.
MUST_CHECK Status history_log_encode(StrBuf *out, const HistoryLogRecord *r);

// The whole length of the record that begins with `head`, its first four
// bytes, as they say: what to read to have all of it. Not checked.
i64 history_log_record_len(const u8 head[4]);

// Decodes the record at the start of `bytes` into `*out`, its changes,
// selections and path in `a`, and its length into `*out_len`.
// CX_ERR_INVALID_ARG if `bytes` does not begin with a whole record that is
// as it was written (see the top), and then `*out` is empty and `*out_len`
// 0; CX_ERR_OOM.
MUST_CHECK Status history_log_decode(Arena *a, Str bytes, HistoryLogRecord *out,
                                     isize *out_len);

#endif
