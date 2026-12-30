#include "editor/which_key.h"

#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/editor.h"
#include "editor/info_box.h"

// More keys under one prefix than this are not listed.
#define WHICH_KEY_ROWS_MAX 128

// More text of a register's first value than this is cut short.
#define REGISTER_PREVIEW_BYTES 40

// Whether hints are due: a key sequence is half typed, or a register's name
// is awaited.
static bool pending(const Editor *ed) {
    return ed->key_state != 0 || (oil_focused(ed) && ed->oil_key_state != 0) ||
           command_awaits_register(ed);
}

void which_key_stop(Editor *ed) {
    if (ed->which_key.timer) loop_timer_cancel(ed->which_key.timer);
    ed->which_key.timer = NULL;
}

static void on_delay_over(void *user) {
    Editor *ed = user;
    which_key_stop(ed);
    ed->which_key.shown = pending(ed);
    if (ed->which_key.shown) editor_wake(ed);
}

void which_key_after_key(Editor *ed) {
    WhichKey *w = &ed->which_key;
    if (!w->enabled || !pending(ed)) {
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
    if (loop_timer_start(ed->loop, (u64)w->delay_ms, 0, on_delay_over, ed, &w->timer, NULL) !=
        CX_OK) {
        w->shown = true; // better at once than never
    }
}

Status which_key_describe(const Editor *ed, const Keymap *km, const KeymapNode *node,
                          StrBuf *out) {
    isize i;
    if (node->command == KEYMAP_NO_COMMAND) {
        const KeymapNode *under[1];
        isize more = keymap_children(km, (i32)(node - km->items), under, 1);
        if (node->name.len > 0) {
            return strbuf_appendf(out, "+%.*s", (int)node->name.len, (const char *)node->name.ptr);
        }
        return strbuf_appendf(out, "+%d key%s", (int)more, more == 1 ? "" : "s");
    }
    if (node->name.len > 0) return strbuf_append(out, node->name);
    if (node->command >= 0) {
        CommandInfo info = command_info(ed, node->command);
        return strbuf_append(out, str_from_cstr(info.available ? info.doc : info.name));
    }
    // A binding from the configuration that runs several steps.
    {
        const Action *action = &ed->actions.items[ACTION_ID_FIRST - node->command];
        for (i = 0; i < action->count; i++) {
            const ActionStep *step = &action->steps[i];
            if (i > 0) TRY(strbuf_append(out, S(", ")));
            if (step->command == ACTION_KEYS) {
                TRY(strbuf_append_byte(out, '@'));
                TRY(key_format_sequence(step->keys, step->key_count, out));
            } else if (step->command >= 0) {
                TRY(strbuf_append(out, str_from_cstr(command_info(ed, step->command).name)));
            } else {
                TRY(strbuf_append_byte(out, ':'));
                TRY(strbuf_append(out, step->typed));
            }
        }
    }
    return CX_OK;
}

// Orders places in the registers' slots by the names of the registers there.
static int compare_register_names(const void *a, const void *b, void *ctx) {
    const Registers *registers = ctx;
    u32 x = registers->slots[*(const isize *)a].name, y = registers->slots[*(const isize *)b].name;
    return x < y ? -1 : x > y;
}

Status which_key_value_preview(Arena *a, const Str *values, isize count, Str *out) {
    Str first = values[0];
    StrBuf text;
    isize at;

    *out = (Str){0};
    strbuf_init(&text, a);
    for (at = 0; at < first.len; at++) {
        u8 c = first.ptr[at];
        if (text.len >= REGISTER_PREVIEW_BYTES && (c & 0xC0) != 0x80) {
            TRY(strbuf_append(&text, S("...")));
            break;
        }
        if (c == '\n') {
            TRY(strbuf_append(&text, S("\\n")));
        } else if (c == '\t') {
            TRY(strbuf_append(&text, S("\\t")));
        } else if (c == '\r') {
            TRY(strbuf_append(&text, S("\\r")));
        } else if (c < 0x20 || c == 0x7F) {
            TRY(strbuf_append_byte(&text, '^'));
            TRY(strbuf_append_byte(&text, c ^ 0x40));
        } else {
            TRY(strbuf_append_byte(&text, c));
        }
    }
    if (count > 1) TRY(strbuf_appendf(&text, "  (+%d more)", (int)count - 1));
    *out = strbuf_str(&text);
    return CX_OK;
}

Status which_key_register_rows(Editor *ed, InfoRow *rows, isize *out_count) {
    isize held[REGISTERS_MAX];
    isize count = 0, i;

    *out_count = 0;
    for (i = 0; i < ed->registers.len; i++) {
        if (ed->registers.slots[i].count > 0 && ed->registers.slots[i].name < REGISTERS_HISTORY_BASE) {
            held[count++] = i;
        }
    }
    sort_array(held, count, sizeof held[0], compare_register_names, &ed->registers);
    for (i = 0; i < count; i++) {
        const RegisterSlot *slot = &ed->registers.slots[held[i]];
        StrBuf key;
        Str text;
        u8 encoded[UTF8_MAX_BYTES];
        isize len = 0;

        TRY(utf8_encode(slot->name, encoded, &len));
        strbuf_init(&key, ed->scratch);
        TRY(strbuf_append(&key, (Str){encoded, len}));
        TRY(which_key_value_preview(ed->scratch, slot->values, slot->count, &text));
        rows[i] = (InfoRow){strbuf_str(&key), text};
    }
    *out_count = count;
    return CX_OK;
}

static Status append_keymap_rows(const Editor *ed, const Keymap *km, i32 state,
                                 InfoRow rows[WHICH_KEY_ROWS_MAX],
                                 StrBuf keys[WHICH_KEY_ROWS_MAX],
                                 const KeymapNode *first[WHICH_KEY_ROWS_MAX], isize *io_shown) {
    const KeymapNode *children[WHICH_KEY_ROWS_MAX];
    isize count = keymap_children(km, state, children, WHICH_KEY_ROWS_MAX), i, k;
    isize placeholder = command_find(S("not_implemented"));
    isize start = *io_shown, shown = start;

    if (count > WHICH_KEY_ROWS_MAX) count = WHICH_KEY_ROWS_MAX;
    // The keymap keeps a prefix's keys newest first; shown in the order
    // they were bound, related keys stay together as the default table
    // has them. Keys that run the same command, described the same, share
    // a line.
    for (i = count - 1; i >= 0; i--) {
        i32 command = children[i]->command;
        StrBuf text;
        // Keys kept for features still to come say only that: not worth a line.
        if (command == placeholder && placeholder >= 0) continue;
        // A key that was unbound leaves a node that leads nowhere.
        if (command == KEYMAP_NO_COMMAND && children[i]->first_child == 0) continue;
        k = start;
        while (k < shown && (command == KEYMAP_NO_COMMAND || first[k]->command != command ||
                             !str_eq(first[k]->name, children[i]->name))) {
            k++;
        }
        if (k < shown) {
            TRY(strbuf_append(&keys[k], S(", ")));
            TRY(key_format(children[i]->key, &keys[k]));
            continue;
        }
        if (shown >= WHICH_KEY_ROWS_MAX) break;
        strbuf_init(&keys[shown], ed->scratch);
        TRY(key_format(children[i]->key, &keys[shown]));
        strbuf_init(&text, ed->scratch);
        TRY(which_key_describe(ed, km, children[i], &text));
        first[shown] = children[i];
        rows[shown++].text = strbuf_str(&text);
    }
    for (i = start; i < shown; i++) rows[i].key = strbuf_str(&keys[i]);
    *io_shown = shown;
    return CX_OK;
}

static Status oil_help_rows(const Editor *ed, InfoRow rows[WHICH_KEY_ROWS_MAX], isize *out_shown) {
    StrBuf keys[WHICH_KEY_ROWS_MAX];
    const KeymapNode *first[WHICH_KEY_ROWS_MAX];
    isize shown = 0, parent_id = command_find(S("oil_parent")), i;
    bool has_parent = false;

    *out_shown = 0;
    TRY(append_keymap_rows(ed, &ed->keymaps[KEYMAP_OIL], 0, rows, keys, first, &shown));
    for (i = 0; i < shown; i++) {
        if (parent_id >= 0 && first[i]->command == (i32)parent_id) has_parent = true;
    }
    if (!has_parent && parent_id >= 0 && shown < WHICH_KEY_ROWS_MAX) {
        StrBuf parent_keys;
        strbuf_init(&parent_keys, ed->scratch);
        TRY(keymap_keys_of(&ed->keymaps[MODE_NORMAL], (i32)parent_id, 3, &parent_keys));
        if (parent_keys.len > 0) {
            CommandInfo info = command_info(ed, parent_id);
            rows[shown++] = (InfoRow){strbuf_str(&parent_keys), str_from_cstr(info.doc)};
        }
    }
    if (shown < WHICH_KEY_ROWS_MAX) {
        rows[shown++] = (InfoRow){S(":w"), S("Confirm and apply changes")};
    }
    if (shown < WHICH_KEY_ROWS_MAX) {
        rows[shown++] = (InfoRow){S(":w!"), S("Apply changes without asking")};
    }
    if (shown < WHICH_KEY_ROWS_MAX) {
        rows[shown++] = (InfoRow){S(":rl"), S("Reload directory")};
    }
    *out_shown = shown;
    return CX_OK;
}

Status which_key_render(Editor *ed, Grid *g, LayerFrame *f) {
    const Keymap *km;
    InfoRow rows[WHICH_KEY_ROWS_MAX];
    StrBuf keys[WHICH_KEY_ROWS_MAX];
    const KeymapNode *first[WHICH_KEY_ROWS_MAX]; // the key each row was made for
    isize shown = 0;
    i32 state;
    const Key *seq;
    isize seq_count;
    Str group;
    StrBuf title;
    i32 height = editor_view_height(ed);
    bool awaiting = command_awaits_register(ed);
    bool in_oil_km;

    (void)f;
    if (ed->which_key.registers_listed || (awaiting && ed->which_key.enabled && ed->which_key.shown)) {
        TRY(which_key_register_rows(ed, rows, &shown));
        return info_box_render(awaiting ? S("register") : S("registers"), rows, shown, &ed->theme,
                               ed->scratch, g, 0, editor_view_top(ed), ed->width, height);
    }
    if (ed->which_key.oil_listed && oil_is_buffer(ed->buffer)) {
        TRY(oil_help_rows(ed, rows, &shown));
        return info_box_render(S("oil"), rows, shown, &ed->theme, ed->scratch, g, 0,
                               editor_view_top(ed), ed->width, height);
    }
    in_oil_km = oil_focused(ed) && ed->oil_key_state != 0;
    if (!ed->which_key.enabled || !ed->which_key.shown || (!in_oil_km && ed->key_state == 0)) {
        return CX_OK;
    }
    km = in_oil_km ? &ed->keymaps[KEYMAP_OIL] : &ed->keymaps[ed->mode];
    state = in_oil_km ? ed->oil_key_state : ed->key_state;
    seq = in_oil_km ? ed->oil_pending_keys : ed->pending_keys;
    seq_count = in_oil_km ? ed->oil_pending_count : ed->pending_count;
    TRY(append_keymap_rows(ed, km, state, rows, keys, first, &shown));
    // The keys typed so far, and the name of their group, as the title.
    strbuf_init(&title, ed->scratch);
    TRY(key_format_sequence(seq, seq_count, &title));
    group = km->items[state].name;
    if (group.len == 0 && in_oil_km) group = S("Oil");
    if (group.len > 0) {
        TRY(strbuf_appendf(&title, ": %.*s", (int)group.len, (const char *)group.ptr));
    }
    if (!in_oil_km && oil_is_buffer(ed->buffer)) TRY(strbuf_append(&title, S(" (oil)")));
    if (!in_oil_km && ed->sticky_state != 0) {
        TRY(strbuf_append(&title, S(" (stays until esc)")));
    }
    return info_box_render(strbuf_str(&title), rows, shown, &ed->theme, ed->scratch, g, 0,
                           editor_view_top(ed), ed->width, height);
}
