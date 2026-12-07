#include "editor/which_key.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/info_box.h"

// More keys under one prefix than this are not listed.
#define WHICH_KEY_ROWS_MAX 128

void which_key_stop(Editor *ed) {
    if (ed->which_key.timer) loop_timer_cancel(ed->which_key.timer);
    ed->which_key.timer = NULL;
}

static void on_delay_over(void *user) {
    Editor *ed = user;
    which_key_stop(ed);
    ed->which_key.shown = ed->key_state != 0;
    if (ed->which_key.shown) editor_wake(ed);
}

void which_key_after_key(Editor *ed) {
    WhichKey *w = &ed->which_key;
    Err err = {0};
    if (!w->enabled || ed->key_state == 0) {
        // Nothing half typed (or no hints wanted): nothing to show, and
        // nothing to wait for.
        which_key_stop(ed);
        w->shown = false;
        return;
    }
    if (w->shown || w->timer) return; // already up, or on its way, for this sequence
    if (w->delay_ms == 0 || !ed->loop) {
        // Nothing to wait with before the loop runs: shown at once.
        w->shown = true;
        return;
    }
    if (loop_timer_start(ed->loop, (u64)w->delay_ms, 0, on_delay_over, ed, &w->timer, &err) !=
        CX_OK) {
        w->timer = NULL;
        w->shown = true; // better at once than never
    }
}

// What a key does: its command's description; for a binding of several
// steps, the steps; for a key that leads to more keys, how many.
static Status describe(Editor *ed, const Keymap *km, const KeymapNode *node, StrBuf *out) {
    isize i;
    if (node->command == KEYMAP_NO_COMMAND) {
        const KeymapNode *under[1];
        isize more = keymap_children(km, (i32)(node - km->items), under, 1);
        return strbuf_appendf(out, "+%d more key%s", (int)more, more == 1 ? "" : "s");
    }
    if (node->command < command_count()) {
        return strbuf_append(out, str_from_cstr(command_at(node->command)->doc));
    }
    // A binding from the configuration that runs several steps.
    {
        const Action *action = &ed->actions.items[node->command - command_count()];
        for (i = 0; i < action->count; i++) {
            const ActionStep *step = &action->steps[i];
            if (i > 0) TRY(strbuf_append(out, S(", ")));
            if (step->command >= 0) {
                TRY(strbuf_append(out, str_from_cstr(command_at(step->command)->name)));
            } else {
                TRY(strbuf_append_byte(out, ':'));
                TRY(strbuf_append(out, step->typed));
            }
        }
    }
    return CX_OK;
}

Status which_key_render(Editor *ed, Grid *g) {
    const Keymap *km = &ed->keymaps[ed->mode];
    const KeymapNode *children[WHICH_KEY_ROWS_MAX];
    InfoRow rows[WHICH_KEY_ROWS_MAX];
    isize count, shown = 0, i;
    isize placeholder = command_find(S("not_implemented"));
    StrBuf title;
    i32 height = editor_view_height(ed);

    if (!ed->which_key.enabled || !ed->which_key.shown || ed->key_state == 0) return CX_OK;
    count = keymap_children(km, ed->key_state, children, WHICH_KEY_ROWS_MAX);
    if (count > WHICH_KEY_ROWS_MAX) count = WHICH_KEY_ROWS_MAX;
    for (i = 0; i < count; i++) {
        StrBuf key, text;
        // Keys kept for features still to come say only that: not worth a line.
        if (children[i]->command == placeholder && placeholder >= 0) continue;
        strbuf_init(&key, ed->scratch);
        TRY(key_format(children[i]->key, &key));
        strbuf_init(&text, ed->scratch);
        TRY(describe(ed, km, children[i], &text));
        rows[shown++] = (InfoRow){strbuf_str(&key), strbuf_str(&text)};
    }
    // The keymap keeps a prefix's keys newest first; shown in the order
    // they were bound, related keys stay together as the default table
    // has them.
    for (i = 0; i < shown / 2; i++) {
        InfoRow swap = rows[i];
        rows[i] = rows[shown - 1 - i];
        rows[shown - 1 - i] = swap;
    }
    // The keys typed so far, as the title.
    strbuf_init(&title, ed->scratch);
    for (i = 0; i < ed->pending_count; i++) {
        if (i > 0) TRY(strbuf_append_byte(&title, ' '));
        TRY(key_format(ed->pending_keys[i], &title));
    }
    return info_box_render(strbuf_str(&title), rows, shown, &ed->theme, ed->scratch, g, 0, 0,
                           ed->width, height);
}
