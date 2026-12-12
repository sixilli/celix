#include "editor/auto_save.h"

#include "editor/command.h"
#include "editor/editor.h"
#include "platform/loop.h"

// How often idle buffers are looked at: a quarter of the delay, between
// these.
#define AUTO_SAVE_TICK_MIN_MS 50
#define AUTO_SAVE_TICK_MAX_MS 1000

// Writes the buffers with changes and a file: all of them, or with
// `idle_only` the ones left unchanged for `auto-save-delay`. Returns whether
// anything was written or said.
static bool auto_save_run(Editor *ed, bool idle_only) {
    bool touched = false;
    isize i;

    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        AutoSaveState *s = &b->auto_save;
        Err err = {0};
        Status st;

        if (!document_is_modified(&b->doc)) {
            s->told = false;
            s->failed_changes = 0;
            continue;
        }
        if (b->doc.path.len == 0) continue;
        if (idle_only) {
            if (s->changes != b->doc.changes) {
                s->changes = b->doc.changes;
                s->changed_ms = ed->now_ms > 0 ? (u64)ed->now_ms : 0;
                continue;
            }
            if (s->failed_changes == b->doc.changes ||
                (u64)ed->now_ms < s->changed_ms + (u64)ed->auto_save_delay_ms) {
                continue;
            }
        }
        st = command_write_buffer(ed, b, false, &err);
        touched = true;
        if (st == CX_OK) {
            s->told = false;
            s->failed_changes = 0;
        } else {
            s->failed_changes = b->doc.changes;
            if (!s->told) {
                editor_message(ed, true, "Auto-save: %s", err.msg);
                s->told = true;
            }
        }
    }
    return touched;
}

static void on_auto_save_tick(void *user) {
    Editor *ed = user;
    ed->now_ms = (i64)loop_now_ms(ed->loop);
    if (auto_save_run(ed, true)) editor_wake(ed);
}

void auto_save_update(Editor *ed) {
    u64 tick;
    Status ignored;
    if (ed->auto_save_timer) loop_timer_cancel(ed->auto_save_timer);
    ed->auto_save_timer = NULL;
    if (!ed->loop || ed->auto_save_delay_ms <= 0) return;
    tick = (u64)ed->auto_save_delay_ms / 4;
    if (tick < AUTO_SAVE_TICK_MIN_MS) tick = AUTO_SAVE_TICK_MIN_MS;
    if (tick > AUTO_SAVE_TICK_MAX_MS) tick = AUTO_SAVE_TICK_MAX_MS;
    ignored = loop_timer_start(ed->loop, tick, tick, on_auto_save_tick, ed, &ed->auto_save_timer,
                               NULL);
    (void)ignored; // without a timer the setting does nothing; the editor works as before
}

void auto_save_stop(Editor *ed) {
    if (ed->auto_save_timer) loop_timer_cancel(ed->auto_save_timer);
    ed->auto_save_timer = NULL;
}

bool auto_save_focus_lost(Editor *ed) {
    return ed->auto_save_focus_lost && auto_save_run(ed, false);
}
