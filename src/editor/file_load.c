#include "editor/file_load.h"

#include "core/encoding.h"
#include "core/rope.h"
#include "core/str.h"
#include "core/text.h"
#include "core/utf8.h"
#include "editor/document.h"
#include "editor/editor.h"
#include "platform/job.h"
#include "platform/loop.h"

// How much is read from the file at once.
#define FILE_LOAD_CHUNK ((isize)KB(64))
// What a record's arena holds: the path, the buffer it reads into, and a
// chunk decoded (at most three bytes of UTF-8 for each byte read).
#define FILE_LOAD_ARENA_BYTES MB(1)

struct FileLoad {
    Editor *ed;
    Document *owner; // NULL once the document has gone
    Job *job;        // the step being read; NULL before there is a loop
    FileStat disk;   // the file when it was opened
    i64 shown_bytes; // how much of the file the document has been given
    // The worker's while a step runs, read by `done` after it.
    RopePool *ropes;
    Arena arena;
    Str path;
    u8 *buffer; // FILE_LOAD_CHUNK bytes
    File file;
    bool sniffed; // the start of the file has been looked at
    Encoding encoding;
    isize bom_len;
    u8 carry[UTF8_MAX_BYTES]; // the start of a character the next chunk finishes
    isize carry_len;
    i64 read_bytes;
    bool at_end;
    bool again; // the piece is from the start of the file, read again
    Rope piece;
    isize goto_line; // 0, or where the cursor is to go (file_load_goto)
    isize goto_column;
    u64 goto_changes; // the document's `selection_changes` when it was asked for
    Status status;
    Err err;
};

// Lets go of everything the record holds, and of the record.
static void load_free(FileLoad *load) {
    rope_release(&load->piece);
    file_close(&load->file);
    arena_destroy(&load->arena);
    pool_free(&load->ed->file_loads.pool, load);
}

// Reads up to `step_bytes` more of the file (or the rest of it) into
// `load->piece`, judging and converting the encoding as it goes. `job` is
// NULL when called synchronously from file_load_prime.
static void read_step(FileLoad *load, i64 step_bytes, Job *job) {
    i64 step_end = load->read_bytes + step_bytes;
    RopeBuilder builder;
    Status st = CX_OK, finish;

    rope_builder_init(&builder, load->ropes);
    if (!load->file.open) {
        st = file_open(&load->arena, load->path, FILE_READ, &load->file, &load->err);
    }
    while (st == CX_OK && !load->at_end && load->read_bytes < step_end &&
           !(job && job_is_cancelled(job))) {
        ArenaMark mark = arena_mark(&load->arena);
        isize len = load->carry_len, got = 1, skip = 0, used, bad;
        Str bytes, text;
        memcpy(load->buffer, load->carry, (usize)load->carry_len);
        while (st == CX_OK && got > 0 && len < FILE_LOAD_CHUNK) {
            st = file_read(&load->file, load->buffer + len, FILE_LOAD_CHUNK - len, &got);
            len += got;
            load->read_bytes += got;
        }
        if (st != CX_OK) break;
        if (!load->sniffed) {
            load->encoding = encoding_sniff((Str){load->buffer, len}, &load->bom_len);
            load->sniffed = true;
            skip = load->bom_len;
        }
        bytes = (Str){load->buffer + skip, len - skip};
        used = got == 0 ? bytes.len : encoding_whole_prefix(load->encoding, bytes);
        text = (Str){bytes.ptr, used};
        if (load->encoding == ENCODING_UTF8 && load->bom_len == 0 && !utf8_is_valid(text)) {
            st = CX_ERR_ENCODING;
        } else {
            st = encoding_decode(&load->arena, load->encoding, text, &text, &bad);
        }
        if (st == CX_ERR_ENCODING) {
            // Not wholly in the encoding it was taken for: the whole file again,
            // in the one encoding_detect would try next.
            Rope dropped;
            load->encoding =
                load->encoding == ENCODING_UTF8 ? ENCODING_WINDOWS_1252 : ENCODING_UTF8;
            load->bom_len = 0;
            load->carry_len = 0;
            load->read_bytes = 0;
            load->again = true;
            step_end = step_bytes;
            file_close(&load->file);
            st = rope_builder_finish(&builder, &dropped);
            rope_release(&dropped);
            if (st == CX_OK) {
                st = file_open(&load->arena, load->path, FILE_READ, &load->file, &load->err);
            }
            arena_rewind(mark);
            continue;
        }
        if (st == CX_OK) st = rope_builder_append(&builder, text);
        load->carry_len = bytes.len - used;
        memcpy(load->carry, bytes.ptr + used, (usize)load->carry_len);
        load->at_end = got == 0;
        arena_rewind(mark);
    }
    finish = rope_builder_finish(&builder, &load->piece);
    load->status = st == CX_OK ? finish : st;
}

// On a worker thread: reads more of the file into `piece`, using a larger
// step once the first pieces are in so very large files finish quickly.
static void load_work(Job *job, void *user) {
    FileLoad *load = user;
    i64 step_bytes = load->read_bytes >= 2 * FILE_LOAD_STEP_BYTES ? 4 * FILE_LOAD_STEP_BYTES
                                                                 : FILE_LOAD_STEP_BYTES;
    read_step(load, step_bytes, job);
}

static void load_done(void *user, bool cancelled);

static Status start_step(FileLoad *load, Err *err) {
    Status st = job_start(load->ed->loop, load_work, load_done, load, &load->job, err);
    if (st == CX_OK) load->ed->file_loads.running++;
    return st;
}

static Status apply_piece(FileLoad *load, Editor *ed, Document *d, Status st, bool at_end) {
    if (d->selection_changes != load->goto_changes) load->goto_line = 0;
    if (st == CX_OK) st = document_load_piece(d, &load->piece, load->again);
    if (st == CX_OK && load->goto_line != 0 &&
        (at_end || (load->goto_line > 0 && d->text.newlines >= load->goto_line))) {
        isize line = load->goto_line > 0
                         ? load->goto_line
                         : rope_byte_to_line(d->text, text_last_line_start(d->text)) + 1;
        Status placed = editor_place_cursor(ed, d, line, load->goto_column);
        if (placed != CX_OK) {
            editor_message(ed, true, "cannot move to line %d of the file: %s", (int)line,
                           status_name(placed));
        }
        load->goto_line = 0;
    }
    load->goto_changes = d->selection_changes;
    load->again = false;
    load->shown_bytes = load->read_bytes;
    return st;
}

static Status finish_load(FileLoad *load, Editor *ed, Document *d, Status st) {
    if (st == CX_OK) {
        st = document_load_end(d, true, load->encoding, load->bom_len > 0, &load->disk,
                               ed->now_ms);
        if (st == CX_OK && text_is_binary(d->text)) {
            editor_message_at(ed, MESSAGE_WARNING, "Binary file: '%.*s'", (int)d->path.len,
                              (const char *)d->path.ptr);
        }
        if (st == CX_OK) undo_log_attach(ed, d);
    } else {
        Status ended = document_load_end(d, false, load->encoding, load->bom_len > 0,
                                         &load->disk, ed->now_ms);
        (void)ended; // the text stays partial either way, which is what is said
    }
    return st;
}

// Back on the main thread: the piece goes to the document, and the next step
// is started; or, at the end or on a failure, the document is told so. What
// the worker left in the record is read before the next step is started:
// from then on it is that step's to write.
static void load_done(void *user, bool cancelled) {
    FileLoad *load = user;
    Editor *ed = load->ed;
    Document *d = load->owner;
    Status st = cancelled ? CX_ERR_CANCELLED : load->status;
    Err err = load->err;
    bool at_end = load->at_end;

    load->job = NULL;
    ed->file_loads.running--;
    if (!d) {
        load_free(load);
        return;
    }
    ed->now_ms = (i64)loop_now_ms(ed->loop);
    st = apply_piece(load, ed, d, st, at_end);
    if (st == CX_OK && !at_end) st = start_step(load, &err);
    if (st == CX_OK && !at_end) {
        editor_wake(ed);
        return;
    }
    st = finish_load(load, ed, d, st);
    if (st != CX_OK && st != CX_ERR_CANCELLED) {
        editor_message(ed, true, "'%.*s' could not be read whole (%s): it cannot be changed",
                       (int)d->path.len, (const char *)d->path.ptr,
                       err.msg[0] ? err.msg : status_name(st));
    }
    load_free(load);
    if (st != CX_ERR_CANCELLED) editor_wake(ed);
}

Status file_load_start(Editor *ed, Document *d, Str path, const FileStat *disk, Err *err) {
    FileLoads *all = &ed->file_loads;
    FileLoad *load;
    Status st;

    if (!all->pool_ready) {
        pool_init(&all->pool, ed->perm, sizeof(FileLoad), _Alignof(FileLoad));
        all->pool_ready = true;
    }
    load = pool_alloc_zero(&all->pool);
    if (!load) return ERR(err, CX_ERR_OOM, "cannot start reading '%.*s'", (int)path.len,
                          (const char *)path.ptr);
    load->ed = ed;
    load->owner = d;
    load->disk = *disk;
    load->ropes = d->ropes;
    load->piece = rope_empty(d->ropes);
    st = arena_init(&load->arena, FILE_LOAD_ARENA_BYTES);
    if (st == CX_OK) st = str_copy(&load->arena, path, &load->path);
    if (st == CX_OK) {
        load->buffer = ARENA_ARRAY(&load->arena, u8, FILE_LOAD_CHUNK);
        if (!load->buffer) st = CX_ERR_OOM;
    }
    if (st != CX_OK) {
        load_free(load);
        return ERR(err, st, "cannot start reading '%.*s'", (int)path.len, (const char *)path.ptr);
    }
    st = ed->loop ? start_step(load, err) : CX_OK;
    if (st != CX_OK) {
        load_free(load);
        return st;
    }
    st = document_load_begin(d, path, load, err);
    if (st != CX_OK) file_load_cancel(load);
    return st;
}

void file_load_resume(Editor *ed) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Document *d = &ed->buffers[i]->doc;
        FileLoad *load = d->load;
        Err err = {0};
        Status st, ended;
        if (!load || load->job) continue;
        st = start_step(load, &err);
        if (st == CX_OK) continue;
        ended = document_load_end(d, false, ENCODING_UTF8, false, &load->disk, ed->now_ms);
        (void)ended; // the text stays partial either way, which is what is said
        editor_message(ed, true, "'%.*s' could not be read (%s)", (int)d->path.len,
                       (const char *)d->path.ptr, err.msg[0] ? err.msg : status_name(st));
        load_free(load);
    }
}

Status file_load_prime(Editor *ed, Document *d, Err *err) {
    FileLoad *load = d ? d->load : NULL;
    Status st;
    if (!load || load->job || d->text.len > 0) return CX_OK;
    read_step(load, FILE_LOAD_PRIME_BYTES, NULL);
    st = apply_piece(load, ed, d, load->status, load->at_end);
    if (st == CX_OK && !load->at_end) return CX_OK;
    st = finish_load(load, ed, d, st);
    if (st != CX_OK) {
        Err detail = load->err;
        Status reported = ERR(err, st, "cannot read '%.*s': %s", (int)d->path.len,
                              (const char *)d->path.ptr,
                              detail.msg[0] ? detail.msg : status_name(st));
        load_free(load);
        return reported;
    }
    load_free(load);
    return CX_OK;
}

bool file_load_seeking(const FileLoad *load) {
    return load && load->goto_line != 0;
}

void file_load_goto(FileLoad *load, const Document *d, isize line, isize column) {
    load->goto_line = line;
    load->goto_column = column;
    load->goto_changes = d->selection_changes;
}

void file_load_cancel(FileLoad *load) {
    load->owner = NULL;
    if (load->job) {
        job_cancel(load->job);
    } else {
        load_free(load);
    }
}

i32 file_load_percent(const FileLoad *load) {
    i64 percent = load->disk.size > 0 ? load->shown_bytes * 100 / load->disk.size : 0;
    return (i32)(percent > 99 ? 99 : percent);
}

isize file_load_lines_expected(const FileLoad *load, isize lines) {
    if (load->shown_bytes <= 0 || load->disk.size <= load->shown_bytes) return lines;
    return (isize)((double)lines * (double)load->disk.size / (double)load->shown_bytes);
}
