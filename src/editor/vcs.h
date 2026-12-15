// Version control (git): finding the work tree the current directory is in,
// the branch to show in the status line, what HEAD is at, and the picker of
// changed files.
//
// The branch and what HEAD is at are read from the files in the git
// directory, with no child process. The list of changed files is `git
// status`, run in the background (vcs_git) while the picker is open: it
// fills when git has answered, and leaving the picker ends the run. Without
// git installed, or outside a repository, the command says so in the message
// line and opens nothing.
//
// vcs_git runs git in the background for every version-control feature and
// hands back what it printed.
#ifndef CELIX_EDITOR_VCS_H
#define CELIX_EDITOR_VCS_H

#include "base/base.h"
#include "mem/arena.h"
#include "platform/loop.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;
typedef struct VcsRun VcsRun;

// The longest branch name kept for the status line, in bytes.
#define VCS_BRANCH_MAX 120
// The most of `git status` that is read; a larger answer is refused.
#define VCS_STATUS_MAX MB(8)
// The longest VcsHead.
#define VCS_HEAD_MAX 64

typedef struct Vcs {
    VcsRun *run;   // `git status` for the picker, NULL when none is running
    VcsRun *blame; // `git blame` for vcs_blame_line, NULL when none is running
    Arena arena; // holds `root`, reserved when first needed
    Str root;    // the work tree the status is of
    // The current branch, or the short id of a detached head; empty when the
    // current directory is not in a work tree. For the status line.
    u8 branch[VCS_BRANCH_MAX];
    isize branch_len;
} Vcs;

// What HEAD is at, to tell whether it has moved: the commit's id, or with
// the reftable ref store the name of its newest table (which changes with
// every change of a ref, HEAD's or not). Empty outside a work tree, on a
// branch with no commit yet, or when it cannot be read.
typedef struct VcsHead {
    u8 bytes[VCS_HEAD_MAX];
    isize len;
} VcsHead;

// The `git` program, found on PATH, allocated in `a`. CX_ERR_NOT_FOUND if it
// is not installed.
MUST_CHECK Status vcs_find_git(Arena *a, Str *out);

// Finds the work tree that the directory `start` (a full path) is in: the
// nearest directory above it, or itself, that holds `.git`. `out_root` is
// that directory and `out_git_dir` the git directory proper, where `HEAD` is:
// `.git` itself, or what it points to when it is a file (a linked work tree,
// a submodule). Both are allocated in `a`, along with some temporaries: pass
// a scratch arena and copy what is to be kept. CX_ERR_NOT_FOUND if there is
// no work tree, CX_ERR_INVALID_ARG if a `.git` file does not say where the
// git directory is; `err` says which.
MUST_CHECK Status vcs_work_tree(Arena *a, Str start, Str *out_root, Str *out_git_dir, Err *err);

// What HEAD is at in the work tree the directory `dir` (a full path) is in,
// read from `HEAD`, the loose ref it names, `packed-refs`, or the reftable's
// `tables.list`, in the git directory or the one a linked work tree shares
// (`commondir`). A few small files are read; no process is run. Anything
// that stops it from being read (no work tree, a file missing or not in
// git's format) makes it empty, which is not a failure: that is no base to
// compare with either. Uses `scratch` and leaves it as it found it.
// CX_ERR_OOM only.
MUST_CHECK Status vcs_head(Arena *scratch, Str dir, VcsHead *out);

// Reads the current branch of the work tree the current directory is in into
// `ed->vcs.branch`, and has the base of every open document whose HEAD has
// moved since it was fetched fetched again (vcs_diff_check_heads). Does
// nothing until the editor has an event loop, which it gets after the first
// frame, and nothing with `use_version_control` off: there is then no
// branch. A directory outside a work tree, or a `HEAD` that cannot be read,
// is no branch and not a failure. Called when the terminal regains focus
// and after a save, a shell command or `:cd`.
MUST_CHECK Status vcs_refresh_branch(Editor *ed);

// Opens a picker of the files git says are changed in the work tree the
// current directory is in, filled when git answers. Whatever stops it from
// opening (no event loop, no git, no work tree) is said in the message line
// and is not a failure.
MUST_CHECK Status vcs_open_changed_files(const CommandContext *cc);

// Says in the message line who last changed the line under the primary
// cursor, from `git blame` of HEAD run in the background: the commit's
// short id, its author, the day (in the author's time zone) and the first
// line of its message. The line is found at HEAD through the document's
// diff, so the text may have changed since; a line that is not at HEAD, or a
// document with no base, is said at once with no git run. A blame asked for
// while one runs replaces it. git's own complaint is said as an error.
MUST_CHECK Status vcs_blame_line(const CommandContext *cc);

// Ends the run of git for the picker if there is one.
void vcs_stop(Editor *ed);
// Ends every run and gives back the memory.
void vcs_destroy(Editor *ed);

// How a run of git ended. `st` is CX_OK if git ended with 0; CX_ERR_IO if
// it ended with anything else, or was killed (outside a repository, a file
// it does not know); CX_ERR_OVERFLOW if it printed more than was allowed;
// CX_ERR_OOM if what it printed could not be kept. `out` is what it printed
// on its standard output, all of it if `st` is CX_OK; `error` is the last
// line it printed on its standard error (empty if none), to say why it
// failed. Both are valid during the call only. Called on the main thread;
// the VcsRun is gone after it.
typedef void (*VcsDoneFn)(void *user, Status st, Str out, Str error);

// Starts `git` with `args` (not counting the program itself) in `dir`
// (empty: the editor's own directory). It takes no locks it can do without
// (--no-optional-locks), so that it does not get in the way of git run by
// the user meanwhile. At most `max_bytes` of output are kept. `done` is
// called once it has ended, unless vcs_cancel is called first; `user` must
// stay valid until then. Uses `scratch` and leaves it as it found it.
// CX_ERR_NOT_FOUND if git is not installed, and the errors of
// process_spawn; on any failure `done` is never called and `*out` is NULL.
MUST_CHECK Status vcs_git(Loop *l, Arena *scratch, Str dir, const Str *args, isize count,
                          isize max_bytes, VcsDoneFn done, void *user, VcsRun **out, Err *err);

// Ends the run now; `done` is not called. The VcsRun pointer is dead.
void vcs_cancel(VcsRun *r);

#endif
