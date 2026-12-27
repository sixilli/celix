// VcsDiff: how the text of an open file differs from the file as it is at
// git's HEAD (its base), for the diff gutter and the commands that go from
// change to change.
//
// The base is fetched with `git show HEAD:./<name>` in the file's directory,
// in the background, when a document is first drawn with an event loop
// there, again after the file is saved or read again, and again when HEAD is
// found to have moved (vcs_diff_check_heads: on focus, and wherever the
// branch is read again). A document with
// no file, or whose file is not in a repository, not tracked, or ignored, or
// where git is not installed, has no base: no marks, and nothing said. The
// diff (core/diff) runs on a worker thread against a snapshot of the text,
// VCS_DIFF_DELAY_MS after the text was last changed; a result for a text
// that has changed since, or for another base, is dropped.
#ifndef CELIX_EDITOR_VCS_DIFF_H
#define CELIX_EDITOR_VCS_DIFF_H

#include "base/base.h"
#include "core/diff.h"
#include "core/rope.h"
#include "editor/vcs.h"
#include "mem/arena.h"
#include "platform/loop.h"

typedef struct Editor Editor;
typedef struct Document Document;
typedef struct VcsDiffJob VcsDiffJob;

// How long the text has to be left alone before it is diffed again.
#define VCS_DIFF_DELAY_MS 100
// A base or a text longer than this is not diffed: no marks.
#define VCS_DIFF_MAX_BYTES MB(16)

// A document's base and its differences from it. Written by vcs_diff.c only;
// zeroed is a document whose base has not been asked for.
typedef struct VcsDiff {
    Editor *editor; // the editor whose frames show the document, once it has been asked
    bool asked;     // the base has been asked for since the file was last read or written
    VcsRun *fetch;  // asking for it now
    VcsHead head;   // what HEAD was at when it was last asked for
    bool has_base;
    Rope base;
    u64 base_generation; // counts the bases there have been, from 1, to tell a diff of an old one
    // The diff gutter's column is drawn: the `diff-gutter` setting is on,
    // and there is a base or the file is in a git work tree. Settled before
    // every frame. The work tree is found without git, before the first
    // frame that shows the document, so that the column is there from that
    // frame on and the text does not move when git answers; a file git turns
    // out not to track keeps an empty column.
    bool column;
    bool work_tree_known; // `in_work_tree` has been looked for since the file was last written or read
    bool in_work_tree;
    // The differences, in `arena`, from the base of generation
    // `hunks_generation` (0 for none yet) of the text as it was at the
    // document's change `hunks_changes` (Document.changes). They are shown
    // until the next diff replaces them; none without a base.
    DiffHunk *hunks;
    isize hunk_count;
    u64 hunks_generation;
    u64 hunks_changes;
    // A diff has been asked for, VCS_DIFF_DELAY_MS on, of the text as it was
    // at change `due_changes`.
    bool due;
    u64 due_changes;
    VcsDiffJob *job; // the diff going on
    Arena arena;     // reserved with the first hunks
} VcsDiff;

// What the editor keeps for all documents' diffs.
typedef struct VcsDiffs {
    bool gutter;        // the `diff-gutter` setting
    LoopTimer *timer;   // set while diffs are due
    isize jobs_running; // diffs on worker threads whose results have not come back
} VcsDiffs;

// Before a frame: settles the gutter column of every document shown (with
// the loop or without, so for the first frame too), asks
// for the bases not yet asked for, and asks for a diff of every text changed
// since it was last diffed. Nothing is started without an event loop, nor
// with `use_version_control` off, nor for a document whose file is still
// being read.
void vcs_diff_sync(Editor *ed);

// The file has been written or read again: its base is asked for again at
// the next frame (vcs_diff_sync), and the one being fetched is forgotten;
// whether it is in a work tree is looked at again then too.
void vcs_diff_refetch(VcsDiff *v);

// Reads what HEAD is at for each open document whose base has been asked
// for (vcs_head, no process), and has the base fetched again
// (vcs_diff_refetch) where that differs from what it was at when it was
// asked for. CX_ERR_OOM only.
MUST_CHECK Status vcs_diff_check_heads(Editor *ed);

// The differences of the text of `d`, which has a base, from that base as
// the text is now: the ones kept if they are of this text and base,
// otherwise worked out now, in `a` (with temporaries of their own, given
// back). None for a text longer than VCS_DIFF_MAX_BYTES. CX_ERR_OOM if
// there is no memory for them.
MUST_CHECK Status vcs_diff_hunks_now(const Document *d, Arena *a, const DiffHunk **out,
                                     isize *out_count);

// Lets go of the base, and of the fetch and the diff going on, whose
// results are thrown away. Safe on a zeroed VcsDiff.
void vcs_diff_destroy(VcsDiff *v);

// Stops waiting to start the diffs that are due: for an editor going away.
void vcs_diffs_stop(VcsDiffs *all);

#endif
