#include "editor/editor.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/array.h"
#include "core/grapheme.h"
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/config.h"
#include "editor/cursor.h"
#include "editor/search.h"
#include "platform/file.h"
#include "platform/os.h"

const char *mode_name(Mode mode) {
    switch (mode) {
    case MODE_NORMAL: return "NOR";
    case MODE_INSERT: return "INS";
    case MODE_SELECT: return "SEL";
    case MODE_PROMPT: return "CMD";
    case MODE_PICKER: return "PICK";
    case MODE_COUNT: break;
    }
    return "???";
}

void editor_message(Editor *ed, bool is_error, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ed->message, sizeof ed->message, fmt, ap);
    va_end(ap);
    ed->message_is_error = is_error;
}

// Builds the keymaps from the default bindings table.
static Status bind_defaults(Editor *ed, Err *err) {
    isize i;
    int mode;
    for (mode = 0; mode < MODE_COUNT; mode++) {
        TRY(keymap_init(&ed->keymaps[mode], &ed->config_arena));
    }
    for (i = 0; i < default_binding_count(); i++) {
        const DefaultBinding *b = default_binding_at(i);
        Str keys = {(const u8 *)b->keys, (isize)strlen(b->keys)};
        Str name = {(const u8 *)b->command, (isize)strlen(b->command)};
        isize command = command_find(name);
        if (command < 0) {
            return ERR(err, CX_ERR_NOT_FOUND, "default keymap: no command named '%s'", b->command);
        }
        for (mode = 0; mode < MODE_COUNT; mode++) {
            Status st;
            if (!(b->modes & (1U << mode))) continue;
            st = keymap_bind_text(&ed->keymaps[mode], &ed->config_arena, keys, (i32)command);
            if (st != CX_OK) return ERR(err, st, "default keymap: cannot bind '%s'", b->keys);
        }
    }
    return CX_OK;
}

#define DEFAULT_TAB_WIDTH 4
#define DEFAULT_SCROLLOFF 5
#define CONFIG_FILE_MAX_BYTES MB(4)
// How long a frame spends matching a picker's list before it is drawn
// with the list as it was and the matching carried on afterwards.
#define PICKER_SLICE_NS 4000000U
// How long a frame will wait for the text to be parsed. With an event
// loop, a parse that needs longer goes on in the background, so the wait
// is kept short; without one (tests, mostly) it is this or nothing, and
// the document is left as plain text if it is not enough.
#define PARSE_BUDGET_MS 50
#define PARSE_BUDGET_ALONE_MS 500

// Everything configurable back to how the program ships.
static Status reset_config(Editor *ed, Err *err) {
    arena_reset(&ed->config_arena);
    ed->config = (ConfigReport){0};
    ed->actions.items = NULL;
    ed->actions.len = 0;
    ed->actions.cap = 0;
    ed->tab_width = DEFAULT_TAB_WIDTH;
    ed->scrolloff = DEFAULT_SCROLLOFF;
    ed->line_numbers = VIEW_NUMBERS_ABSOLUTE;
    ed->bufferline = EDITOR_BUFFERLINE_MULTIPLE;
    ed->theme = theme_default();
    which_key_stop(ed);
    ed->which_key = (WhichKey){true, 0, false, NULL};
    // A key sequence half typed against the old keymaps means nothing now.
    ed->key_state = 0;
    ed->pending_count = 0;
    TRY(bind_defaults(ed, err));
    ed->config_is_default = true;
    return CX_OK;
}

// Returns to the defaults unless that is where things already stand, as
// they do when the first configuration is loaded straight after start-up.
// Building the default keymaps is the dearest part of creating an editor;
// there is no call to do it twice on the way to the first frame.
static Status ensure_default_config(Editor *ed, Err *err) {
    if (ed->config_is_default) {
        ed->config = (ConfigReport){0};
        return CX_OK;
    }
    return reset_config(ed, err);
}

// Says in the message line how loading the configuration went, if there is
// anything to say.
static void report_config(Editor *ed) {
    const ConfigReport *r = &ed->config;
    if (r->total == 0) return;
    if (r->items && r->len > 0 && r->items[0].line > 0) {
        editor_message(ed, true, "config line %d: %.*s%s", (int)r->items[0].line,
                       (int)r->items[0].text.len, (const char *)r->items[0].text.ptr,
                       r->total > 1 ? " (and more: celix --health)" : "");
    } else if (r->items && r->len > 0) {
        editor_message(ed, true, "config: %.*s%s", (int)r->items[0].text.len,
                       (const char *)r->items[0].text.ptr,
                       r->total > 1 ? " (and more: celix --health)" : "");
    } else {
        editor_message(ed, true, "config: %d problems (celix --health lists them)", (int)r->total);
    }
}

Status editor_load_config_text(Editor *ed, Str name, Str toml, Err *err) {
    Status st;
    TRY(ensure_default_config(ed, err));
    st = str_copy(&ed->config_arena, name, &ed->config.path);
    if (st == CX_OK) {
        ed->config.found = true;
        ed->config_is_default = false;
        st = config_apply(ed, toml);
    }
    if (st != CX_OK) return ERR(err, st, "cannot apply the configuration");
    report_config(ed);
    return CX_OK;
}

Status editor_load_config(Editor *ed, Str path, Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    Err read_err = {0};
    Str chosen = path, text = {0};
    Status st = CX_OK;

    // The name may be the one held in the arena about to be reset.
    if (path.len > 0) {
        st = str_copy(ed->scratch, path, &chosen);
    } else if (config_default_path(ed->scratch, &chosen) != CX_OK) {
        chosen = (Str){0}; // nowhere to look: the defaults stand
    }
    if (st == CX_OK) st = ensure_default_config(ed, err);
    if (st == CX_OK && chosen.len > 0) st = str_copy(&ed->config_arena, chosen, &ed->config.path);
    if (st != CX_OK) {
        arena_rewind(mark);
        return ERR(err, st, "cannot set up the configuration");
    }
    if (chosen.len == 0) {
        arena_rewind(mark);
        return CX_OK;
    }

    st = file_read_all(ed->scratch, chosen, (isize)CONFIG_FILE_MAX_BYTES, &text, &read_err);
    if (st != CX_OK) {
        // No configuration file is the ordinary case, unless one was named;
        // otherwise say so and carry on with the defaults.
        if (st != CX_ERR_NOT_FOUND || path.len > 0) editor_message(ed, true, "%s", read_err.msg);
        arena_rewind(mark);
        return CX_OK;
    }
    ed->config.found = true;
    ed->config_is_default = false;
    st = config_apply(ed, text);
    arena_rewind(mark);
    if (st != CX_OK) return ERR(err, st, "cannot apply the configuration");
    report_config(ed);
    return CX_OK;
}

// --- Key tapes -------------------------------------------------------------------

static Status tape_push(KeyTape *t, Key key) {
    if (!t->arena.base) TRY(arena_init(&t->arena, MB(64)));
    return ARRAY_PUSH(&t->arena, t, &key);
}

static void tape_clear(KeyTape *t) {
    if (t->arena.base) arena_reset(&t->arena);
    t->items = NULL;
    t->len = 0;
    t->cap = 0;
}

static void tape_destroy(KeyTape *t) {
    if (t->arena.base) arena_destroy(&t->arena);
    *t = (KeyTape){0};
}

// More than anyone means to replay; a replay that asks for replays cannot
// grow past it.
#define REPLAY_KEYS_MAX 1000000

Status editor_replay_keys(Editor *ed, const Key *keys, isize len, isize count) {
    isize at, before, total, i;
    if (len <= 0 || count <= 0) return CX_OK;
    if (!ed->replaying) tape_clear(&ed->replay);
    before = ed->replay.len;
    if (count > (REPLAY_KEYS_MAX - before) / len) {
        editor_message(ed, true, "Too many keys to replay");
        return CX_OK;
    }
    total = len * count;
    // Room at the end first, then open a gap just after the key in hand.
    at = ed->replaying ? ed->replay_at + 1 : 0;
    for (i = 0; i < total; i++) TRY(tape_push(&ed->replay, keys[i % len]));
    ASSERT(ed->replay.items != NULL && at <= before); // keys were just pushed
    memmove(ed->replay.items + at + total, ed->replay.items + at,
            (usize)(before - at) * sizeof(Key));
    for (i = 0; i < total; i++) ed->replay.items[at + i] = keys[i % len];
    return CX_OK;
}

// --- Buffers -------------------------------------------------------------------

// Adds an empty buffer to the list. It is not shown.
static Status buffer_create(Editor *ed, Buffer **out) {
    Buffer *b;
    Status st;
    *out = NULL;
    if (ed->buffer_count == EDITOR_BUFFERS_MAX) return CX_ERR_OVERFLOW;
    b = pool_alloc_zero(&ed->buffer_pool);
    if (!b) return CX_ERR_OOM;
    st = document_init(&b->doc, &ed->ropes, DOCUMENT_HISTORY_SIZE, ed->now_ms);
    if (st != CX_OK) {
        pool_free(&ed->buffer_pool, b);
        return st;
    }
    b->id = ++ed->next_buffer_id;
    ed->buffers[ed->buffer_count++] = b;
    *out = b;
    return CX_OK;
}

// Takes a buffer off the list and gives back what it holds. The caller has
// made sure it is not the one being edited (or is tearing everything down).
static void buffer_destroy(Editor *ed, Buffer *b) {
    isize at = editor_buffer_index(ed, b), i;
    ASSERT(at >= 0);
    for (i = at; i + 1 < ed->buffer_count; i++) ed->buffers[i] = ed->buffers[i + 1];
    ed->buffer_count--;
    jumps_forget_buffer(&ed->jumps, b->id);
    language_servers_closing(ed, b);
    document_destroy(&b->doc);
    pool_free(&ed->buffer_pool, b);
}

Status editor_init(Editor *ed, Arena *perm, Arena *scratch, Err *err) {
    Status st;
    memset(ed, 0, sizeof *ed);
    ed->perm = perm;
    ed->scratch = scratch;
    ed->theme = theme_default();
    ed->tab_width = DEFAULT_TAB_WIDTH;
    ed->scrolloff = DEFAULT_SCROLLOFF;
    ed->line_numbers = VIEW_NUMBERS_ABSOLUTE;
    ed->goal_column = -1;
    ed->width = 80;
    ed->height = 24;
    languages_init(&ed->languages);

    st = arena_init(&ed->rope_arena, GB(16));
    if (st == CX_OK) st = registers_init(&ed->registers);
    if (st == CX_OK) st = arena_init(&ed->config_arena, MB(64));
    if (st == CX_OK) st = arena_init(&ed->prompt_arena, MB(64));
    if (st == CX_OK) st = jumps_init(&ed->jumps);
    if (st != CX_OK) {
        editor_destroy(ed);
        return ERR(err, st, "cannot reserve memory for text");
    }
    rope_pool_init(&ed->ropes, &ed->rope_arena);
    pool_init(&ed->buffer_pool, perm, sizeof(Buffer), _Alignof(Buffer));
    st = editor_new_buffer(ed);
    if (st != CX_OK) {
        editor_destroy(ed);
        return ERR(err, st, "cannot create a document");
    }
    st = reset_config(ed, err);
    if (st != CX_OK) editor_destroy(ed);
    return st;
}

static void stop_picker_timer(Editor *ed) {
    if (ed->picker_timer) loop_timer_cancel(ed->picker_timer);
    ed->picker_timer = NULL;
}

void editor_destroy(Editor *ed) {
    // First, so that closing the buffers below tells no server anything.
    language_servers_destroy(ed);
    which_key_stop(ed);
    grammar_install_destroy(&ed->grammar_install);
    global_search_stop(ed);
    file_picker_stop(ed);
    stop_picker_timer(ed);
    while (ed->buffer_count > 0) buffer_destroy(ed, ed->buffers[ed->buffer_count - 1]);
    ed->buffer = NULL;
    ed->last_buffer = NULL;
    ed->doc = NULL;
    ed->view = NULL;
    // Parses the documents had going in the background have been told to
    // stop; they are waited for, since what they are using is about to go.
    while (ed->loop && (ed->languages.parses_running > 0 || file_picker_running(ed) > 0)) {
        loop_turn(ed->loop);
    }
    file_picker_destroy(ed);
    languages_destroy(&ed->languages); // after the documents: their trees are made by grammars
    if (ed->ropes.nodes.pool.arena) rope_pool_destroy(&ed->ropes);
    arena_destroy(&ed->rope_arena);
    if (ed->registers.arena[0].base) registers_destroy(&ed->registers);
    arena_destroy(&ed->config_arena);
    arena_destroy(&ed->prompt_arena);
    if (ed->jumps.arena.base) jumps_destroy(&ed->jumps);
    picker_destroy(&ed->picker);
    tape_destroy(&ed->macro);
    tape_destroy(&ed->insert);
    tape_destroy(&ed->replay);
    arena_destroy(&ed->paste_arena);
    ed->paste = (StrBuf){0};
    ed->prompt_selection = (Selection){0};
    ed->ropes = (RopePool){0};
}

Status editor_show_buffer(Editor *ed, Buffer *b) {
    if (b == ed->buffer) return CX_OK;
    if (ed->buffer) {
        // What was being typed there becomes an undo step of its own.
        TRY(document_commit(&ed->buffer->doc, ed->now_ms));
        ed->last_buffer = ed->buffer;
    }
    ed->buffer = b;
    ed->doc = &b->doc;
    ed->view = &b->view;
    // Whatever was half done belonged to the other buffer.
    ed->next_key = NULL;
    ed->goal_column = -1;
    // A pattern's command line remembers a selection in the buffer it was
    // opened over; it must not be put back into this one.
    if (ed->mode == MODE_PROMPT) ed->prompt_kind = PROMPT_COMMAND;
    return CX_OK;
}

Status editor_step_buffer(Editor *ed, isize by) {
    isize n = ed->buffer_count;
    isize at = editor_buffer_index(ed, ed->buffer);
    return editor_show_buffer(ed, ed->buffers[((at + by) % n + n) % n]);
}

Status editor_new_buffer(Editor *ed) {
    Buffer *b;
    TRY(buffer_create(ed, &b));
    return editor_show_buffer(ed, b);
}

Status editor_close_buffer(Editor *ed, Buffer *b) {
    if (b == ed->buffer) {
        // Something must take its place before it goes.
        isize at = editor_buffer_index(ed, b);
        Buffer *next = ed->last_buffer;
        if (!next && ed->buffer_count > 1) {
            next = ed->buffers[at + 1 < ed->buffer_count ? at + 1 : at - 1];
        }
        if (!next) TRY(buffer_create(ed, &next));
        TRY(editor_show_buffer(ed, next));
    }
    // Showing another made this one "the last shown": not once it is gone.
    if (ed->last_buffer == b) ed->last_buffer = NULL;
    buffer_destroy(ed, b);
    return CX_OK;
}

// The buffer whose file is `path`, or NULL.
Buffer *editor_buffer_for_path(Editor *ed, Str path) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Str have = ed->buffers[i]->doc.path;
        if (have.len == 0) continue;
        if (str_eq(have, path) || file_same(ed->scratch, have, path)) return ed->buffers[i];
    }
    return NULL;
}

// True for a buffer nobody has done anything with: opening a file from it
// replaces it rather than leaving an empty buffer behind.
static bool buffer_is_untouched(const Buffer *b) {
    return b->doc.path.len == 0 && b->doc.text.len == 0 && !document_is_modified(&b->doc);
}

Status editor_open(Editor *ed, Str path, Err *err) {
    Buffer *b = editor_buffer_for_path(ed, path);
    Buffer *replaced = ed->buffer && buffer_is_untouched(ed->buffer) ? ed->buffer : NULL;
    Buffer *last_before = ed->last_buffer;
    Status st;

    if (b) return editor_show_buffer(ed, b);
    st = buffer_create(ed, &b);
    if (st != CX_OK) return ERR(err, st, "cannot open another buffer: %s", status_name(st));
    st = document_load(&b->doc, ed->scratch, path, ed->now_ms, err);
    if (st == CX_ERR_NOT_FOUND) {
        // A new file: nothing to load, and the name is already remembered.
        if (err) *err = (Err){0};
        editor_message(ed, false, "New file: %.*s", (int)path.len, (const char *)path.ptr);
        st = CX_OK;
    }
    if (st == CX_OK) st = editor_show_buffer(ed, b);
    if (st != CX_OK) {
        buffer_destroy(ed, b);
        return st;
    }
    if (replaced) {
        ed->last_buffer = last_before; // it was never really there
        buffer_destroy(ed, replaced);
    }
    return CX_OK;
}

Status editor_select(Editor *ed, const Range *ranges, isize count, isize primary) {
    Selection next;
    TRY(selection_from_ranges(ed->scratch, ranges, count, primary, &next));
    return document_set_selection(ed->doc, &next);
}

Status editor_go_to_file(Editor *ed, Str path) {
    Err err = {0};
    Status st;
    TRY(editor_record_jump(ed));
    st = editor_open(ed, path, &err);
    if (st != CX_OK) editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    return st;
}

isize editor_buffer_index(const Editor *ed, const Buffer *b) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        if (ed->buffers[i] == b) return i;
    }
    return -1;
}

Str editor_buffer_name(const Buffer *b) {
    return b->doc.path.len > 0 ? b->doc.path : S("[scratch]");
}

Status editor_open_picker(Editor *ed, const char *empty_message) {
    if (ed->picker.count == 0 && empty_message) {
        editor_message(ed, true, "%s", empty_message);
        return CX_OK;
    }
    TRY(picker_filter(&ed->picker));
    if (ed->mode != MODE_PICKER) ed->picker_return = ed->mode;
    ed->mode = MODE_PICKER;
    ed->key_state = 0;
    ed->pending_count = 0;
    return CX_OK;
}

void editor_close_picker(Editor *ed) {
    if (ed->mode != MODE_PICKER) return;
    global_search_stop(ed); // if that is what was filling it
    file_picker_stop(ed);   // likewise
    stop_picker_timer(ed);
    ed->mode = ed->picker_return;
    ed->key_state = 0;
    ed->pending_count = 0;
}

Status editor_record_jump(Editor *ed) {
    return jumps_record(&ed->jumps, ed->scratch, ed->buffer->id, &ed->doc->selection);
}

Status editor_jump(Editor *ed, bool forward, isize count) {
    Jump jump;
    Buffer *target = NULL;
    Range *ranges;
    bool moved;
    isize i;

    if (forward) {
        moved = jumps_forward(&ed->jumps, count, &jump);
    } else {
        TRY(jumps_backward(&ed->jumps, ed->scratch, ed->buffer->id, &ed->doc->selection, count,
                           &jump, &moved));
    }
    if (!moved) {
        editor_message(ed, false, forward ? "No newer jump" : "No older jump");
        return CX_OK;
    }
    for (i = 0; i < ed->buffer_count; i++) {
        if (ed->buffers[i]->id == jump.buffer_id) target = ed->buffers[i];
    }
    ASSERT(target); // jumps into a buffer go when the buffer does
    TRY(editor_show_buffer(ed, target));
    // The text may have changed since: keep each end of the selection
    // inside it, and at the start of the character it now falls in.
    ranges = ARENA_ARRAY(ed->scratch, Range, jump.selection.len);
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < jump.selection.len; i++) {
        Range r = jump.selection.items[i];
        ranges[i] = range_new(text_cluster_start(ed->doc->text, r.anchor),
                              text_cluster_start(ed->doc->text, r.head));
    }
    return editor_select(ed, ranges, jump.selection.len, jump.selection.primary);
}

isize editor_modified_count(const Editor *ed) {
    isize i, count = 0;
    for (i = 0; i < ed->buffer_count; i++) {
        if (document_is_modified(&ed->buffers[i]->doc)) count++;
    }
    return count;
}

void editor_resize(Editor *ed, i32 width, i32 height) {
    ed->width = width > 0 ? width : 1;
    ed->height = height > 0 ? height : 1;
}

// The buffer line is left out where it would leave no row for the text.
i32 editor_view_top(const Editor *ed) {
    bool wanted = ed->bufferline == EDITOR_BUFFERLINE_ALWAYS ||
                  (ed->bufferline == EDITOR_BUFFERLINE_MULTIPLE && ed->buffer_count > 1);
    return wanted && ed->height > 3 ? 1 : 0;
}

i32 editor_view_height(const Editor *ed) {
    // The bottom two rows are the status line and the message line.
    return (ed->height > 2 ? ed->height - 2 : ed->height) - editor_view_top(ed);
}

// True in the modes where selections cover characters, as opposed to insert
// mode's bar cursors. The command line keeps whatever was there before it.
static bool mode_has_block_cursor(const Editor *ed) {
    Mode mode = ed->mode;
    if (mode == MODE_PICKER) mode = ed->picker_return;
    if (mode == MODE_PROMPT) mode = ed->prompt_return;
    return mode != MODE_INSERT;
}

// Housekeeping after anything that may have changed the document or mode,
// whether it succeeded or failed part of the way through. Reports a failure
// in the message line unless one is already there; failing that, that the
// undo history had to drop its older steps since the user was last told,
// which waits for a free message line.
static void settle(Editor *ed, Status st, const char *what) {
    if (mode_has_block_cursor(ed)) {
        // Outside insert mode every range covers a character, and each
        // command is its own undo step.
        Status tidy = command_normalize_selection(ed);
        if (tidy == CX_OK) tidy = document_commit(ed->doc, ed->now_ms);
        if (st == CX_OK) st = tidy;
    }
    if (st != CX_OK && ed->message[0] == 0) {
        editor_message(ed, true, "%s: %s", what, status_name(st));
    }
    if (ed->doc->history_drops != ed->buffer->history_drops_told && ed->message[0] == 0) {
        editor_message(ed, false, "Undo history full: older undo steps were discarded");
        ed->buffer->history_drops_told = ed->doc->history_drops;
    }
}

// Runs the steps of an action bound in the configuration, stopping at the
// first that fails.
static Status run_action(Editor *ed, const Action *action) {
    isize i;
    for (i = 0; i < action->count; i++) {
        const ActionStep *step = &action->steps[i];
        if (step->command >= 0) {
            TRY(command_at(step->command)->fn(ed));
        } else {
            TRY(typed_command_run(ed, step->typed));
        }
        // Each step sees the selection as a command expects to find it.
        if (mode_has_block_cursor(ed)) TRY(command_normalize_selection(ed));
    }
    return CX_OK;
}

// After a command: the count and the register that were given for it have
// been used. A command still waiting for its argument key keeps both, and a
// register chosen by this very key is for the command to come.
static void forget_arguments(Editor *ed) {
    if (ed->next_key) return;
    ed->count = 0;
    if (!ed->register_fresh) ed->register_name = 0;
    ed->register_fresh = false;
}

// `index` is what a keymap holds: a command, or past the end of the command
// table, an action defined in the configuration.
static void run_command(Editor *ed, isize index) {
    bool is_action = index >= command_count();
    const char *name = is_action ? "key binding" : command_at(index)->name;
    Mode mode_before = ed->mode;
    Status st;

    ed->vertical_move = false;
    if (is_action) {
        st = run_action(ed, &ed->actions.items[index - command_count()]);
    } else {
        st = command_at(index)->fn(ed);
    }
    // Leaving insert mode ends the undo step that the typing built up.
    if (st == CX_OK && mode_before == MODE_INSERT && ed->mode != MODE_INSERT) {
        st = document_commit(ed->doc, ed->now_ms);
    }
    settle(ed, st, name);

    ed->pending_count = 0;
    if (!ed->vertical_move) ed->goal_column = -1;
    forget_arguments(ed);
}

// Adds a typed character to the command line. Once it is full, further
// typing is refused, and the message line says so.
static void prompt_insert(Editor *ed, u32 codepoint) {
    isize len = ed->prompt_len;
    if (utf8_append(ed->prompt, (isize)sizeof ed->prompt, &len, codepoint)) {
        ed->prompt_len = (i32)len;
    } else {
        editor_message(ed, true, "Line full: %d bytes", EDITOR_PROMPT_MAX);
    }
}

// After a key or a paste that left the command line open: if the line is a
// pattern, show what it would do as it now stands.
static void prompt_changed(Editor *ed) {
    if (ed->mode != MODE_PROMPT || !prompt_kind_previews(ed->prompt_kind)) return;
    settle(ed, search_prompt_preview(ed), "search");
}

static void handle_key(Editor *ed, Key key) {
    i32 command = KEYMAP_NO_COMMAND;
    KeymapStep step;
    bool plain_char;

    arena_reset(ed->scratch);
    ed->message[0] = 0;
    key = key_normalize(key);

    // A command is waiting for this key as its argument.
    if (ed->next_key) {
        NextKeyFn fn = ed->next_key;
        ed->next_key = NULL;
        ed->vertical_move = false;
        settle(ed, fn(ed, key), "command");
        ed->goal_column = -1;
        forget_arguments(ed);
        return;
    }

    // A number before a command, in the modes that take one and not in the
    // middle of a key sequence. A leading zero is not a count.
    if ((ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT) && ed->key_state == 0 &&
        key.mods == 0 && key.code >= '0' && key.code <= '9' && (key.code != '0' || ed->count > 0)) {
        if (ed->count < 100000000) ed->count = ed->count * 10 + (isize)(key.code - '0');
        return;
    }

    if (ed->pending_count < KEYMAP_MAX_SEQUENCE) ed->pending_keys[ed->pending_count++] = key;
    step = keymap_step(&ed->keymaps[ed->mode], &ed->key_state, key, &command);
    if (step == KEYMAP_PENDING) return;

    if (step == KEYMAP_MATCHED) {
        run_command(ed, command);
        return;
    }

    // Not bound. Where text is being typed, a plain character, pressed on
    // its own rather than as the tail of a failed sequence, is text.
    plain_char = ed->pending_count == 1 && key_is_char(key) &&
                 !(key.mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_SUPER));
    if (plain_char && ed->mode == MODE_INSERT) {
        u8 encoded[UTF8_MAX_BYTES];
        isize len;
        Status st = utf8_encode(key.code, encoded, &len);
        if (st == CX_OK) st = command_insert_text(ed, (Str){encoded, len});
        settle(ed, st, "insert");
        ed->goal_column = -1;
    } else if (plain_char && ed->mode == MODE_PROMPT) {
        prompt_insert(ed, key.code);
    } else if (plain_char && ed->mode == MODE_PICKER) {
        // If the query is full, further typing is ignored. The list is not
        // matched against the query here but when it is next needed (drawn,
        // moved in, chosen from): keys that arrive together cost one pass.
        utf8_append(ed->picker.query, PICKER_QUERY_MAX, &ed->picker.query_len, key.code);
    }
    ed->pending_count = 0;
    ed->count = 0;
}

// Presses the keys that a command asked to have replayed.
static void run_replay(Editor *ed) {
    if (ed->replay.len == 0 || ed->replaying) return;
    ed->replaying = true;
    // The list may grow, and move, as it is walked: a replayed key may ask
    // for a replay of its own.
    for (ed->replay_at = 0; ed->replay_at < ed->replay.len && !ed->quit; ed->replay_at++) {
        handle_key(ed, ed->replay.items[ed->replay_at]);
    }
    ed->replaying = false;
    tape_clear(&ed->replay);
}

void editor_handle_key(Editor *ed, Key key) {
    Mode mode_before = ed->mode;
    Status st = CX_OK;
    i32 i;

    key = key_normalize(key);
    // The keys of the sequence in progress, for whoever needs to know what
    // began something (below).
    if (ed->key_state == 0 && !ed->next_key) ed->recent_count = 0;
    if (ed->recent_count < KEYMAP_MAX_SEQUENCE) ed->recent_keys[ed->recent_count++] = key;
    if (ed->macro_recording) st = tape_push(&ed->macro, key);

    handle_key(ed, key);

    // A stay in insert mode is kept, from the keys of the command that
    // began it to the key that ended it, so that it can be repeated.
    if (mode_before != MODE_INSERT && ed->mode == MODE_INSERT) {
        tape_clear(&ed->insert);
        for (i = 0; i < ed->recent_count && st == CX_OK; i++) {
            st = tape_push(&ed->insert, ed->recent_keys[i]);
        }
        ed->insert_open = true;
    } else if (mode_before == MODE_INSERT && ed->insert_open) {
        if (st == CX_OK) st = tape_push(&ed->insert, key);
        if (ed->mode != MODE_INSERT) ed->insert_open = false;
    }
    if (st != CX_OK) {
        // Out of memory for keeping keys: the key itself was handled, but
        // what was being kept is incomplete and must not be replayed.
        ed->macro_recording = false;
        tape_clear(&ed->insert);
        ed->insert_open = false;
        editor_message(ed, true, "Stopped recording keys: %s", status_name(st));
    }
    // Not for the key that opened the line: there is nothing typed yet.
    if (mode_before == MODE_PROMPT) prompt_changed(ed);
    run_replay(ed);
    which_key_after_key(ed);
}

void editor_handle_paste(Editor *ed, Str text) {
    StrBuf clean;
    Status st = CX_OK;
    isize at = 0;
    arena_reset(ed->scratch);
    ed->message[0] = 0;
    ed->next_key = NULL;
    if (text.len == 0) return;

    // Terminals send a line break in a paste as a carriage return.
    strbuf_init(&clean, ed->scratch);
    while (st == CX_OK && at < text.len) {
        const u8 *cr = memchr(text.ptr + at, '\r', (usize)(text.len - at));
        isize end = cr ? (isize)(cr - text.ptr) : text.len;
        st = strbuf_append(&clean, (Str){text.ptr + at, end - at});
        at = end;
        if (st == CX_OK && at < text.len) {
            st = strbuf_append_byte(&clean, '\n');
            at += at + 1 < text.len && text.ptr[at + 1] == '\n' ? 2 : 1;
        }
    }
    if (st != CX_OK) {
        editor_message(ed, true, "paste: %s", status_name(st));
        return;
    }
    text = strbuf_str(&clean);
    at = 0;

    if (ed->mode == MODE_PROMPT || ed->mode == MODE_PICKER) {
        // Both are one line: stop at the first line break. What does not fit
        // in the picker's query ends the paste.
        while (at < text.len) {
            Utf8Decoded d = utf8_decode(text, at);
            if (d.codepoint == '\n') break;
            if (d.valid && d.codepoint >= ' ') {
                if (ed->mode == MODE_PROMPT) {
                    prompt_insert(ed, d.codepoint);
                } else if (!utf8_append(ed->picker.query, PICKER_QUERY_MAX,
                                        &ed->picker.query_len, d.codepoint)) {
                    break;
                }
            }
            at += d.len;
        }
        if (ed->mode == MODE_PROMPT) prompt_changed(ed);
        return;
    }
    st = command_insert_text(ed, text);
    settle(ed, st, "paste");
    ed->goal_column = -1;
}

void editor_paste_piece(Editor *ed, Str piece, bool last) {
    Status st = ed->paste_status;
    if (st == CX_OK && !ed->paste_arena.base) {
        // Room for the longest paste however the buffer happens to grow.
        st = arena_init(&ed->paste_arena, 2 * EDITOR_PASTE_MAX);
        strbuf_init(&ed->paste, &ed->paste_arena);
    }
    if (st == CX_OK && piece.len > (isize)EDITOR_PASTE_MAX - ed->paste.len) st = CX_ERR_OVERFLOW;
    if (st == CX_OK) st = strbuf_append(&ed->paste, piece);
    ed->paste_status = st;
    if (!last) return;

    if (st == CX_OK) {
        editor_handle_paste(ed, strbuf_str(&ed->paste));
    } else if (st == CX_ERR_OVERFLOW) {
        editor_message(ed, true, "Paste not inserted: it is over %d MB",
                       (int)(EDITOR_PASTE_MAX / MB(1)));
    } else {
        editor_message(ed, true, "Paste not inserted: %s", status_name(st));
    }
    strbuf_clear(&ed->paste);
    ed->paste_status = CX_OK;
}

// " NOR  path [+]            12:5  g " and the like.
static Status render_status(Editor *ed, Grid *g, i32 y) {
    Rope text = ed->doc->text;
    Range primary = selection_primary(&ed->doc->selection);
    isize cursor = mode_has_block_cursor(ed) ? cursor_pos(text, primary) : primary.head;
    StrBuf left, right;
    i32 used = 0, right_width, i;

    strbuf_init(&left, ed->scratch);
    TRY(strbuf_appendf(&left, " %s ", mode_name(ed->mode)));
    if (ed->macro_recording) {
        u8 name[UTF8_MAX_BYTES];
        isize name_len;
        TRY(utf8_encode(ed->macro_register, name, &name_len));
        TRY(strbuf_appendf(&left, "REC %.*s ", (int)name_len, (const char *)name));
    }
    grid_fill(g, 0, y, ed->width, 1, ed->theme.status);
    TRY(grid_put_text(g, 0, y, strbuf_str(&left), ed->theme.status_mode, &used));

    strbuf_clear(&left);
    TRY(strbuf_append_byte(&left, ' '));
    TRY(strbuf_append(&left, editor_buffer_name(ed->buffer)));
    if (document_is_modified(ed->doc)) TRY(strbuf_append(&left, S(" [+]")));
    if (ed->buffer_count > 1) {
        TRY(strbuf_appendf(&left, "  %d/%d", (int)editor_buffer_index(ed, ed->buffer) + 1,
                           (int)ed->buffer_count));
    }
    // A large file is plain until it has been parsed: say that it is
    // coming, not broken.
    if (syntax_is_parsing(&ed->doc->syntax)) TRY(strbuf_append(&left, S("  parsing...")));
    {
        Str server = language_servers_status(ed);
        if (server.len > 0) {
            TRY(strbuf_append(&left, S("  ")));
            TRY(strbuf_append(&left, server));
        }
    }
    TRY(grid_put_text(g, used, y, strbuf_str(&left), ed->theme.status, NULL));

    // Right-aligned: any count and pending keys, selections, line:column.
    strbuf_init(&right, ed->scratch);
    if (ed->count > 0) TRY(strbuf_appendf(&right, "%d", (int)ed->count));
    for (i = 0; i < ed->pending_count; i++) {
        if (right.len > 0) TRY(strbuf_append_byte(&right, ' '));
        TRY(key_format(ed->pending_keys[i], &right));
    }
    if (right.len > 0) TRY(strbuf_append(&right, S("  ")));
    if (ed->register_name) {
        u8 name[UTF8_MAX_BYTES];
        isize name_len;
        TRY(utf8_encode(ed->register_name, name, &name_len));
        TRY(strbuf_appendf(&right, "reg=%.*s  ", (int)name_len, (const char *)name));
    }
    {
        // How many things the language server says are wrong, by kind.
        static const char LETTER[DIAGNOSTIC_SEVERITY_COUNT] = {'E', 'W', 'I', 'H'};
        const isize *counts = ed->doc->diagnostics.by_severity;
        bool any = false;
        for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
            if (counts[i] == 0) continue;
            TRY(strbuf_appendf(&right, "%c%d ", LETTER[i], (int)counts[i]));
            any = true;
        }
        if (any) TRY(strbuf_append(&right, S(" ")));
    }
    if (ed->doc->selection.len > 1)
        TRY(strbuf_appendf(&right, "%d sel  ", (int)ed->doc->selection.len));
    TRY(strbuf_appendf(&right, "%d:%d ", (int)rope_byte_to_line(text, cursor) + 1,
                       (int)text_column_at(text, cursor, ed->tab_width) + 1));
    right_width = (i32)grapheme_str_width(strbuf_str(&right));
    return grid_put_text(g, ed->width - right_width, y, strbuf_str(&right), ed->theme.status, NULL);
}

// " a.c  src/b.c[+]  tests/b.c " and the like: the open buffers in the order
// opened, each named by as few of the last steps of its path as tell it from
// the others, "[+]" after those with unsaved changes, and the current one in
// a style of its own. When they do not all fit the row is scrolled so that
// the current one is whole, with "<" or ">" at an edge where names are cut.
static Status render_bufferline(Editor *ed, Grid *g, i32 y) {
    Str *labels = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
    i32 total = 0, current_start = 0, current_end = 0, left = 0, x;
    isize i, j;

    if (!labels) return CX_ERR_OOM;
    for (i = 0; i < ed->buffer_count; i++) {
        const Buffer *b = ed->buffers[i];
        Str name = editor_buffer_name(b);
        isize steps = 1;
        Str shown = path_tail(name, steps);
        StrBuf label;
        for (j = 0; j < ed->buffer_count; j++) {
            Str other = editor_buffer_name(ed->buffers[j]);
            while (j != i && shown.len < name.len && str_eq(shown, path_tail(other, steps))) {
                shown = path_tail(name, ++steps);
            }
        }
        strbuf_init(&label, ed->scratch);
        TRY(strbuf_append_byte(&label, ' '));
        TRY(strbuf_append(&label, shown));
        if (document_is_modified(&b->doc)) TRY(strbuf_append(&label, S("[+]")));
        TRY(strbuf_append_byte(&label, ' '));
        labels[i] = strbuf_str(&label);
        if (b == ed->buffer) current_start = total;
        total += (i32)grapheme_str_width(labels[i]);
        if (b == ed->buffer) current_end = total;
    }
    if (total > ed->width) {
        // The current name ends a column before ">", or as far right as the
        // names go; and starts at least a column after "<", or at the start
        // of the row if it is wider than the row.
        left = current_end + 1 - ed->width;
        if (left > total - ed->width) left = total - ed->width;
        if (left > current_start - 1) left = current_start - 1;
        if (left < 0) left = 0;
    }
    grid_fill(g, 0, y, ed->width, 1, ed->theme.bufferline);
    x = -left;
    for (i = 0; i < ed->buffer_count; i++) {
        bool current = ed->buffers[i] == ed->buffer;
        i32 used;
        TRY(grid_put_text(g, x, y, labels[i],
                          current ? ed->theme.bufferline_active : ed->theme.bufferline, &used));
        x += used;
    }
    if (left > 0) TRY(grid_put_text(g, 0, y, S("<"), ed->theme.bufferline, NULL));
    if (left + ed->width < total) {
        TRY(grid_put_text(g, ed->width - 1, y, S(">"), ed->theme.bufferline, NULL));
    }
    return CX_OK;
}

// What is shown in front of the command line, saying what it is for.
static Str prompt_label(PromptKind kind) {
    switch (kind) {
    case PROMPT_COMMAND: return S(":");
    case PROMPT_SEARCH: return S("search:");
    case PROMPT_SEARCH_BACKWARD: return S("rsearch:");
    case PROMPT_SELECT: return S("select:");
    case PROMPT_SPLIT: return S("split:");
    case PROMPT_KEEP: return S("keep:");
    case PROMPT_REMOVE: return S("remove:");
    case PROMPT_GLOBAL_SEARCH: return S("global search:");
    }
    return S(":");
}

// The bottom row: the command line while one is being typed, otherwise the
// message.
static Status render_bottom(Editor *ed, Grid *g, i32 y, ViewCursor *out_cursor) {
    Str message = {(const u8 *)ed->message, (isize)strlen(ed->message)};
    i32 used = 0, label = 0;
    grid_fill(g, 0, y, ed->width, 1, ed->theme.message);
    if (ed->mode != MODE_PROMPT && message.len == 0) {
        // Nothing else to say: what is said of the text under the cursor.
        Range primary = selection_primary(&ed->doc->selection);
        isize at = mode_has_block_cursor(ed) ? cursor_pos(ed->doc->text, primary) : primary.head;
        const Diagnostic *said = diagnostics_at(&ed->doc->diagnostics, at);
        if (said) {
            StrBuf line;
            isize k;
            strbuf_init(&line, ed->scratch);
            if (said->source.len > 0) {
                TRY(strbuf_append(&line, said->source));
                TRY(strbuf_append(&line, S(": ")));
            }
            // One line: the message's own line breaks become spaces.
            for (k = 0; k < said->message.len; k++) {
                u8 c = said->message.ptr[k];
                TRY(strbuf_append_byte(&line, c == '\n' || c == '\r' || c == '\t' ? (u8)' ' : c));
            }
            return grid_put_text(g, 0, y, strbuf_str(&line), ed->theme.diagnostic[said->severity],
                                 NULL);
        }
    }
    if (ed->mode != MODE_PROMPT) {
        return grid_put_text(g, 0, y, message,
                             ed->message_is_error ? ed->theme.message_error : ed->theme.message,
                             NULL);
    }
    TRY(grid_put_text(g, 0, y, prompt_label(ed->prompt_kind), ed->theme.message, &label));
    TRY(grid_put_text(g, label, y, (Str){ed->prompt, ed->prompt_len}, ed->theme.message, &used));
    *out_cursor = (ViewCursor){label + used < ed->width ? label + used : ed->width - 1, y, true};
    if (message.len > 0) {
        // Something said while the line is being typed (that it is full):
        // at the right end, over whatever of the line reaches there.
        i32 width = (i32)grapheme_str_width(message);
        return grid_put_text(g, width < ed->width ? ed->width - width : 0, y, message,
                             ed->message_is_error ? ed->theme.message_error : ed->theme.message,
                             NULL);
    }
    return CX_OK;
}

void editor_attach_loop(Editor *ed, Loop *loop, EditorWakeFn wake, void *user) {
    ed->loop = loop;
    ed->wake = wake;
    ed->wake_user = user;
}

void editor_wake(Editor *ed) {
    if (ed->wake) ed->wake(ed->wake_user);
}

Status editor_add_runtime_dir(Editor *ed, Str dir) {
    TRY(languages_add_runtime_dir(&ed->languages, dir));
    ed->languages_report = (LanguagesFileReport){0};
    return languages_file_load(&ed->languages, ed->scratch, &ed->languages_report);
}

Status editor_find_runtime(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str dir, exe;
    Status st = CX_OK;
    // Each of these may simply not be there to ask about.
    if (os_env_get(ed->scratch, S("CELIX_RUNTIME"), &dir) == CX_OK) {
        st = editor_add_runtime_dir(ed, dir);
    }
    if (st == CX_OK && config_user_dir(ed->scratch, &dir) == CX_OK) {
        st = path_join(ed->scratch, dir, S("runtime"), &dir);
        if (st == CX_OK) st = editor_add_runtime_dir(ed, dir);
    }
    if (st == CX_OK && os_exe_path(ed->scratch, &exe) == CX_OK) {
        st = path_join(ed->scratch, path_dir(exe), S("runtime"), &dir);
        if (st == CX_OK) st = editor_add_runtime_dir(ed, dir);
    }
    arena_rewind(mark);
    // A list of languages with something wrong in it: the rest of it is
    // in use, and what is wrong is worth one line.
    if (st == CX_OK && ed->languages_report.problems > 0) {
        editor_message(ed, true, "%s%s", ed->languages_report.first,
                       ed->languages_report.problems > 1 ? " (and more: celix --health)" : "");
    }
    return st;
}

// The picker's list is being matched a piece at a time: time for the next
// piece, and a frame to show how far it has got.
static void on_picker_slice(void *user) {
    Editor *ed = user;
    loop_timer_cancel(ed->picker_timer);
    ed->picker_timer = NULL;
    editor_wake(ed);
}

// Brings the picker's matches up to date with what has been typed, as far
// as a frame has time for. With very many items that is not all the way:
// the rest is done in further pieces, between which keys are still read,
// so that typing is never held up by matching.
static void refresh_picker(Editor *ed) {
    bool done = true;
    Status st = picker_filter_for(&ed->picker, ed->loop ? PICKER_SLICE_NS : 0, &done);
    if (st != CX_OK) {
        editor_message(ed, true, "picker: %s", status_name(st));
        return;
    }
    if (done || ed->picker_timer) return;
    // Failing to arrange the next piece leaves the list as it is until
    // the next key, which will try again.
    st = loop_timer_start(ed->loop, 0, 0, on_picker_slice, ed, &ed->picker_timer, NULL);
    (void)st;
}

// A parse in the background has finished: the frame can have colour now.
static void on_parsed(void *user) {
    editor_wake(user);
}

// Brings the syntax tree of the document on screen up to date. Whatever
// goes wrong leaves the text plain, and is said once: the tree and the
// language each remember that they are not to be tried again.
static void refresh_syntax(Editor *ed) {
    SyntaxBackground background = {ed->loop, on_parsed, ed};
    Err err = {0};
    Status st;
    if (ed->languages.runtime_dir_count == 0) return;
    document_set_language(ed->doc, languages_for_path(&ed->languages, ed->doc->path));
    st = syntax_update(&ed->doc->syntax, &ed->languages, ed->scratch, ed->doc->text,
                       ed->loop ? PARSE_BUDGET_MS : PARSE_BUDGET_ALONE_MS,
                       ed->loop ? &background : NULL, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    } else if (ed->doc->syntax.language && language_note_missing(ed->doc->syntax.language) &&
               ed->message[0] == 0) {
        // A language the editor knows and has no grammar for: say once
        // how to get it, and not over something else being said.
        const char *name = ed->doc->syntax.language->name;
        editor_message(ed, false, "No grammar for %s is installed: :grammar-install %s", name,
                       name);
    }
}

Str editor_install_dir(const Editor *ed) {
    return ed->languages.runtime_dir_count > 0 ? ed->languages.runtime_dirs[0] : (Str){0};
}

static void on_grammar_installed(void *user, Language *language, Status st, const char *message) {
    Editor *ed = user;
    if (st == CX_OK) {
        // Looked for again at the next frame, which is asked for now.
        language_retry(language);
        editor_message(ed, false, "%s: its grammar is installed", language->name);
    } else {
        editor_message(ed, true, "%s", message);
    }
    editor_wake(ed);
}

Status editor_install_grammar(Editor *ed, Language *language) {
    Str dir = editor_install_dir(ed), parent;
    Status st;
    if (!ed->loop || dir.len == 0) {
        editor_message(ed, true, "Installing a grammar is not available here");
        return CX_OK;
    }
    if (language->state == LANGUAGE_READY) {
        editor_message(ed, false, "%s: its grammar is installed already", language->name);
        return CX_OK;
    }
    // The directory the runtime directory goes in may not be there yet
    // (nothing has been configured): that one level is made too.
    parent = path_dir(dir);
    st = parent.len > 0 ? dir_create(ed->scratch, parent) : CX_OK;
    if (st != CX_OK && st != CX_ERR_EXISTS && !dir_exists(ed->scratch, parent)) {
        editor_message(ed, true, "cannot make %.*s: %s", (int)parent.len, (const char *)parent.ptr,
                       status_name(st));
        return CX_OK;
    }
    st = grammar_install_start(&ed->grammar_install, ed->loop, language, dir, (Str){0},
                               GRAMMAR_FETCH | GRAMMAR_BUILD, on_grammar_installed, ed);
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "Another grammar is being installed: wait for it");
        return CX_OK;
    }
    if (st == CX_OK && ed->grammar_install.running) {
        editor_message(ed, false, "%s: fetching and building its grammar...", language->name);
    }
    return st;
}

bool editor_syntax_ready(Editor *ed) {
    refresh_syntax(ed);
    if (syntax_is_current(&ed->doc->syntax)) return true;
    // Whatever went wrong in getting one has just been said, and says more.
    if (ed->message[0]) return false;
    editor_message(ed, true, "%s",
                   syntax_is_parsing(&ed->doc->syntax) ? "This file is still being parsed"
                                                       : "There is no syntax tree for this file");
    return false;
}

Status editor_render(Editor *ed, Grid *g, ViewCursor *out_cursor) {
    i32 view_top = editor_view_top(ed), view_height = editor_view_height(ed);
    bool block = mode_has_block_cursor(ed);
    ViewOptions options = {ed->tab_width, ed->line_numbers, !block};
    Range primary = selection_primary(&ed->doc->selection);
    isize focus = block ? cursor_pos(ed->doc->text, primary) : primary.head;
    ViewCursor text_cursor;
    Status highlight;

    arena_reset(ed->scratch);
    *out_cursor = (ViewCursor){0, 0, false};
    if (g->width != ed->width || g->height != ed->height) return CX_ERR_INVALID_ARG;
    // Start from a clean grid; this also empties its store of long clusters,
    // which would otherwise grow from frame to frame.
    grid_clear(g, ed->theme.text);

    view_scroll_to(ed->view, ed->doc->text, focus, ed->width, view_height, ed->tab_width,
                   ed->scrolloff);
    refresh_syntax(ed);
    // Before drawing: the server hears of the latest change as soon as
    // it is on screen, and a document just shown is opened in it.
    language_servers_sync(ed);
    TRY(view_render(ed->view, ed->doc, &ed->theme, ed->scratch, options, g, 0, view_top,
                    ed->width, view_height, &text_cursor, &highlight));
    if (highlight != CX_OK && ed->message[0] == 0) {
        editor_message(ed, true, "Text shown without colour: %s", status_name(highlight));
    }
    // The terminal's own cursor is the bar: in the text in insert mode, on
    // the command line while typing there, and nowhere otherwise.
    if (ed->mode == MODE_INSERT) *out_cursor = text_cursor;
    if (view_top > 0) TRY(render_bufferline(ed, g, 0));
    if (ed->height > 2) {
        TRY(render_status(ed, g, ed->height - 2));
        TRY(render_bottom(ed, g, ed->height - 1, out_cursor));
    }
    TRY(which_key_render(ed, g));
    if (ed->mode == MODE_PICKER) {
        refresh_picker(ed);
        // Over the text, leaving a margin where there is room for one.
        i32 margin_x = ed->width >= 60 ? 4 : 0, margin_y = view_height >= 12 ? 1 : 0;
        TRY(picker_render(&ed->picker, &ed->theme, ed->scratch, g, margin_x, view_top + margin_y,
                          ed->width - 2 * margin_x, view_height - 2 * margin_y, out_cursor));
    }
    return CX_OK;
}
