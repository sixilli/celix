#include "editor/vcs_diff.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/editor.h"
#include "editor/vcs.h"
#include "platform/job.h"
#include "platform/os.h"

// What a diff's worker may take: both texts as strings and the hunks, in
// one arena; the diff's temporaries (core/diff) in another.
#define VCS_DIFF_JOB_RESERVE (2 * VCS_DIFF_MAX_BYTES + MB(64))
#define VCS_DIFF_SCRATCH_RESERVE GB(2)
// What a document's hunks may take.
#define VCS_DIFF_HUNKS_RESERVE GB(1)

// A diff going on. It lives in its own arena and belongs to nobody: the
// document that asked for it may be gone before it ends. The worker reads
// the two snapshots and writes `st`, `hunks` and `count`, in its arenas;
// nothing else is touched from there.
struct VcsDiffJob {
    Arena arena; // holds this, the texts and the hunks
    Arena scratch;
    Document *owner; // NULL once the document has gone, or wants no more of it
    Editor *editor;
    Job *job;
    Rope base;
    Rope text;
    u64 changes;
    u64 base_generation;
    Status st;
    DiffHunk *hunks;
    isize count;
};

// Makes `hunks[0..count)` the document's differences, of the text at change
// `changes` from the base there is. With no memory for them, there are none.
static void keep_hunks(VcsDiff *v, const DiffHunk *hunks, isize count, u64 changes) {
    DiffHunk *kept = NULL;
    if (!v->arena.base && arena_init(&v->arena, VCS_DIFF_HUNKS_RESERVE) != CX_OK) {
        v->arena = (Arena){0};
    }
    if (v->arena.base) {
        arena_reset(&v->arena);
        kept = count > 0 ? ARENA_ARRAY(&v->arena, DiffHunk, count) : NULL;
    }
    if (kept) memcpy(kept, hunks, sizeof *kept * (usize)count);
    v->hunks = kept;
    v->hunk_count = kept ? count : 0;
    v->hunks_generation = v->base_generation;
    v->hunks_changes = changes;
}

static void abandon_job(VcsDiff *v) {
    if (!v->job) return;
    v->job->owner = NULL;
    job_cancel(v->job->job);
    v->job = NULL;
}

// No base, and so nothing to show.
static void forget_base(VcsDiff *v) {
    abandon_job(v);
    rope_release(&v->base);
    v->has_base = false;
    v->base_generation++;
    v->hunks = NULL;
    v->hunk_count = 0;
    v->due = false;
}

// --- The base ----------------------------------------------------------------------

// git has answered. Whatever stops the base from being had (not a
// repository, a file git does not know, too long, no memory) leaves the
// document without one; it is only logged, as most often it is no fault.
// A frame is asked for only if that takes a base away. The hunks there
// were stay up until the new base's replace them.
static void on_base(void *user, Status st, Str out, Str error) {
    Document *d = user;
    VcsDiff *v = &d->diff;
    bool had = v->has_base;
    Rope base = {0};
    v->fetch = NULL;
    if (st == CX_OK) st = rope_from_str(d->ropes, out, &base);
    if (st == CX_OK) {
        abandon_job(v);
        rope_release(&v->base);
        v->base = base;
        v->has_base = true;
        v->base_generation++;
        v->due = false;
        vcs_diff_sync(v->editor);
    } else {
        log_write(&v->editor->log, LOG_DEBUG, "no HEAD text for %.*s: %s%s%.*s", (int)d->path.len,
                  (const char *)d->path.ptr, status_name(st), error.len > 0 ? ": " : "",
                  (int)error.len, (const char *)error.ptr);
        forget_base(v);
        if (!had) return;
    }
    editor_wake(v->editor);
}

// Asks git for the file of `d` as it is at HEAD, and notes what HEAD is at
// first. A document with no file, or one git cannot be run for (not
// installed, a directory not there), has no base, and nothing is said.
static void ask_base(Editor *ed, Document *d) {
    VcsDiff *v = &d->diff;
    ArenaMark mark = arena_mark(ed->scratch);
    Str full = {0}, name = path_base(d->path), args[2] = {S_INIT("show"), {0}};
    StrBuf spec;
    Status st = CX_ERR_NOT_FOUND;

    v->asked = true;
    v->editor = ed;
    v->head = (VcsHead){0};
    if (d->path.len > 0) st = os_full_path(ed->scratch, d->path, &full);
    if (st == CX_OK) st = vcs_head(ed->scratch, path_dir(full), &v->head);
    if (st == CX_OK) {
        strbuf_init(&spec, ed->scratch);
        st = strbuf_appendf(&spec, "HEAD:./%.*s", (int)name.len, (const char *)name.ptr);
        args[1] = strbuf_str(&spec);
    }
    if (st == CX_OK) {
        st = vcs_git(ed->loop, ed->scratch, path_dir(full), args, 2, (isize)VCS_DIFF_MAX_BYTES,
                     on_base, d, &v->fetch, NULL);
    }
    arena_rewind(mark);
    if (st != CX_OK) forget_base(v);
}

// --- The diff ----------------------------------------------------------------------

// On a worker thread.
static void diff_work(Job *job, void *user) {
    VcsDiffJob *j = user;
    Str old, now = {0};
    bool exact;
    j->st = rope_to_str(&j->arena, j->base, &old);
    if (j->st == CX_OK) j->st = rope_to_str(&j->arena, j->text, &now);
    if (j->st == CX_OK && !job_is_cancelled(job)) {
        j->st = diff_lines(&j->arena, &j->scratch, old, now, DIFF_WORK_DEFAULT, &j->hunks,
                           &j->count, &exact);
    }
}

static void release_job(VcsDiffJob *j) {
    Arena arena = j->arena;
    rope_release(&j->base);
    rope_release(&j->text);
    arena_destroy(&j->scratch);
    arena_destroy(&arena);
}

// Back on the main thread. A diff that failed leaves the text with no marks
// rather than wrong ones.
static void diff_done(void *user, bool cancelled) {
    VcsDiffJob *j = user;
    Document *d = j->owner;
    Editor *ed = j->editor;
    ed->vcs_diffs.jobs_running--;
    if (d) d->diff.job = NULL;
    if (d && !cancelled && j->changes == d->changes &&
        j->base_generation == d->diff.base_generation) {
        if (j->st != CX_OK) {
            log_write(&ed->log, LOG_WARN, "diff of %.*s against HEAD failed: %s",
                      (int)d->path.len, (const char *)d->path.ptr, status_name(j->st));
        }
        keep_hunks(&d->diff, j->hunks, j->st == CX_OK ? j->count : 0, j->changes);
        editor_wake(ed);
    }
    release_job(j);
}

// Diffs the text of `d` as it is now against its base, in the background.
static Status start_diff(Editor *ed, Document *d) {
    VcsDiff *v = &d->diff;
    VcsDiffJob *j;
    Arena arena;
    Status st;

    abandon_job(v);
    if (d->text.len > (isize)VCS_DIFF_MAX_BYTES) {
        keep_hunks(v, NULL, 0, d->changes);
        return CX_OK;
    }
    TRY(arena_init(&arena, VCS_DIFF_JOB_RESERVE));
    j = ARENA_NEW(&arena, VcsDiffJob);
    if (!j) {
        arena_destroy(&arena);
        return CX_ERR_OOM;
    }
    j->arena = arena;
    st = arena_init(&j->scratch, VCS_DIFF_SCRATCH_RESERVE);
    if (st != CX_OK) {
        arena_destroy(&arena);
        return st;
    }
    j->owner = d;
    j->editor = ed;
    j->base = rope_retain(v->base);
    j->text = rope_retain(d->text);
    j->changes = d->changes;
    j->base_generation = v->base_generation;
    st = job_start(ed->loop, diff_work, diff_done, j, &j->job, NULL);
    if (st != CX_OK) {
        release_job(j);
        return st;
    }
    ed->vcs_diffs.jobs_running++;
    v->job = j;
    return CX_OK;
}

// The text has been left alone long enough: every diff that is due starts.
// One that cannot leaves its text with no marks.
static void on_due(void *user) {
    Editor *ed = user;
    isize i;
    loop_timer_cancel(ed->vcs_diffs.timer);
    ed->vcs_diffs.timer = NULL;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        Status st;
        if (!d->diff.due) continue;
        d->diff.due = false;
        st = start_diff(ed, d);
        if (st != CX_OK) {
            log_write(&ed->log, LOG_WARN, "diff of %.*s against HEAD not started: %s",
                      (int)d->path.len, (const char *)d->path.ptr, status_name(st));
            keep_hunks(&d->diff, NULL, 0, d->changes);
        }
    }
}

void vcs_diff_sync(Editor *ed) {
    VcsDiffs *all = &ed->vcs_diffs;
    bool due = false;
    isize i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Document *d = ed->windows[i] ? &ed->windows[i]->buffer->doc : NULL;
        VcsDiff *v = d ? &d->diff : NULL;
        if (!v) continue;
        if (!v->work_tree_known && all->gutter && ed->use_version_control && d->path.len > 0) {
            ArenaMark mark = arena_mark(ed->scratch);
            Str full, root, git_dir;
            // Not knowing (no memory, a `.git` file that names nothing) is
            // being in none: the column comes with the base, if one comes.
            v->in_work_tree =
                os_full_path(ed->scratch, d->path, &full) == CX_OK &&
                vcs_work_tree(ed->scratch, path_dir(full), &root, &git_dir, NULL) == CX_OK;
            v->work_tree_known = true;
            arena_rewind(mark);
        }
        v->column = all->gutter && (v->has_base || v->in_work_tree);
        if (!ed->loop || !ed->use_version_control || d->load) continue;
        if (!v->asked) ask_base(ed, d);
        if (!v->has_base ||
            (v->hunks_generation == v->base_generation && v->hunks_changes == d->changes)) {
            continue;
        }
        if ((v->due && v->due_changes == d->changes) ||
            (v->job && v->job->changes == d->changes &&
             v->job->base_generation == v->base_generation)) {
            continue;
        }
        v->due = true;
        v->due_changes = d->changes;
        due = true;
    }
    if (!due) return;
    // Typing goes on: the wait starts again. Without a timer the diffs wait
    // for the next change.
    vcs_diffs_stop(all);
    if (loop_timer_start(ed->loop, VCS_DIFF_DELAY_MS, 0, on_due, ed, &all->timer, NULL) != CX_OK) {
        all->timer = NULL;
    }
}

void vcs_diff_refetch(VcsDiff *v) {
    if (v->fetch) vcs_cancel(v->fetch);
    v->fetch = NULL;
    v->asked = false;
    v->work_tree_known = false;
}

Status vcs_diff_check_heads(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str dir = {0}, full;
    VcsHead head = {0};
    Status st = CX_OK;
    isize i;

    for (i = 0; st == CX_OK && i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        VcsDiff *v = &d->diff;
        VcsHead now = {0};
        if (!v->asked || d->path.len == 0) continue;
        st = os_full_path(ed->scratch, d->path, &full);
        if (st == CX_OK) {
            // Documents in one directory share a HEAD, read once.
            if (dir.len == 0 || !str_eq(path_dir(full), dir)) {
                dir = path_dir(full);
                st = vcs_head(ed->scratch, dir, &head);
            }
            now = head;
        } else if (st != CX_ERR_OOM) {
            st = CX_OK;
        }
        if (st == CX_OK && (now.len != v->head.len ||
                            memcmp(now.bytes, v->head.bytes, (usize)now.len) != 0)) {
            vcs_diff_refetch(v);
        }
    }
    arena_rewind(mark);
    return st;
}

Status vcs_diff_hunks_now(const Document *d, Arena *a, const DiffHunk **out, isize *out_count) {
    const VcsDiff *v = &d->diff;
    Arena scratch;
    Str old, now = {0};
    DiffHunk *hunks = NULL;
    bool exact;
    Status st;

    ASSERT(v->has_base);
    *out = NULL;
    *out_count = 0;
    if (v->hunks_generation == v->base_generation && v->hunks_changes == d->changes) {
        *out = v->hunks;
        *out_count = v->hunk_count;
        return CX_OK;
    }
    if (d->text.len > (isize)VCS_DIFF_MAX_BYTES) return CX_OK;
    TRY(arena_init(&scratch, VCS_DIFF_SCRATCH_RESERVE));
    st = rope_to_str(&scratch, v->base, &old);
    if (st == CX_OK) st = rope_to_str(&scratch, d->text, &now);
    if (st == CX_OK) {
        st = diff_lines(a, &scratch, old, now, DIFF_WORK_DEFAULT, &hunks, out_count, &exact);
    }
    arena_destroy(&scratch);
    if (st == CX_OK) *out = hunks;
    return st;
}

void vcs_diff_destroy(VcsDiff *v) {
    if (v->fetch) vcs_cancel(v->fetch);
    abandon_job(v);
    rope_release(&v->base);
    if (v->arena.base) arena_destroy(&v->arena);
    *v = (VcsDiff){0};
}

void vcs_diffs_stop(VcsDiffs *all) {
    if (all->timer) loop_timer_cancel(all->timer);
    all->timer = NULL;
}
