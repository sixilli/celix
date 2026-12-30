#include "editor/recovery.h"

#include "core/log.h"
#include "core/path.h"
#include "core/rope.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/editor.h"
#include "platform/file.h"
#include "platform/os.h"

Status recovery_path(Arena *a, Str path, Str *out) {
    return str_concat(a, path, S(RECOVERY_SUFFIX), out);
}

Status recovery_write_all(Editor *ed, Str scratch_dir, isize *out_written) {
    Status first = CX_OK;
    isize i;
    *out_written = 0;
    for (i = 0; i < ed->buffer_count; i++) {
        const Buffer *b = ed->buffers[i];
        const Document *d = &b->doc;
        ArenaMark mark = arena_mark(ed->scratch);
        Str name = d->path, target = {0};
        File file = {0};
        Err err = {0};
        Status st = CX_OK;

        if (oil_is_buffer(b) || !document_is_modified(d)) continue;
        if (d->path.len > 0) {
            st = recovery_path(ed->scratch, d->path, &target);
        } else if (scratch_dir.len == 0) {
            name = S("a buffer with no file");
            st = ERR(&err, CX_ERR_NOT_FOUND, "there is no directory to put it in");
        } else {
            StrBuf file_name;
            strbuf_init(&file_name, ed->scratch);
            name = S("a buffer with no file");
            st = strbuf_appendf(&file_name, "scratch-%lld-%d" RECOVERY_SUFFIX,
                                (long long)os_process_id(), (int)b->id);
            if (st == CX_OK) {
                st = path_join(ed->scratch, scratch_dir, strbuf_str(&file_name), &target);
            }
        }
        if (st == CX_OK) st = file_open(ed->scratch, target, FILE_CREATE, &file, &err);
        if (st == CX_OK && d->path.len > 0) {
            // Before the text, so that a private file's text is never in a
            // file others may read.
            st = file_copy_permissions(ed->scratch, d->path, &file, &err);
            if (st == CX_ERR_NOT_FOUND) st = CX_OK;
        }
        if (st == CX_OK) {
            RopeIter it;
            Str chunk;
            isize chunk_start;
            rope_iter_init(&it, d->text, 0);
            while (st == CX_OK && rope_iter_next(&it, &chunk, &chunk_start)) {
                st = file_write(&file, chunk);
            }
            if (st == CX_OK) st = file_flush(&file);
        }
        file_close(&file);
        if (st == CX_OK) {
            (*out_written)++;
            log_write(&ed->log, LOG_WARN, "the unsaved changes of %.*s are in %.*s", (int)name.len,
                      (const char *)name.ptr, (int)target.len, (const char *)target.ptr);
        } else {
            log_write(&ed->log, LOG_ERROR, "the unsaved changes of %.*s could not be kept: %s",
                      (int)name.len, (const char *)name.ptr,
                      err.msg[0] ? err.msg : status_name(st));
            if (first == CX_OK) first = st;
        }
        arena_rewind(mark);
    }
    return first;
}

static void write_on_panic(void *user, const char *expr, const char *file, int line) {
    Recovery *r = user;
    isize written;
    Status st;
    if (!thread_is_self(r->owner)) return;
    log_write(&r->ed->log, LOG_ERROR, "%s:%d: assertion failed: %s", file, line, expr);
    // Each failure has a line in the log already; there is no one else to tell.
    st = recovery_write_all(r->ed, r->scratch_dir, &written);
    (void)st;
    editor_log_flush(r->ed);
}

void recovery_arm(Recovery *r, Editor *ed, Str scratch_dir) {
    *r = (Recovery){ed, scratch_dir, thread_self(), true};
    panic_add_hook(write_on_panic, r);
}

void recovery_disarm(Recovery *r) {
    if (!r->armed) return;
    panic_remove_hook(write_on_panic, r);
    r->armed = false;
}
