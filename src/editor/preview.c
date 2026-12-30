#include "editor/preview.h"

#include <stdio.h>

#include "core/encoding.h"
#include "core/str.h"
#include "core/text.h"
#include "editor/editor.h"
#include "platform/file.h"

// What a slot's arena may hold: the path, the bytes in a buffer that
// doubles as it fills (so up to twice the most read), and what reading
// leaves behind.
#define PREVIEW_ARENA_SIZE (2 * PREVIEW_MAX_BYTES + MB(1))

// Gives back what a slot holds, leaving it free. Not for a slot being read.
static void release_file(PreviewFile *f) {
    if (f->doc.ropes) {
        syntax_destroy(&f->doc.syntax);
        rope_release(&f->doc.text);
    }
    f->doc = (Document){0};
    f->path = (Str){0};
    f->has_id = false;
    f->ready = false;
}

// On a worker thread: reads the slot's file and converts it to UTF-8 as
// document_load does, or says why it is not shown.
static void read_work(Job *job, void *user) {
    PreviewFile *f = user;
    Err err = {0};
    isize bom_len, bad;
    Status st;
    (void)job;
    f->bytes = (Str){0};
    f->note[0] = 0;
    if (dir_exists(&f->arena, f->path)) {
        snprintf(f->note, sizeof f->note, "A directory");
        return;
    }
    st = file_read_all(&f->arena, f->path, PREVIEW_MAX_BYTES, &f->bytes, &err);
    if (st == CX_ERR_OVERFLOW) {
        snprintf(f->note, sizeof f->note, "Too large to preview (over %d KB)",
                 (int)(PREVIEW_MAX_BYTES / KB(1)));
    } else if (st != CX_OK) {
        snprintf(f->note, sizeof f->note, "%s", err.msg[0] ? err.msg : status_name(st));
    } else {
        Encoding encoding = encoding_detect(f->bytes, &bom_len);
        st = encoding_decode(&f->arena, encoding,
                             (Str){f->bytes.ptr + bom_len, f->bytes.len - bom_len}, &f->bytes,
                             &bad);
        if (st != CX_OK) {
            snprintf(f->note, sizeof f->note, "Cannot be shown: %s", status_name(st));
        }
    }
}

// On the main thread: makes the text of what was read, or frees the slot if
// the read is no longer wanted. The bytes are let go of either way.
static void read_done(void *user, bool cancelled) {
    PreviewFile *f = user;
    Editor *ed = f->editor;
    Rope text;
    Status st;

    f->running = false;
    f->job = NULL;
    if (cancelled || f->cancelled) {
        f->cancelled = false;
        release_file(f);
    } else {
        if (f->note[0] == 0) {
            st = rope_from_str(&ed->ropes, f->bytes, &text);
            if (st == CX_OK && text_is_binary(text)) {
                rope_release(&text);
                snprintf(f->note, sizeof f->note, "A binary file");
            } else if (st == CX_OK) {
                f->doc.ropes = &ed->ropes;
                f->doc.text = text;
                f->doc.path = f->path;
                syntax_init(&f->doc.syntax, NULL);
            } else {
                snprintf(f->note, sizeof f->note, "Cannot be shown: %s", status_name(st));
            }
        }
        f->ready = true;
    }
    f->bytes = (Str){0};
    arena_rewind(f->bytes_from);
    // A frame to show it in, or to start the read that was waiting for a slot.
    if (ed->mode == MODE_PICKER) editor_wake(ed);
}

// The slot of the file at `path`, under whatever spelling: the one it was
// read into, or a new one it is being read into. NULL when every slot is busy with a read; one of them
// is done soon, and a frame is asked for then. The reads of other files that
// are going on are cancelled.
static Status find_file(Editor *ed, Str path, PreviewFile **out) {
    Preview *pv = &ed->preview;
    PreviewFile *f = NULL;
    FileId want;
    Err err = {0};
    isize i;
    Status st;

    *out = NULL;
    for (i = 0; i < PREVIEW_KEPT; i++) {
        PreviewFile *k = &pv->files[i];
        if (k->path.len > 0 && !k->cancelled && str_eq(k->path, path)) {
            k->used = ++pv->clock;
            *out = k;
            return CX_OK;
        }
    }
    st = file_id(ed->scratch, path, &want);
    for (i = 0; i < PREVIEW_KEPT && st == CX_OK; i++) {
        PreviewFile *k = &pv->files[i];
        if (k->has_id && !k->cancelled && k->id.volume == want.volume &&
            k->id.index == want.index) {
            k->used = ++pv->clock;
            *out = k;
            return CX_OK;
        }
    }
    for (i = 0; i < PREVIEW_KEPT; i++) {
        PreviewFile *k = &pv->files[i];
        if (k->running && !k->cancelled) {
            job_cancel(k->job);
            k->cancelled = true;
        }
        if (k->running) continue;
        if (!f || k->path.len == 0 || (f->path.len > 0 && k->used < f->used)) f = k;
    }
    if (!f) return CX_OK;
    release_file(f);
    if (!f->arena.base) TRY(arena_init(&f->arena, PREVIEW_ARENA_SIZE));
    arena_reset(&f->arena);
    TRY(str_copy(&f->arena, path, &f->path));
    f->has_id = st == CX_OK;
    f->id = f->has_id ? want : (FileId){0};
    f->bytes_from = arena_mark(&f->arena);
    f->editor = ed;
    f->used = ++pv->clock;
    f->running = true;
    if (!ed->loop) {
        read_work(NULL, f);
        read_done(f, false);
    } else {
        st = job_start(ed->loop, read_work, read_done, f, &f->job, &err);
        if (st != CX_OK) {
            f->running = false;
            f->path = (Str){0};
            f->has_id = false;
            return st;
        }
    }
    *out = f;
    return CX_OK;
}

Status preview_render(Editor *ed, Grid *g, i32 x, i32 y, i32 width, i32 height) {
    Preview *pv = &ed->preview;
    const PickerItem *item = picker_selected(&ed->picker);
    PickerPlace where = {0, {0}, -1, 0};
    Document *d = NULL;
    PreviewFile *f = NULL;
    Buffer *b;
    Str title = {0}, note = {0};
    i32 inner_width = width - 2, inner_height = height - 2;

    if (item) TRY(ed->picker.place(ed, item, &where));
    if (where.buffer_id == 0 && where.path.len > 0) {
        if (!str_eq(where.path, pv->resolved_path)) {
            pv->resolved_path = (Str){0};
            if (!pv->arena.base) TRY(arena_init(&pv->arena, MB(1)));
            arena_reset(&pv->arena);
            b = editor_buffer_for_path(ed, where.path);
            pv->resolved_buffer = b ? b->id : 0;
            TRY(str_copy(&pv->arena, where.path, &pv->resolved_path));
        }
        where.buffer_id = pv->resolved_buffer;
    }
    if (where.buffer_id != 0) {
        b = editor_buffer_by_id(ed, where.buffer_id);
        if (b) d = &b->doc;
        if (b) title = editor_buffer_name(b);
    } else if (where.path.len > 0) {
        title = where.path;
        TRY(find_file(ed, where.path, &f));
        if (f && f->ready && f->note[0] == 0) {
            d = &f->doc;
        } else {
            note = f && f->ready ? str_from_cstr(f->note) : S("Reading");
        }
    }

    grid_fill(g, x, y, width, height, ed->theme.text);
    TRY(grid_put_frame(g, x, y, width, height, editor_display_path(ed, title),
                       ed->theme.picker_border));
    if (inner_width < 1 || inner_height < 1) return CX_OK;
    if (note.len > 0) {
        TRY(grid_put_text_within(g, x + 2, y + 1, inner_width - 2, note, ed->theme.picker_border,
                                 NULL));
    }
    if (d) {
        Rope text = d->text;
        isize line = where.line > text.newlines ? text.newlines : where.line;
        isize pos = line >= 0 ? rope_line_to_byte(text, line) : 0;
        // The line is marked as the cursor's line is; the cursor itself is
        // drawn as plain text, as in insert mode.
        TextColumns cols = {ed->tab_width, ed->ambiguous_wide};
        ViewOptions options = {cols,
                               true,
                               true,
                               line >= 0,
                               NULL,
                               0,
                               ed->picker.search,
                               VIEW_WHITESPACE_NONE,
                               0,
                               false,
                               NULL,
                               0,
                               false,
                               ed->rainbow_brackets,
                               false};
        View view = {.gutters = &ed->gutters};
        ViewCursor cursor;
        Selection at;
        // A preview that cannot be coloured is drawn plain, and opening the
        // file says why: nothing is said here.
        Status parsed = editor_update_syntax(ed, d, NULL), coloured;
        if (line >= 0) {
            isize end = text_line_end(text, pos);
            if (where.column > 0) {
                pos = text_cluster_start(text, pos + where.column < end ? pos + where.column : end);
            }
            view_align(&view, d, pos, inner_height / 2, inner_width, cols, false);
            if (where.column > 0) {
                view_scroll_to(&view, d, pos, inner_width, inner_height, cols, 0, false);
                if (view.left_column > 0) {
                    view_center_column(&view, d, pos, inner_width, cols);
                }
            }
        }
        TRY(selection_point(ed->scratch, pos, &at));
        TRY(view_render(&view, d, &at, &ed->theme, ed->scratch, options, g, x + 1, y + 1,
                        inner_width, inner_height, &cursor, &coloured));
        (void)parsed;
        (void)coloured;
    }
    return CX_OK;
}

void preview_forget(Editor *ed) {
    Preview *pv = &ed->preview;
    isize i;
    for (i = 0; i < PREVIEW_KEPT; i++) {
        PreviewFile *f = &pv->files[i];
        if (!f->running) {
            release_file(f);
        } else if (!f->cancelled) {
            job_cancel(f->job);
            f->cancelled = true;
        }
    }
    pv->resolved_path = (Str){0};
    pv->resolved_buffer = 0;
}

isize preview_running(const Editor *ed) {
    isize i, running = 0;
    for (i = 0; i < PREVIEW_KEPT; i++) running += ed->preview.files[i].running;
    return running;
}

void preview_destroy(Editor *ed) {
    Preview *pv = &ed->preview;
    isize i;
    ASSERT(preview_running(ed) == 0);
    for (i = 0; i < PREVIEW_KEPT; i++) {
        release_file(&pv->files[i]);
        if (pv->files[i].arena.base) arena_destroy(&pv->files[i].arena);
    }
    if (pv->arena.base) arena_destroy(&pv->arena);
    pv->resolved_path = (Str){0};
}
