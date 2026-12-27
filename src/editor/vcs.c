#include "editor/vcs.h"

#include "core/date.h"
#include "core/diff.h"
#include "core/git.h"
#include "core/last_line.h"
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/cursor.h"
#include "editor/editor.h"
#include "editor/vcs_diff.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"

// The longest `.git` file, `HEAD`, `commondir` or loose ref that is read.
#define GIT_FILE_MAX 4096
// The longest `packed-refs` or reftable `tables.list` that is read.
#define GIT_REFS_FILE_MAX MB(64)
// The most symbolic refs followed from HEAD to a commit.
#define GIT_REF_DEPTH_MAX 5
// The most the picker's run keeps of the path of its work tree.
#define VCS_ROOT_RESERVE KB(128)

// What an item of the changed-files picker starts with, by GitChangeKind.
static const char KIND_LETTERS[] = {'M', 'A', 'D', 'R', '?', 'U'};

// --- The work tree and its branch ------------------------------------------------

Status vcs_find_git(Arena *a, Str *out) {
    return os_find_program(a, S("git" CX_EXE_SUFFIX), out);
}

Status vcs_work_tree(Arena *a, Str start, Str *out_root, Str *out_git_dir, Err *err) {
    Str dir = start;
    Status st;

    *out_root = (Str){0};
    *out_git_dir = (Str){0};
    while (dir.len > 0) {
        Str dot_git, parent = path_dir(dir);
        FileStat found;
        st = path_join(a, dir, S(".git"), &dot_git);
        if (st != CX_OK) return st;
        // One question a level: the first frame waits for these
        // (vcs_diff_sync). What cannot be asked about is not there.
        st = file_stat(a, dot_git, &found);
        if (st == CX_ERR_OOM) return st;
        if (st == CX_OK && found.is_dir) {
            *out_git_dir = dot_git;
            *out_root = dir;
            return CX_OK;
        }
        if (st == CX_OK) {
            Str contents, target;
            TRY(file_read_all(a, dot_git, GIT_FILE_MAX, &contents, err));
            st = git_dir_pointer(contents, &target);
            if (st != CX_OK) return ERR(err, st, "%.*s does not name a git directory",
                                        (int)dot_git.len, (const char *)dot_git.ptr);
            if (!path_is_absolute(target)) TRY(path_join(a, dir, target, &target));
            TRY(path_normalize(a, target, out_git_dir));
            *out_root = dir;
            return CX_OK;
        }
        if (parent.len >= dir.len) break;
        dir = parent;
    }
    return ERR(err, CX_ERR_NOT_FOUND, "not in a git work tree");
}

Status vcs_head(Arena *scratch, Str dir, VcsHead *out) {
    ArenaMark mark = arena_mark(scratch);
    Str root, git_dir, common = {0}, path = {0}, text = {0}, ref, id = {0};
    isize depth;
    Status st;

    *out = (VcsHead){0};
    st = vcs_work_tree(scratch, dir, &root, &git_dir, NULL);
    if (st == CX_OK) {
        common = git_dir;
        st = path_join(scratch, git_dir, S("commondir"), &path);
    }
    if (st == CX_OK && file_exists(scratch, path)) {
        st = file_read_all(scratch, path, GIT_FILE_MAX, &text, NULL);
        text = str_trim(text);
        if (st == CX_OK && !path_is_absolute(text)) st = path_join(scratch, git_dir, text, &text);
        if (st == CX_OK) st = path_normalize(scratch, text, &common);
    }
    if (st == CX_OK) st = path_join(scratch, git_dir, S("HEAD"), &path);
    if (st == CX_OK) st = file_read_all(scratch, path, GIT_FILE_MAX, &text, NULL);
    for (depth = 0; st == CX_OK && depth < GIT_REF_DEPTH_MAX; depth++) {
        st = git_ref_read(text, &ref, &id);
        if (st != CX_OK || id.len > 0) break;
        if (str_eq(ref, S("refs/heads/.invalid"))) {
            // The reftable store: its newest table is named last.
            isize start;
            st = path_join(scratch, common, S("reftable/tables.list"), &path);
            if (st == CX_OK) st = file_read_all(scratch, path, GIT_REFS_FILE_MAX, &text, NULL);
            text = str_trim(text);
            for (start = text.len; start > 0 && text.ptr[start - 1] != '\n'; start--) {}
            id = (Str){text.ptr + start, text.len - start};
            break;
        }
        st = path_join(scratch, common, ref, &path);
        if (st == CX_OK) st = file_read_all(scratch, path, GIT_FILE_MAX, &text, NULL);
        if (st == CX_ERR_NOT_FOUND) {
            st = path_join(scratch, common, S("packed-refs"), &path);
            if (st == CX_OK) st = file_read_all(scratch, path, GIT_REFS_FILE_MAX, &text, NULL);
            if (st == CX_OK) st = git_packed_ref(text, ref, &id);
            break;
        }
    }
    if (st == CX_OK) {
        isize skip = id.len > VCS_HEAD_MAX ? id.len - VCS_HEAD_MAX : 0;
        out->len = id.len - skip;
        if (out->len > 0) memcpy(out->bytes, id.ptr + skip, (usize)out->len);
    }
    arena_rewind(mark);
    return st == CX_ERR_OOM ? st : CX_OK;
}

Status vcs_refresh_branch(Editor *ed) {
    Vcs *v = &ed->vcs;
    ArenaMark mark = arena_mark(ed->scratch);
    Str root, git_dir = {0}, head = {0}, name = {0};
    bool detached;
    Status st = CX_ERR_NOT_FOUND;

    v->branch_len = 0;
    if (!ed->loop || !ed->use_version_control) return CX_OK;
    if (ed->cwd.len > 0) st = vcs_work_tree(ed->scratch, ed->cwd, &root, &git_dir, NULL);
    if (st == CX_OK) st = path_join(ed->scratch, git_dir, S("HEAD"), &head);
    if (st == CX_OK) st = file_read_all(ed->scratch, head, GIT_FILE_MAX, &head, NULL);
    if (st == CX_OK) st = git_head_parse(head, &name, &detached);
    if (st == CX_OK && !str_eq(name, S(".invalid"))) {
        isize len = name.len < VCS_BRANCH_MAX ? name.len : VCS_BRANCH_MAX;
        isize i;
        while (len > 0 && len < name.len && (name.ptr[len] & 0xC0) == 0x80) len--;
        for (i = 0; i < len; i++) v->branch[i] = name.ptr[i] < ' ' ? (u8)' ' : name.ptr[i];
        v->branch_len = len;
    }
    arena_rewind(mark);
    if (st == CX_ERR_OOM) return st;
    return vcs_diff_check_heads(ed);
}

// --- Choosing a changed file --------------------------------------------------------

// An item reads "K path": the kind's letter, a space and the path, from the
// current directory or in full if it is not below it.
static Status open_changed(Editor *ed, const PickerItem *item) {
    Str path = {item->text.ptr + 2, item->text.len - 2};
    if (item->data == GIT_CHANGE_DELETED) {
        editor_message(ed, true, "'%.*s' is deleted: the file is gone", (int)path.len,
                       (const char *)path.ptr);
        return CX_OK;
    }
    return editor_go_to_file(ed, path);
}

static Status place_of_change(Editor *ed, const PickerItem *item, PickerPlace *out) {
    (void)ed;
    *out = (PickerPlace){0, {0}, -1, 0};
    if (item->data != GIT_CHANGE_DELETED) {
        out->path = (Str){item->text.ptr + 2, item->text.len - 2};
    }
    return CX_OK;
}

static bool picker_is_ours(const Editor *ed) {
    return ed->mode == MODE_PICKER && ed->picker.accept == open_changed;
}

// Puts every change of git's answer in the picker.
static Status fill_picker(Editor *ed, Str answer) {
    Vcs *v = &ed->vcs;
    isize at = 0;

    for (;;) {
        ArenaMark mark = arena_mark(ed->scratch);
        GitChange change;
        Str full, shown;
        StrBuf item;
        isize i;
        Status st = git_status_next(answer, &at, &change);
        if (st != CX_OK || change.path.len == 0) {
            arena_rewind(mark);
            return st;
        }
        st = path_join(ed->scratch, v->root, change.path, &full);
        if (st == CX_OK) {
            path_relative(full, ed->cwd, &shown);
            strbuf_init(&item, ed->scratch);
            st = strbuf_append_byte(&item, (u8)KIND_LETTERS[change.kind]);
            if (st == CX_OK) st = strbuf_append_byte(&item, ' ');
            for (i = 0; st == CX_OK && i < shown.len; i++) {
                st = strbuf_append_byte(&item, path_is_sep(shown.ptr[i]) ? (u8)'/' : shown.ptr[i]);
            }
        }
        if (st == CX_OK) st = picker_add(&ed->picker, strbuf_str(&item), change.kind);
        arena_rewind(mark);
        if (st != CX_OK) return st;
    }
}

// --- Running git for the picker --------------------------------------------------------

static void on_status(void *user, Status st, Str out, Str error) {
    Editor *ed = user;
    Str problem = {0};

    ed->vcs.run = NULL;
    if (!picker_is_ours(ed)) return;
    if (st == CX_OK) {
        st = fill_picker(ed, out);
        if (st == CX_ERR_INVALID_ARG) problem = S("its answer could not be read");
    } else if (st == CX_ERR_IO) {
        problem = error.len > 0 ? error : S("failed, and did not say why");
    } else if (st == CX_ERR_OVERFLOW) {
        problem = S("there are more changed files than can be listed");
    }
    if (st != CX_OK && problem.len == 0) problem = str_from_cstr(status_name(st));
    if (problem.len > 0) {
        editor_close_picker(ed);
        editor_message(ed, true, "git: %.*s", (int)problem.len, (const char *)problem.ptr);
    } else if (ed->picker.count == 0) {
        editor_close_picker(ed);
        editor_message(ed, false, "No changed files");
    } else if (picker_set_note(&ed->picker, S("")) != CX_OK) {
        ed->picker.note = (Str){0};
    }
    editor_wake(ed);
}

void vcs_stop(Editor *ed) {
    if (!ed->vcs.run) return;
    vcs_cancel(ed->vcs.run);
    ed->vcs.run = NULL;
}

void vcs_destroy(Editor *ed) {
    vcs_stop(ed);
    if (ed->vcs.blame) vcs_cancel(ed->vcs.blame);
    ed->vcs.blame = NULL;
    arena_destroy(&ed->vcs.arena);
}

Status vcs_open_changed_files(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Vcs *v = &ed->vcs;
    static const Str ARGS[] = {S_INIT("status"), S_INIT("--porcelain=v1"), S_INIT("-z"),
                               S_INIT("--untracked-files=all")};
    Str root, git_dir;
    Err err = {0};
    Status st;

    vcs_stop(ed);
    if (!ed->loop) {
        editor_message(ed, true, "Changed files are not available here");
        return CX_OK;
    }
    st = vcs_work_tree(ed->scratch, ed->cwd, &root, &git_dir, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return CX_OK;
    }
    if (!v->arena.base) TRY(arena_init(&v->arena, VCS_ROOT_RESERVE));
    arena_reset(&v->arena);
    TRY(str_copy(&v->arena, root, &v->root));
    TRY(picker_begin(&ed->picker, "Changed files", open_changed));
    ed->picker.place = place_of_change;
    ed->picker.cut_left = true;
    st = vcs_git(ed->loop, ed->scratch, root, ARGS, (isize)ARRAY_COUNT(ARGS), (isize)VCS_STATUS_MAX,
                 on_status, ed, &v->run, &err);
    if (st == CX_ERR_NOT_FOUND) {
        editor_message(ed, true, "Changed files need git, which is not installed");
        return CX_OK;
    }
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return CX_OK;
    }
    TRY(picker_set_note(&ed->picker, S("(reading)")));
    return editor_open_picker(ed, NULL);
}

// --- Blame -------------------------------------------------------------------------------

static void on_blame(void *user, Status st, Str out, Str error) {
    Editor *ed = user;
    GitBlame b = {0};
    Date day;

    ed->vcs.blame = NULL;
    if (st == CX_OK) st = git_blame_parse(out, &b);
    if (st == CX_OK) {
        day = date_from_unix(b.time, b.offset);
        editor_message(ed, false, "%.7s %.*s %lld-%02d-%02d %.*s", (const char *)b.id.ptr,
                       (int)b.author.len, (const char *)b.author.ptr, (long long)day.year,
                       (int)day.month, (int)day.day, (int)b.summary.len,
                       (const char *)b.summary.ptr);
    } else if (st == CX_ERR_IO && error.len > 0) {
        editor_message(ed, true, "git: %.*s", (int)error.len, (const char *)error.ptr);
    } else if (st == CX_ERR_INVALID_ARG) {
        editor_message(ed, true, "git: its blame could not be read");
    } else {
        editor_message(ed, true, "git blame: %s", status_name(st));
    }
    editor_wake(ed);
}

Status vcs_blame_line(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Document *d = cc->doc;
    const DiffHunk *hunks;
    Str full, args[7] = {S_INIT("blame"), S_INIT("--porcelain"), S_INIT("-L"), {0}, S_INIT("HEAD"),
                         S_INIT("--"), {0}};
    StrBuf range;
    isize count, line;
    Err err = {0};
    Status st;

    if (!d->diff.has_base) {
        editor_message(ed, false, "No version at HEAD to blame");
        return CX_OK;
    }
    TRY(vcs_diff_hunks_now(d, ed->scratch, &hunks, &count));
    line = cursor_pos(d->text, d->selection.items[d->selection.primary]);
    line = diff_old_line(hunks, count, rope_byte_to_line(d->text, line));
    if (line < 0) {
        editor_message(ed, false, "Not committed yet");
        return CX_OK;
    }
    TRY(os_full_path(ed->scratch, d->path, &full));
    strbuf_init(&range, ed->scratch);
    TRY(strbuf_appendf(&range, "%lld,%lld", (long long)line + 1, (long long)line + 1));
    args[3] = strbuf_str(&range);
    args[6] = path_base(full);
    if (ed->vcs.blame) vcs_cancel(ed->vcs.blame);
    st = vcs_git(ed->loop, ed->scratch, path_dir(full), args, (isize)ARRAY_COUNT(args), KB(64),
                 on_blame, ed, &ed->vcs.blame, &err);
    if (st != CX_OK) editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    return CX_OK;
}

// --- Running git and keeping what it prints ---------------------------------------

// The most arguments vcs_git passes on, besides its own.
#define VCS_ARGS_MAX 16
// What a run takes besides its output.
#define VCS_RUN_OVERHEAD KB(64)

// A run of git. It lives in its own arena, which goes when the run does.
struct VcsRun {
    Arena arena;
    StrBuf out;
    isize max_bytes;
    Status st; // CX_OK, or what went wrong with keeping the output
    LastLine error;
    Process *process;
    VcsDoneFn done;
    void *user;
};

static void release(VcsRun *r) {
    Arena arena = r->arena;
    arena_destroy(&arena);
}

// What git prints is kept up to the limit; past it, or with no memory left,
// git is stopped, and what went wrong is said when it has ended.
static void on_run_output(void *user, Str bytes) {
    VcsRun *r = user;
    if (r->st != CX_OK) return;
    r->st = bytes.len > r->max_bytes - r->out.len ? CX_ERR_OVERFLOW : strbuf_append(&r->out, bytes);
    if (r->st != CX_OK) process_kill(r->process);
}

static void on_run_error(void *user, Str bytes) {
    last_line_feed(&((VcsRun *)user)->error, bytes);
}

static void on_run_exit(void *user, i64 exit_code, bool killed) {
    VcsRun *r = user;
    Status st = r->st;
    if (st == CX_OK && (killed || exit_code != 0)) st = CX_ERR_IO;
    r->done(r->user, st, strbuf_str(&r->out), str_from_cstr(last_line_text(&r->error)));
    release(r);
}

Status vcs_git(Loop *l, Arena *scratch, Str dir, const Str *args, isize count, isize max_bytes,
               VcsDoneFn done, void *user, VcsRun **out, Err *err) {
    Str all[VCS_ARGS_MAX + 2] = {S_INIT("git"), S_INIT("--no-optional-locks")};
    ProcessOptions options = {0};
    Arena arena;
    VcsRun *r;
    Status st;

    ASSERT(count <= VCS_ARGS_MAX);
    *out = NULL;
    memcpy(all + 2, args, sizeof *args * (usize)count);
    st = arena_init(&arena, (usize)max_bytes + VCS_RUN_OVERHEAD);
    if (st != CX_OK) return ERR(err, st, "cannot reserve memory to run git");
    r = ARENA_NEW(&arena, VcsRun);
    if (!r) {
        arena_destroy(&arena);
        return ERR(err, CX_ERR_OOM, "cannot reserve memory to run git");
    }
    r->arena = arena;
    r->max_bytes = max_bytes;
    r->done = done;
    r->user = user;
    // The arena it grows in is the run's own copy, inside itself.
    strbuf_init(&r->out, &r->arena);
    options.args = all;
    options.arg_count = count + 2;
    options.cwd = dir;
    options.on_stdout = on_run_output;
    options.on_stderr = on_run_error;
    options.on_exit = on_run_exit;
    options.user = r;
    st = process_spawn(l, scratch, &options, &r->process, err);
    if (st != CX_OK) {
        release(r);
        return st;
    }
    *out = r;
    return CX_OK;
}

void vcs_cancel(VcsRun *r) {
    process_abandon(r->process);
    release(r);
}
