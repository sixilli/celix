#include "editor/editor.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/array.h"
#include "core/changeset.h"
#include "core/grapheme.h"
#include "core/input.h"
#include "core/num.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/transaction.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/config.h"
#include "editor/cursor.h"
#include "editor/disk_watch.h"
#include "editor/file_style.h"
#include "editor/info_box.h"
#include "editor/search.h"
#include "editor/workspace.h"
#include "platform/file.h"
#include "platform/job.h"
#include "platform/os.h"
#include "port/clock.h"
#include "port/std_dir.h"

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

#define ELLIPSIS "\xE2\x80\xA6"

struct EditorHealthJob {
    Arena perm;
    Arena scratch;
    Editor *ed;
    Job *job;
    Health health;
    Status status;
};

static const EditorMessage *keep(Editor *ed, MessageLevel level, const char *fmt, va_list ap)
    PRINTF_LIKE(3, 0);
static void say(Editor *ed, MessageLevel level, const char *fmt, va_list ap) PRINTF_LIKE(3, 0);

// Keeps a message in `messages`, as editor_message says, and returns it; NULL
// for one that comes to nothing. This is where every message, and every Err
// a message passes on, has its paths shortened (path_shorten_text): below
// the working directory relative to it, below the home directory from "~".
static const EditorMessage *keep(Editor *ed, MessageLevel level, const char *fmt, va_list ap) {
    EditorMessage *kept = &ed->messages[ed->messages_said % EDITOR_MESSAGES_KEPT];
    char said[EDITOR_MESSAGE_MAX * 4];
    int wanted = vsnprintf(said, sizeof said, fmt, ap);
    usize len = wanted < 0 ? 0 : (usize)wanted < sizeof said ? (usize)wanted : sizeof said - 1;
    usize i;

    len = (usize)path_shorten_text((u8 *)said, (isize)len, ed->cwd, ed->home);
    if (len < sizeof kept->text) {
        memcpy(kept->text, said, len);
        kept->text[len] = 0;
    } else {
        len = sizeof kept->text - sizeof ELLIPSIS;
        while (len > 0 && ((u8)said[len] & 0xC0) == 0x80) len--;
        memcpy(kept->text, said, len);
        memcpy(kept->text + len, ELLIPSIS, sizeof ELLIPSIS);
    }
    for (i = 0; kept->text[i]; i++) {
        if ((u8)kept->text[i] < ' ' || kept->text[i] == 0x7F) kept->text[i] = ' ';
    }
    if (i == 0) return NULL;
    kept->level = level;
    ed->messages_said++;
    return kept;
}

static void say(Editor *ed, MessageLevel level, const char *fmt, va_list ap) {
    const EditorMessage *kept = keep(ed, level, fmt, ap);
    if (!kept || (ed->message[0] && level < ed->message_level)) return;
    memcpy(ed->message, kept->text, sizeof ed->message);
    ed->message_level = level;
    ed->message_is_error = level == MESSAGE_ERROR;
}

void editor_message_at(Editor *ed, MessageLevel level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    say(ed, level, fmt, ap);
    va_end(ap);
}

void editor_message(Editor *ed, bool is_error, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    say(ed, is_error ? MESSAGE_ERROR : MESSAGE_INFO, fmt, ap);
    va_end(ap);
}

static void on_notification_due(void *user);

// Sets the timer for the notification that goes first, in place of the one
// set before. Without a timer (none can be had) they stay until put out by
// newer ones, of which there are at most EDITOR_NOTIFICATIONS_MAX.
static void arm_notifications(Editor *ed) {
    u64 now = loop_now_ms(ed->loop), first = 0;
    i32 i;
    Status ignored;
    if (ed->notification_timer) loop_timer_cancel(ed->notification_timer);
    ed->notification_timer = NULL;
    for (i = 0; i < ed->notification_count; i++) {
        u64 until = ed->notifications[i].until_ms;
        if (first == 0 || until < first) first = until;
    }
    if (first == 0) return;
    ignored = loop_timer_start(ed->loop, first > now ? first - now : 0, 0, on_notification_due, ed,
                               &ed->notification_timer, NULL);
    (void)ignored;
}

static void on_notification_due(void *user) {
    Editor *ed = user;
    u64 now = loop_now_ms(ed->loop);
    i32 i, kept = 0;
    for (i = 0; i < ed->notification_count; i++) {
        if (ed->notifications[i].until_ms > now) ed->notifications[kept++] = ed->notifications[i];
    }
    ed->notification_count = kept;
    arm_notifications(ed);
    editor_wake(ed);
}

void editor_notify(Editor *ed, MessageLevel level, const char *fmt, ...) {
    const EditorMessage *kept;
    va_list ap;
    va_start(ap, fmt);
    kept = keep(ed, level, fmt, ap);
    va_end(ap);
    if (!kept) return;
    if (ed->notification_count < EDITOR_NOTIFICATIONS_MAX) ed->notification_count++;
    memmove(&ed->notifications[1], &ed->notifications[0],
            (usize)(ed->notification_count - 1) * sizeof ed->notifications[0]);
    ed->notifications[0] = (EditorNotification){*kept, 0};
    if (ed->loop) {
        ed->notifications[0].until_ms = loop_now_ms(ed->loop) + (u64)ed->notification_timeout_ms;
        arm_notifications(ed);
    }
    editor_wake(ed);
}

Status editor_refresh_cwd(Editor *ed) {
    Status st;
    arena_reset(&ed->cwd_arena);
    st = os_cwd(&ed->cwd_arena, &ed->cwd);
    if (st != CX_OK) ed->cwd = (Str){0};
    return st;
}

Str editor_display_path(Editor *ed, Str path) {
    Str shown;
    if (!path_is_absolute(path)) return path;
    if (ed->cwd.len > 0 && path_relative(path, ed->cwd, &shown)) return shown;
    if (ed->home.len == 0 || !path_relative(path, ed->home, &shown)) return path;
    if (shown.len == 1 && shown.ptr[0] == '.') return S("~");
    return path_join(ed->scratch, S("~"), shown, &shown) == CX_OK ? shown : path;
}

// Builds the keymaps from the default bindings table.
static Status bind_defaults(Editor *ed, Err *err) {
    isize i;
    int mode;
    for (mode = 0; mode < KEYMAP_COUNT; mode++) {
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
        for (mode = 0; mode < KEYMAP_COUNT; mode++) {
            Status st;
            if (!(b->modes & (1U << mode))) continue;
            st = keymap_bind_text(&ed->keymaps[mode], &ed->config_arena, keys, (i32)command);
            if (st != CX_OK) return ERR(err, st, "default keymap: cannot bind '%s'", b->keys);
        }
    }
    for (i = 0; i < default_group_count(); i++) {
        const DefaultGroup *g = default_group_at(i);
        for (mode = 0; mode < KEYMAP_COUNT; mode++) {
            Status st;
            if (!(g->modes & (1U << mode))) continue;
            st = keymap_set_name_text(&ed->keymaps[mode], &ed->config_arena, str_from_cstr(g->keys),
                                      str_from_cstr(g->name));
            if (st != CX_OK) return ERR(err, st, "default keymap: cannot name '%s'", g->keys);
        }
    }
    return CX_OK;
}

#define DEFAULT_TAB_WIDTH 4
#define DEFAULT_SCROLLOFF 5
#define DEFAULT_HISTORY_SIZE_MB 1024
#define DEFAULT_ESCAPE_DELAY_MS 25
#define DEFAULT_LANGUAGE_SERVER_TIMEOUT_S 20
#define DEFAULT_NOTIFICATION_TIMEOUT_MS 5000
// Provisional, to be tuned on slow hardware: a call into a plugin that takes
// a fifth of a second is worth a line in the plugin log, and one that takes
// three seconds is taken for stuck.
#define DEFAULT_PLUGIN_SOFT_MS 200
#define DEFAULT_PLUGIN_HARD_MS 3000
#define DEFAULT_PLUGIN_MEMORY_MB 256
#define CONFIG_FILE_MAX_BYTES MB(4)
// How long a frame will wait for the text to be parsed. With an event
// loop, a parse that needs longer goes on in the background, so the wait
// is kept short; without one (tests, mostly) it is this or nothing, and
// the document is left as plain text if it is not enough.
#define PARSE_BUDGET_MS 50
#define PARSE_BUDGET_ALONE_MS 500

// What a highlight query's capture is drawn in, in the theme `theme`: the
// languages' LanguageScopeFn.
static u8 theme_scope_of(const void *theme, Str capture) {
    return theme_scope_for(theme, capture);
}

void editor_theme_changed(Editor *ed) {
    languages_set_scopes(&ed->languages, theme_scope_of, &ed->theme);
    language_servers_theme_changed(ed);
    oil_theme_changed(ed);
}

bool editor_set_terminal_light(Editor *ed, bool light) {
    ThemeBase base = light ? THEME_PAPER : THEME_ONE_DARK;
    ed->terminal_light = light;
    if (ed->theme_chosen || str_eq(ed->theme_name, str_from_cstr(theme_base_name(base)))) {
        return false;
    }
    ed->theme = theme_base(base);
    theme_finish(&ed->theme);
    ed->theme_name = str_from_cstr(theme_base_name(base));
    editor_theme_changed(ed);
    return true;
}

// Everything configurable back to how the program ships.
static Status reset_config(Editor *ed, Err *err) {
    static const char *const SHELL_DEFAULT[] = {CX_SHELL};
    usize w;
    arena_reset(&ed->config_arena);
    for (w = 0; w < ARRAY_COUNT(SHELL_DEFAULT); w++) {
        ed->shell.words[w] = str_from_cstr(SHELL_DEFAULT[w]);
    }
    ed->shell.word_count = (isize)ARRAY_COUNT(SHELL_DEFAULT);
    ed->config = (ConfigReport){0};
    ed->actions.items = NULL;
    ed->actions.len = 0;
    ed->actions.cap = 0;
    ed->user_bindings.items = NULL;
    ed->user_bindings.len = 0;
    ed->user_bindings.cap = 0;
    ed->awaited.items = NULL;
    ed->awaited.len = 0;
    ed->awaited.cap = 0;
    ed->tab_width = DEFAULT_TAB_WIDTH;
    ed->ambiguous_wide = false;
    ed->indent = 0;
    ed->auto_pairs = true;
    ed->true_color = false;
    ed->mouse = true;
    ed->escape_delay_ms = DEFAULT_ESCAPE_DELAY_MS;
    ed->scrolloff = DEFAULT_SCROLLOFF;
    ed->history_size_mb = DEFAULT_HISTORY_SIZE_MB;
    ed->undo_file = true;
    ed->language_server_timeout_s = DEFAULT_LANGUAGE_SERVER_TIMEOUT_S;
    ed->notification_timeout_ms = DEFAULT_NOTIFICATION_TIMEOUT_MS;
    ed->config_resets++;
    ed->plugin_soft_ms = DEFAULT_PLUGIN_SOFT_MS;
    ed->plugin_hard_ms = DEFAULT_PLUGIN_HARD_MS;
    ed->plugin_memory_mb = DEFAULT_PLUGIN_MEMORY_MB;
    ed->panel.width = PANEL_WIDTH_DEFAULT;
    ed->bufferline = EDITOR_BUFFERLINE_MULTIPLE;
    ed->cursor_shapes[MODE_NORMAL] = CURSOR_BLOCK;
    ed->cursor_shapes[MODE_INSERT] = CURSOR_BAR;
    ed->cursor_shapes[MODE_SELECT] = CURSOR_BLOCK;
    ed->cursorline = false;
    ed->cursorcolumn = false;
    ed->search_highlight = true;
    ed->search_smart_case = true;
    ed->search_wrap_around = true;
    ed->search_center = true;
    ed->ruler_count = 0;
    ed->gutters = (ViewGutters){
        {VIEW_GUTTER_DIAGNOSTICS, VIEW_GUTTER_SIGNS, VIEW_GUTTER_DIFF, VIEW_GUTTER_LINE_NUMBERS,
         VIEW_GUTTER_SPACER},
        5,
        VIEW_NUMBERS_RELATIVE,
        false};
    ed->status_left = (EditorStatusList){
        {EDITOR_STATUS_MODE, EDITOR_STATUS_RECORDING, EDITOR_STATUS_FILE_NAME,
         EDITOR_STATUS_MODIFIED, EDITOR_STATUS_DISK_STATE, EDITOR_STATUS_BUFFER_INDEX,
         EDITOR_STATUS_PARSING, EDITOR_STATUS_LANGUAGE_SERVER},
        8};
    ed->status_center = (EditorStatusList){.count = 0};
    ed->status_right = (EditorStatusList){
        {EDITOR_STATUS_VERSION_CONTROL, EDITOR_STATUS_PENDING_KEYS, EDITOR_STATUS_REGISTER,
         EDITOR_STATUS_DIAGNOSTICS, EDITOR_STATUS_SELECTIONS, EDITOR_STATUS_FILE_TYPE,
         EDITOR_STATUS_ENCODING, EDITOR_STATUS_LINE_ENDING, EDITOR_STATUS_BOM,
         EDITOR_STATUS_POSITION},
        10};
    segments_sweep(ed);
    ed->whitespace = VIEW_WHITESPACE_NONE;
    ed->indent_guides = false;
    ed->rainbow_brackets = false;
    ed->soft_wrap = false;
    ed->inlay_hints = false;
    ed->semantic_tokens = true;
    ed->code_lens = true;
    ed->grammar_prompt = true;
    ed->grammar_prompt_configured = false;
    ed->grammar_prompt_checked = false;
    ed->inline_diagnostics = 0;
    ed->format_on_save = false;
    ed->auto_reload = true;
    ed->insert_final_newline = false;
    ed->trim_trailing_whitespace = false;
    ed->editorconfig = true;
    ed->workspace_config = false;
    ed->jump_label_alphabet = S(JUMP_LABEL_ALPHABET_DEFAULT);
    ed->file_picker.show_hidden = false;
    ed->preview.enabled = true;
    ed->vcs_diffs.gutter = true;
    ed->theme = theme_default();
    ed->theme_name = str_from_cstr(theme_base_name(THEME_ONE_DARK));
    ed->theme_chosen = false;
    if (ed->terminal_light) editor_set_terminal_light(ed, true);
    editor_theme_changed(ed);
    which_key_stop(ed);
    ed->which_key = (WhichKey){.enabled = true};
    // A key sequence half typed against the old keymaps means nothing now.
    ed->key_state = 0;
    ed->pending_count = 0;
    ed->oil_key_state = 0;
    ed->oil_pending_count = 0;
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
    if (r->items && r->len > 0) {
        const ConfigProblem *p = &r->items[0];
        Str file = p->file.len > 0 ? path_base(p->file) : S("config");
        char line[32] = "";
        if (p->line > 0) snprintf(line, sizeof line, " line %d", (int)p->line);
        editor_message(ed, true, "%.*s%s: %.*s%s", (int)file.len, (const char *)file.ptr, line,
                       (int)p->text.len, (const char *)p->text.ptr,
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

// Applies `.celix/config.toml` in the workspace root over what the user's
// file set, when there is one. No such file is the ordinary case; one that
// cannot be read is said in the message line, as the user's would be. Uses
// the scratch arena.
static Status load_workspace_config(Editor *ed) {
    Err err = {0};
    Str path, text;
    Status st;
    TRY(workspace_config_path(ed->scratch, ed->scratch, ed->cwd, &path));
    st = file_read_all(ed->scratch, path, (isize)CONFIG_FILE_MAX_BYTES, &text, &err);
    if (st == CX_ERR_NOT_FOUND) return CX_OK;
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg);
        return CX_OK;
    }
    return config_apply_workspace(ed, path, text);
}

Status editor_load_config(Editor *ed, Str path, Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    Err read_err = {0};
    Str chosen = path, text = {0};
    Status st = CX_OK;

    // The name may be the one held in the arena about to be reset. A relative
    // one is made full here, so that :cd does not change which file it is.
    if (path.len > 0 && path_is_absolute(path)) {
        st = str_copy(ed->scratch, path, &chosen);
    } else if (path.len > 0) {
        Str cwd;
        st = os_cwd(ed->scratch, &cwd);
        if (st == CX_OK) st = path_join(ed->scratch, cwd, path, &chosen);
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
        ed->gutters.reserve_signs = false;
        arena_rewind(mark);
        return CX_OK;
    }
    {
        Str plugins_dir;
        ed->gutters.reserve_signs =
            path_join(ed->scratch, path_dir(chosen), S("plugins"), &plugins_dir) == CX_OK &&
            dir_exists(ed->scratch, plugins_dir);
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
    if (st == CX_OK && ed->workspace_config) st = load_workspace_config(ed);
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
    if (!ed->replaying) {
        tape_clear(&ed->replay);
        ed->replay_depth = 0;
    } else if (ed->replay_depth == EDITOR_REPLAY_DEPTH_MAX) {
        editor_message(ed, true, "Macros replay each other more than %d deep: stopped",
                       EDITOR_REPLAY_DEPTH_MAX);
        ed->replay.len = ed->replay_at + 1;
        return CX_OK;
    }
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
    for (i = 0; i < ed->replay_depth; i++) ed->replay_ends[i] += total;
    ed->replay_ends[ed->replay_depth++] = at + total;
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
    st = document_init(&b->doc, &ed->ropes, MB(ed->history_size_mb), ed->now_ms);
    if (st != CX_OK) {
        pool_free(&ed->buffer_pool, b);
        return st;
    }
    b->id = ++ed->next_buffer_id;
    b->doc.inline_diagnostics = ed->inline_diagnostics;
    if (ed->undo_file) b->doc.undo_dir = ed->undo_dir;
    ed->buffers[ed->buffer_count++] = b;
    *out = b;
    return CX_OK;
}

// Takes a buffer off the list and gives back what it holds. The caller has
// made sure it is not the one being edited (or is tearing everything down).
static void buffer_destroy(Editor *ed, Buffer *b) {
    isize at = editor_buffer_index(ed, b), i;
    i32 id = b->id;
    ASSERT(at >= 0);
    for (i = at; i + 1 < ed->buffer_count; i++) ed->buffers[i] = ed->buffers[i + 1];
    ed->buffer_count--;
    marks_forget_buffer(&ed->marks, id);
    segments_forget_buffer(&ed->segments, id);
    if (ed->insert_kept_doc == &b->doc) editor_forget_insert_selection(ed);
    language_servers_closing(ed, b);
    if (b->doc.undo_log.path.len > 0 && document_commit(&b->doc, ed->now_ms) == CX_OK) {
        Status logged = undo_log_flush(&b->doc.undo_log, ed->scratch, &b->doc.history,
                                       b->doc.history_drops, ed->now_ms, NULL);
        (void)logged; // the buffer goes either way; what was not written is lost with it
        if (b->doc.undo_log.started) ed->undo_logs_written = true;
    }
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i]) jumps_forget_buffer(&ed->windows[i]->jumps, id);
    }
    oil_buffer_destroy(&b->doc, &b->oil);
    document_destroy(&b->doc);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i]->last_buffer == b) ed->windows[i]->last_buffer = NULL;
    }
    pool_free(&ed->buffer_pool, b);
}

Status editor_init(Editor *ed, Arena *perm, Arena *scratch, Err *err) {
    Status st;
    isize i;
    memset(ed, 0, sizeof *ed);
    ed->perm = perm;
    ed->scratch = scratch;
    ed->theme = theme_default();
    ed->theme_name = str_from_cstr(theme_base_name(THEME_ONE_DARK));
    ed->tab_width = DEFAULT_TAB_WIDTH;
    ed->mouse = true;
    ed->scrolloff = DEFAULT_SCROLLOFF;
    ed->history_size_mb = DEFAULT_HISTORY_SIZE_MB;
    ed->language_server_timeout_s = DEFAULT_LANGUAGE_SERVER_TIMEOUT_S;
    ed->jump_label_alphabet = S(JUMP_LABEL_ALPHABET_DEFAULT);
    ed->width = 80;
    ed->height = 24;
    ed->shell.timeout_ms = SHELL_TIMEOUT_MS;
    ed->oil_ns = -1;
    ed->parse_budget_ms = PARSE_BUDGET_MS;
    line_edit_init(&ed->prompt, ed->prompt_buf, EDITOR_PROMPT_MAX);
    languages_init(&ed->languages);
    editor_theme_changed(ed);

    st = arena_init(&ed->rope_arena, GB(16));
    if (st == CX_OK) st = registers_init(&ed->registers);
    if (st == CX_OK) st = arena_init(&ed->config_arena, MB(64));
    if (st == CX_OK) st = arena_init(&ed->prompt_arena, MB(64));
    if (st == CX_OK) st = arena_init(&ed->cwd_arena, MB(1));
    if (st == CX_OK) {
        Window *w;
        pool_init(&ed->window_pool, perm, sizeof(Window), _Alignof(Window));
        w = pool_alloc_zero(&ed->window_pool);
        if (w) {
            w->id = ++ed->next_window_id;
            w->node = layout_init(&ed->layout);
            ed->windows[w->node] = w;
            ed->window = w;
        }
        st = w ? jumps_init(&w->jumps) : CX_ERR_OOM;
    }
    for (i = 0; i < PROMPT_HISTORY_COUNT && st == CX_OK; i++) {
        u8 *bytes = ARENA_ARRAY(perm, u8, EDITOR_HISTORY_BYTES);
        if (!bytes) {
            st = CX_ERR_OOM;
            break;
        }
        line_history_init(&ed->prompt_history[i], bytes, EDITOR_HISTORY_BYTES);
    }
    if (st == CX_OK) {
        u8 *bytes = ARENA_ARRAY(perm, u8, EDITOR_LOG_BYTES);
        if (bytes) log_init(&ed->log, bytes, (isize)EDITOR_LOG_BYTES, LOG_WARN, clock_unix_ms);
        st = bytes ? CX_OK : CX_ERR_OOM;
    }
    if (st != CX_OK) {
        editor_destroy(ed);
        return ERR(err, st, "cannot reserve memory for text");
    }
    // A working directory that cannot be read is not a reason not to start:
    // paths are then shown as they are.
    if (editor_refresh_cwd(ed) != CX_OK) ed->cwd = (Str){0};
    if (os_home_dir(perm, &ed->home) != CX_OK) ed->home = (Str){0};
    rope_pool_init(&ed->ropes, &ed->rope_arena);
    pool_init(&ed->buffer_pool, perm, sizeof(Buffer), _Alignof(Buffer));
    segments_init(&ed->segments, perm);
    st = editor_new_buffer(ed);
    if (st != CX_OK) {
        editor_destroy(ed);
        return ERR(err, st, "cannot create a document");
    }
    st = reset_config(ed, err);
    if (st != CX_OK) editor_destroy(ed);
    return st;
}

void editor_destroy(Editor *ed) {
    isize i;
    if (ed->notification_timer) loop_timer_cancel(ed->notification_timer);
    ed->notification_timer = NULL;
    auto_save_stop(ed);
    {
        Err err = {0};
        if (recent_files_save(ed, &err) != CX_OK) {
            log_write(&ed->log, LOG_WARN, "the list of recent files was not kept: %s", err.msg);
        }
    }
    // First, so that closing the buffers below tells no server anything.
    language_servers_destroy(ed);
    which_key_stop(ed);
    grammar_install_destroy(&ed->grammar_install);
    global_search_stop(ed);
    vcs_destroy(ed);
    shell_destroy(ed);
    file_picker_stop(ed);
    preview_forget(ed);
    picker_stop(&ed->picker);
    vcs_diffs_stop(&ed->vcs_diffs);
    search_background_stop(ed);
    if (ed->health_job) job_cancel(ed->health_job->job);
    disk_watch_destroy(ed);
    while (ed->buffer_count > 0) buffer_destroy(ed, ed->buffers[ed->buffer_count - 1]);
    undo_log_end(ed, true);
    ed->buffer = NULL;
    ed->doc = NULL;
    ed->view = NULL;
    // Parses, diffs and reads the documents had going in the background have
    // been told to stop; they are waited for, since what they are using is
    // about to go, and so are the languages being loaded, whose ending asks
    // for no frame now.
    ed->wake = NULL;
    while (ed->loop && (ed->languages.parses_running > 0 || ed->languages.loads_running > 0 ||
                        file_picker_running(ed) > 0 ||
                        preview_running(ed) > 0 || ed->vcs_diffs.jobs_running > 0 ||
                        ed->file_loads.running > 0 || picker_running(&ed->picker) ||
                        ed->search_background.running > 0 || ed->health_job != NULL)) {
        loop_turn(ed->loop);
    }
    file_picker_destroy(ed);
    global_search_destroy(ed);
    popup_hide(ed);
    popup_hide_signature(ed);
    popup_hide_dialog(ed);
    menu_destroy(&ed->menu);
    snippet_session_destroy(&ed->snippet);
    preview_destroy(ed);
    explorer_destroy(&ed->explorer);
    languages_destroy(&ed->languages); // after the documents: their trees are made by grammars
    if (ed->ropes.nodes.pool.arena) rope_pool_destroy(&ed->ropes);
    arena_destroy(&ed->rope_arena);
    if (ed->registers.arena[0].base) registers_destroy(&ed->registers);
    arena_destroy(&ed->config_arena);
    arena_destroy(&ed->prompt_arena);
    arena_destroy(&ed->cwd_arena);
    arena_destroy(&ed->complete_arena);
    search_shown_destroy(ed);
    document_selection_destroy(&ed->insert_kept);
    // The documents that carried the windows' parked selections are gone.
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        if (!w) continue;
        if (w->jumps.arena.base) jumps_destroy(&w->jumps);
        document_selection_destroy(&w->selection);
        ed->windows[i] = NULL;
    }
    ed->window = NULL;
    picker_destroy(&ed->picker);
    tape_destroy(&ed->macro);
    tape_destroy(&ed->insert);
    tape_destroy(&ed->replay);
    arena_destroy(&ed->paste_arena);
    ed->paste = (StrBuf){0};
    arena_destroy(&ed->terminal_arena);
    ed->terminal_out = (StrBuf){0};
    ed->prompt_selection = (Selection){0};
    ed->ropes = (RopePool){0};
    file_close(&ed->log_file);
}

// Closes the command line before another buffer or window is edited, unless
// it is about no buffer in particular (a typed command, a search of the
// project). A pattern's preview is taken back from the text it was applied
// to; a rename or a shell line would otherwise act on the cursor or
// selection of the text that is shown by then.
static Status close_prompt_for_text(Editor *ed) {
    if (ed->mode != MODE_PROMPT || ed->prompt_kind == PROMPT_COMMAND ||
        ed->prompt_kind == PROMPT_GLOBAL_SEARCH || ed->prompt_kind == PROMPT_GLOBAL_SEARCH_HERE) {
        return CX_OK;
    }
    line_edit_clear(&ed->prompt);
    ed->mode = ed->prompt_return;
    ed->key_state = 0;
    ed->pending_count = 0;
    return prompt_kind_previews(ed->prompt_kind) ? search_prompt_cancel(ed) : CX_OK;
}

// The window being edited takes the document's own selection of `b`: another
// window showing `b` with it parks it first. The buffer left behind keeps
// the window's view for the next window to show it.
Status editor_show_buffer(Editor *ed, Buffer *b) {
    Window *w = ed->window;
    isize i;
    if (b == ed->buffer) return CX_OK;
    TRY(close_prompt_for_text(ed));
    // What was being typed there becomes an undo step of its own.
    if (ed->buffer) TRY(document_commit(&ed->buffer->doc, ed->now_ms));
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *other = ed->windows[i];
        if (!other || other == w || other->buffer != b || other->parked) continue;
        TRY(document_park_selection(&b->doc, &other->selection));
        other->parked = true;
    }
    if (ed->buffer) {
        w->last_buffer = ed->buffer;
        ed->buffer->view = w->view;
    }
    w->buffer = b;
    w->view = b->view;
    w->view.gutters = &ed->gutters;
    ed->buffer = b;
    ed->doc = &b->doc;
    ed->view = &ed->window->view;
    // Whatever was half done belonged to the other buffer.
    ed->next_key = NULL;
    ed->goals_live = false;
    ed->oil_key_state = 0;
    ed->oil_pending_count = 0;
    disk_watch_check_buffer(ed, b);
    disk_watch_sync(ed);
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
    TRY(editor_show_buffer(ed, b));
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_OPENED, .buffer = b->id});
    return CX_OK;
}

static bool buffer_shown_elsewhere(const Editor *ed, const Buffer *b, const Window *except) {
    isize i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        const Window *w = ed->windows[i];
        if (w && w != except && w->buffer == b) return true;
    }
    return false;
}

Status editor_close_buffer(Editor *ed, Buffer *b) {
    isize i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        if (w && w != ed->window && w->buffer == b) TRY(editor_close_window(ed, w));
    }
    if (b == ed->buffer) {
        // Something not already visible in another window takes its place; when
        // another window is open and no unshown buffer remains, close this split
        // instead of mirroring another window's buffer.
        isize at = editor_buffer_index(ed, b);
        Buffer *next = ed->window->last_buffer;
        if (next && (next == b || buffer_shown_elsewhere(ed, next, ed->window))) next = NULL;
        for (i = at + 1; !next && i < ed->buffer_count; i++) {
            if (!buffer_shown_elsewhere(ed, ed->buffers[i], ed->window)) next = ed->buffers[i];
        }
        for (i = at - 1; !next && i >= 0; i--) {
            if (!buffer_shown_elsewhere(ed, ed->buffers[i], ed->window)) next = ed->buffers[i];
        }
        if (next) {
            TRY(editor_show_buffer(ed, next));
        } else if (ed->layout.window_count > 1) {
            TRY(editor_close_window(ed, ed->window));
        } else {
            TRY(buffer_create(ed, &next));
            editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_OPENED, .buffer = next->id});
            TRY(editor_show_buffer(ed, next));
        }
    }
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_CLOSED, .buffer = b->id});
    buffer_destroy(ed, b);
    return CX_OK;
}

Buffer *editor_buffer_by_id(Editor *ed, i32 id) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        if (ed->buffers[i]->id == id) return ed->buffers[i];
    }
    return NULL;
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

// True for a buffer nobody has done anything with, not even show it in a
// second window: opening a file from it replaces it rather than leaving an
// empty buffer behind.
static bool buffer_is_untouched(const Editor *ed, const Buffer *b) {
    isize i, shown = 0;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i]->buffer == b) shown++;
    }
    return shown <= 1 && !oil_is_buffer(b) && b->doc.path.len == 0 && b->doc.text.len == 0 &&
           !document_is_modified(&b->doc);
}

// Adds a buffer whose document is ready, as it is shown, and gets rid of
// `replaced`, the untouched buffer it takes the place of. If it cannot be
// shown it goes, and nothing has changed.
static Status show_new_buffer(Editor *ed, Buffer *b, Buffer *replaced, Buffer *last_before) {
    Status st = editor_show_buffer(ed, b);
    if (st != CX_OK) {
        buffer_destroy(ed, b);
        return st;
    }
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_OPENED, .buffer = b->id});
    if (replaced) {
        ed->window->last_buffer = last_before; // it was never really there
        editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_CLOSED, .buffer = replaced->id});
        buffer_destroy(ed, replaced);
    }
    return CX_OK;
}

// Puts `path` first in the recent files. Running out of memory there only
// loses the entry, and is logged.
static void note_recent_file(Editor *ed, Str path) {
    if (recent_files_note(ed, path) != CX_OK) {
        log_write(&ed->log, LOG_WARN, "%.*s is not in the recent files: out of memory",
                  (int)path.len, (const char *)path.ptr);
    }
}

Status editor_open(Editor *ed, Str path, Err *err) {
    Buffer *b = editor_buffer_for_path(ed, path);
    Buffer *replaced = ed->buffer && buffer_is_untouched(ed, ed->buffer) ? ed->buffer : NULL;
    Buffer *last_before = ed->window->last_buffer;
    FileStat disk = {0};
    Status found, st;

    if (b) {
        TRY(editor_show_buffer(ed, b));
        note_recent_file(ed, path);
        return CX_OK;
    }
    found = file_stat(ed->scratch, path, &disk);
    if (found == CX_OK && disk.is_dir) {
        return ERR(err, CX_ERR_IS_DIR, "'%.*s' is a directory", (int)path.len,
                   (const char *)path.ptr);
    }
    st = buffer_create(ed, &b);
    if (st == CX_ERR_OVERFLOW) {
        return ERR(err, st, "cannot open '%.*s': %d files are open, the most there can be",
                   (int)path.len, (const char *)path.ptr, EDITOR_BUFFERS_MAX);
    }
    if (st != CX_OK) return ERR(err, st, "cannot open another buffer: %s", status_name(st));
    if (found == CX_OK && disk.size >= FILE_LOAD_BACKGROUND_BYTES) {
        st = file_load_start(ed, &b->doc, path, &disk, err);
    } else {
        st = document_load(&b->doc, ed->scratch, path, ed->now_ms, err);
    }
    if (st == CX_ERR_NOT_FOUND) {
        // A new file: nothing to load, and the name is already remembered.
        Str parent = path_dir(path);
        if (err) *err = (Err){0};
        if (parent.len > 0 && !dir_exists(ed->scratch, parent)) {
            editor_message_at(ed, MESSAGE_WARNING,
                              "New file: '%.*s' (the directory '%.*s' does not exist)",
                              (int)path.len, (const char *)path.ptr, (int)parent.len,
                              (const char *)parent.ptr);
        } else {
            editor_message(ed, false, "New file: '%.*s'", (int)path.len, (const char *)path.ptr);
        }
        st = CX_OK;
    } else if (st == CX_OK && text_is_binary(b->doc.text)) {
        editor_message_at(ed, MESSAGE_WARNING, "Binary file: '%.*s'", (int)path.len,
                          (const char *)path.ptr);
    }
    if (st != CX_OK) {
        buffer_destroy(ed, b);
        return st;
    }
    if (ed->editorconfig) {
        Err note = {0};
        if (file_style_apply(&b->doc, ed->scratch, &note) != CX_OK) {
            editor_message_at(ed, MESSAGE_WARNING, "%s", note.msg);
        }
    }
    TRY(show_new_buffer(ed, b, replaced, last_before));
    undo_log_attach(ed, &b->doc);
    if (found == CX_OK) note_recent_file(ed, path);
    return CX_OK;
}

Status editor_place_cursor(Editor *ed, Document *d, isize line, isize column) {
    Rope text = d->text;
    isize at = rope_line_to_byte(text, num_clamp(line - 1, 0, text.newlines));
    Range moved;
    Selection next;
    if (column > 1) at = text_at_column(text, at, column - 1, editor_columns(ed));
    moved = cursor_move(text, selection_primary(&d->selection), at, false);
    TRY(selection_from_ranges(ed->scratch, &moved, 1, 0, &next));
    return document_set_selection(d, &next);
}

Status editor_open_at(Editor *ed, Str path, isize line, isize column, Err *err) {
    Status st;

    TRY(editor_open(ed, path, err));
    st = editor_place_cursor(ed, ed->doc, line, column);
    if (st != CX_OK) return ERR(err, st, "cannot move to line %d of the file", (int)line);
    if (ed->doc->load) file_load_goto(ed->doc->load, ed->doc, line, column);
    return CX_OK;
}

Status editor_open_text(Editor *ed, Str text, Err *err) {
    Buffer *b;
    Buffer *replaced = ed->buffer && buffer_is_untouched(ed, ed->buffer) ? ed->buffer : NULL;
    Buffer *last_before = ed->window->last_buffer;
    ArenaMark mark = arena_mark(ed->scratch);
    Transaction t = {0};
    Status st = buffer_create(ed, &b);

    if (st != CX_OK) return ERR(err, st, "cannot open another buffer: %s", status_name(st));
    if (text.len > 0) st = changeset_insert(ed->scratch, &t.changes, text);
    if (st == CX_OK && text.len > 0) st = selection_point(ed->scratch, 0, &t.selection);
    if (st == CX_OK && text.len > 0) st = document_apply(&b->doc, &t);
    if (st == CX_OK) st = document_commit(&b->doc, ed->now_ms);
    b->doc.line_ending = text_detect_line_ending(b->doc.text, TEXT_LINE_ENDING_NATIVE);
    arena_rewind(mark);
    if (st != CX_OK) {
        buffer_destroy(ed, b);
        return ERR(err, st, "cannot take in the text: %s", status_name(st));
    }
    return show_new_buffer(ed, b, replaced, last_before);
}

Status editor_load_hidden(Editor *ed, Str path, Buffer **out, Err *err) {
    Buffer *b;
    Status st = buffer_create(ed, &b);
    *out = NULL;
    if (st != CX_OK) return ERR(err, st, "cannot open another buffer: %s", status_name(st));
    st = document_load(&b->doc, ed->scratch, path, ed->now_ms, err);
    if (st != CX_OK) {
        buffer_destroy(ed, b);
        return st;
    }
    *out = b;
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_OPENED, .buffer = b->id});
    return CX_OK;
}

Status editor_select(Editor *ed, const Range *ranges, isize count, isize primary) {
    Selection next;
    TRY(selection_from_ranges(ed->scratch, ranges, count, primary, &next));
    return document_set_selection(ed->doc, &next);
}

void editor_center_view(Editor *ed) {
    LayoutRect area = editor_window_area(ed, ed->window);
    isize pos = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection));
    view_align(ed->view, ed->doc, pos, area.height / 2, area.width, editor_columns(ed),
               ed->soft_wrap);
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
    if (oil_is_buffer(b)) return b->oil.display_dir.len > 0 ? b->oil.display_dir : b->oil.dir;
    return b->doc.path.len > 0 ? b->doc.path : S("[scratch]");
}

// --- Windows -------------------------------------------------------------------

// The rows a window needs: one of text and its status line.
#define WINDOW_MIN_HEIGHT 2

bool editor_place_windows(const Editor *ed, LayoutRect rects[LAYOUT_NODES_MAX]) {
    bool status = ed->height > 2;
    LayoutRect area = panel_place(ed, NULL);
    isize i;
    if (status && layout_place(&ed->layout, area, WINDOW_MIN_HEIGHT, rects)) return true;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) rects[i] = (LayoutRect){0, 0, 0, 0};
    rects[ed->window->node] = area;
    return false;
}

LayoutRect editor_window_area(const Editor *ed, const Window *w) {
    LayoutRect rects[LAYOUT_NODES_MAX], r;
    editor_place_windows(ed, rects);
    r = rects[w->node];
    if (ed->height > 2 && r.height > 0) r.height--;
    return r;
}

void editor_resize_window(Editor *ed, bool across, i32 by) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    if (editor_place_windows(ed, rects)) {
        layout_resize(&ed->layout, rects, ed->window->node, across, by, WINDOW_MIN_HEIGHT);
    }
}

i32 editor_decoration_namespace(Editor *ed) {
    return ed->decoration_namespaces++;
}

void editor_listen(Editor *ed, bool on) {
    ed->events = (EditorEvents){.on = on};
}

void editor_raise(Editor *ed, EditorEvent event) {
    EditorEvents *e = &ed->events;
    if (!e->on) return;
    if (e->len == EDITOR_EVENTS_MAX) {
        e->lost++;
        return;
    }
    e->items[(e->first + e->len++) % EDITOR_EVENTS_MAX] = event;
}

bool editor_take_event(Editor *ed, EditorEvent *out) {
    EditorEvents *e = &ed->events;
    if (e->len == 0) return false;
    *out = e->items[e->first];
    e->first = (e->first + 1) % EDITOR_EVENTS_MAX;
    e->len--;
    return true;
}

Status editor_split(Editor *ed, bool side_by_side) {
    Window *old = ed->window, *w = pool_alloc_zero(&ed->window_pool);
    LayoutRect rects[LAYOUT_NODES_MAX];
    i32 node = -1;
    Status st;

    if (!w) return CX_ERR_OOM;
    st = layout_split(&ed->layout, old->node, side_by_side, &node);
    if (st == CX_ERR_OVERFLOW) {
        editor_message(ed, true, "No more than %d windows", LAYOUT_WINDOWS_MAX);
        pool_free(&ed->window_pool, w);
        return CX_OK;
    }
    if (st == CX_OK && !editor_place_windows(ed, rects)) {
        editor_message(ed, true, "No room for another window");
        layout_close(&ed->layout, node);
        pool_free(&ed->window_pool, w);
        return CX_OK;
    }
    if (st == CX_OK) st = jumps_init(&w->jumps);
    if (st == CX_OK) st = document_park_selection(ed->doc, &old->selection);
    if (st != CX_OK) {
        if (w->jumps.arena.base) jumps_destroy(&w->jumps);
        if (node >= 0) layout_close(&ed->layout, node);
        pool_free(&ed->window_pool, w);
        return st;
    }
    old->parked = true;
    w->buffer = ed->buffer;
    w->last_buffer = old->last_buffer;
    w->view = old->view;
    w->node = node;
    w->id = ++ed->next_window_id;
    ed->windows[node] = w;
    ed->window = w;
    ed->view = &w->view;
    return CX_OK;
}

Status editor_split_go_to_file(Editor *ed, bool side_by_side, Str path) {
    Window *old = ed->window, *w;
    Status st;
    TRY(editor_split(ed, side_by_side));
    w = ed->window;
    if (w == old) return CX_OK; // refused, and said why
    st = editor_go_to_file(ed, path);
    if (st != CX_OK && ed->window == w) TRY(editor_close_window(ed, w));
    return st;
}

Status editor_focus_window(Editor *ed, Window *w) {
    Document *d = &w->buffer->doc;
    Window *owner = NULL;
    isize i;
    Status st;

    if (w == ed->window) return CX_OK;
    TRY(close_prompt_for_text(ed));
    TRY(document_commit(ed->doc, ed->now_ms));
    if (w->parked) {
        for (i = 0; i < LAYOUT_NODES_MAX; i++) {
            Window *other = ed->windows[i];
            if (other && other != w && other->buffer == w->buffer && !other->parked) owner = other;
        }
        if (owner) {
            TRY(document_park_selection(d, &owner->selection));
            owner->parked = true;
        }
        st = document_unpark_selection(d, &w->selection);
        if (st != CX_OK) {
            // The document's own selection is still the owner's.
            if (owner) {
                document_forget_selection(d, &owner->selection);
                owner->parked = false;
            }
            return st;
        }
        w->parked = false;
    }
    ed->window = w;
    ed->buffer = w->buffer;
    ed->doc = d;
    ed->view = &w->view;
    // Whatever was half done belonged to the other window.
    ed->next_key = NULL;
    ed->goals_live = false;
    ed->oil_key_state = 0;
    ed->oil_pending_count = 0;
    disk_watch_check_buffer(ed, w->buffer);
    disk_watch_sync(ed);
    return CX_OK;
}

Status editor_close_window(Editor *ed, Window *w) {
    ASSERT(ed->layout.window_count > 1);
    if (w == ed->window) {
        TRY(editor_focus_window(ed, ed->windows[layout_heir(&ed->layout, w->node)]));
    }
    layout_close(&ed->layout, w->node);
    ed->windows[w->node] = NULL;
    if (w->parked) document_forget_selection(&w->buffer->doc, &w->selection);
    w->buffer->view = w->view;
    jumps_destroy(&w->jumps);
    document_selection_destroy(&w->selection);
    pool_free(&ed->window_pool, w);
    return CX_OK;
}

Window *editor_window_beside(const Editor *ed, LayoutDirection direction) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    i32 node;
    editor_place_windows(ed, rects);
    node = layout_neighbour(&ed->layout, rects, ed->window->node, direction);
    return node >= 0 ? ed->windows[node] : NULL;
}

Window *editor_window_by_id(Editor *ed, i32 id) {
    isize i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i]->id == id) return ed->windows[i];
    }
    return NULL;
}

// Work in the background has finished (a parse, the matching of the
// picker's list): the frame can show it now.
static void on_background_done(void *user) {
    editor_wake(user);
}

// Brings the picker's matches up to date with what has been typed. With an
// event loop, a long list is matched on a worker, between whose results
// keys are still read, so that typing is never held up by matching; the
// frame shows the last complete list meanwhile.
static Status match_picker(Editor *ed) {
    return ed->loop ? picker_filter_soon(&ed->picker, ed->loop, on_background_done, ed)
                    : picker_filter(&ed->picker);
}

Status editor_open_picker(Editor *ed, const char *empty_message) {
    if (ed->picker.count == 0 && empty_message) {
        editor_message(ed, true, "%s", empty_message);
        return CX_OK;
    }
    TRY(match_picker(ed));
    if (ed->mode != MODE_PICKER) ed->picker_return = ed->mode;
    ed->mode = MODE_PICKER;
    ed->key_state = 0;
    ed->pending_count = 0;
    return CX_OK;
}

void editor_close_picker(Editor *ed) {
    if (ed->mode != MODE_PICKER) return;
    global_search_stop(ed); // if that is what was filling it
    vcs_stop(ed);           // likewise
    file_picker_stop(ed);   // likewise
    preview_forget(ed);
    picker_stop(&ed->picker);
    ed->mode = ed->picker_return;
    ed->key_state = 0;
    ed->pending_count = 0;
}

void editor_forget_insert_selection(Editor *ed) {
    if (!ed->insert_kept_doc) return;
    document_forget_selection(ed->insert_kept_doc, &ed->insert_kept);
    ed->insert_kept_doc = NULL;
}

Status editor_record_jump(Editor *ed) {
    return jumps_record(&ed->window->jumps, ed->scratch, ed->doc, ed->buffer->id,
                        &ed->doc->selection);
}

Status editor_jump(Editor *ed, bool forward, isize count) {
    Jump jump;
    Buffer *target = NULL;
    Range *ranges;
    bool moved;
    isize i;

    if (forward) {
        moved = jumps_forward(&ed->window->jumps, count, &jump);
    } else {
        TRY(jumps_backward(&ed->window->jumps, ed->scratch, ed->doc, ed->buffer->id,
                           &ed->doc->selection, count, &jump, &moved));
    }
    if (!moved) {
        editor_message(ed, false, forward ? "No newer jump" : "No older jump");
        return CX_OK;
    }
    target = editor_buffer_by_id(ed, jump.buffer_id);
    ASSERT(target); // jumps into a buffer go when the buffer does
    TRY(editor_show_buffer(ed, target));
    // The text may have changed since: keep each end of the selection
    // inside it, and at the start of the character it now falls in.
    ranges = ARENA_ARRAY(ed->scratch, Range, jump_range_count(&jump));
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < jump_range_count(&jump); i++) {
        Range r = jump_range(&jump, i);
        ranges[i] = range_new(text_cluster_start(ed->doc->text, r.anchor),
                              text_cluster_start(ed->doc->text, r.head));
    }
    return editor_select(ed, ranges, jump_range_count(&jump), jump.primary);
}

isize editor_modified_count(const Editor *ed) {
    isize i, count = 0;
    for (i = 0; i < ed->buffer_count; i++) {
        if (document_is_modified(&ed->buffers[i]->doc)) count++;
    }
    return count;
}

// Gives each buffer whose text has been changed since this last ran, other
// than by reading its file in, the next tick of the edit clock.
static void note_edits(Editor *ed) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        if (b->doc.changes == b->changes_seen) continue;
        b->changes_seen = b->doc.changes;
        if (b->doc.changes > b->doc.loaded_changes) b->edited_at = ++ed->edit_clock;
    }
}

Buffer *editor_last_modified_buffer(Editor *ed) {
    Buffer *best = NULL;
    isize i;
    note_edits(ed);
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        if (b != ed->buffer && b->edited_at > 0 && (!best || b->edited_at > best->edited_at)) {
            best = b;
        }
    }
    return best;
}

void editor_resize(Editor *ed, i32 width, i32 height) {
    ed->width = width > 0 ? width : 1;
    ed->height = height > 0 ? height : 1;
}

// The buffer line is left out where it would leave no row for the text.
i32 editor_view_top(const Editor *ed) {
    bool wanted = topline_active(&ed->topline) || ed->bufferline == EDITOR_BUFFERLINE_ALWAYS ||
                  (ed->bufferline == EDITOR_BUFFERLINE_MULTIPLE && ed->buffer_count > 1);
    return wanted && ed->height > 3 ? 1 : 0;
}

i32 editor_view_height(const Editor *ed) {
    // The bottom two rows are the status line and the message line.
    return (ed->height > 2 ? ed->height - 2 : ed->height) - editor_view_top(ed);
}

// The unit of indentation of `d`: what its .editorconfig said, else what its
// file was found to use, else its language's, else the `indent` setting.
static i32 document_indent(const Editor *ed, const Document *d) {
    const Language *language = d->syntax.language;
    if (d->style_indent_known) return d->style_indent;
    if (d->indent_known) return d->indent;
    return language && language->indent.unit_known ? language->indent.unit : ed->indent;
}

i32 editor_indent(const Editor *ed) {
    return document_indent(ed, ed->doc);
}

// editor_tab_width for `d`, shown in any window.
static i32 document_tab_width(const Editor *ed, const Document *d) {
    const Language *language = d->syntax.language;
    if (d->style_tab_width > 0) return d->style_tab_width;
    return language && language->indent.tab_width > 0 ? language->indent.tab_width : ed->tab_width;
}

i32 editor_tab_width(const Editor *ed) {
    return document_tab_width(ed, ed->doc);
}

// editor_columns for `d`, shown in any window.
static TextColumns document_columns(const Editor *ed, const Document *d) {
    return (TextColumns){document_tab_width(ed, d), ed->ambiguous_wide};
}

TextColumns editor_columns(const Editor *ed) {
    return document_columns(ed, ed->doc);
}

// editor_indent_width for `d`, shown in any window.
static i32 document_indent_width(const Editor *ed, const Document *d) {
    i32 indent = document_indent(ed, d);
    return indent > 0 ? indent : document_tab_width(ed, d);
}

i32 editor_indent_width(const Editor *ed) {
    return document_indent_width(ed, ed->doc);
}

// Whether a save does what a document's .editorconfig, else its language,
// else the editor's setting says.
static bool save_switch(LanguageSwitch style, LanguageSwitch language, bool setting) {
    LanguageSwitch decided = style != LANGUAGE_SWITCH_UNSET ? style : language;
    return decided == LANGUAGE_SWITCH_UNSET ? setting : decided == LANGUAGE_SWITCH_ON;
}

Status editor_tidy_for_save(Editor *ed, Buffer *b) {
    Document *d = &b->doc;
    const Language *language =
        d->language_chosen ? d->language_chosen : document_detect_language(d, &ed->languages);
    LanguageSwitch language_final = language ? language->insert_final_newline : LANGUAGE_SWITCH_UNSET;
    LanguageSwitch language_trim =
        language ? language->trim_trailing_whitespace : LANGUAGE_SWITCH_UNSET;
    bool final_newline =
        save_switch(d->style_final_newline, language_final, ed->insert_final_newline);
    bool trim = save_switch(d->style_trim_whitespace, language_trim, ed->trim_trailing_whitespace);
    return document_tidy(d, ed->scratch, ed->now_ms, trim, final_newline);
}

i32 editor_buffer_indent(const Editor *ed, const Buffer *b) {
    return document_indent(ed, &b->doc);
}

i32 editor_buffer_indent_width(const Editor *ed, const Buffer *b) {
    return document_indent_width(ed, &b->doc);
}

// The mode whose look the text has: the mode itself, or, while a picker or
// the command line is open, the one it will return to.
static Mode text_mode(const Editor *ed) {
    Mode mode = ed->mode;
    if (mode == MODE_PICKER) mode = ed->picker_return;
    if (mode == MODE_PROMPT) mode = ed->prompt_return;
    return mode;
}

// True in the modes where selections cover characters, as opposed to insert
// mode's bar cursors. The command line keeps whatever was there before it.
static bool mode_has_block_cursor(const Editor *ed) {
    return text_mode(ed) != MODE_INSERT;
}

CursorShape editor_cursor_shape(const Editor *ed) {
    if (ed->mode == MODE_PROMPT || ed->mode == MODE_PICKER) return CURSOR_BAR;
    if (ed->next_key) return CURSOR_UNDERLINE;
    return ed->cursor_shapes[ed->mode];
}

// Housekeeping after anything that may have changed the document or mode,
// whether it succeeded or failed part of the way through. Reports a failure
// in the message line unless one is already there or a question is up (the
// command stopped to ask it); failing that, that the undo history had to
// drop its older steps since the user was last told, which waits for a free
// message line.
static void settle(Editor *ed, Status st, const char *what) {
    if (mode_has_block_cursor(ed)) {
        // Outside insert mode every range covers a character, and each
        // command is its own undo step.
        Status tidy = command_normalize_selection(ed);
        if (tidy == CX_OK) tidy = document_commit(ed->doc, ed->now_ms);
        if (st == CX_OK) st = tidy;
    }
    if (st == CX_ERR_BUSY && ed->doc->partial && ed->message[0] == 0) {
        editor_message(ed, true, "%s: %s", what,
                       ed->doc->load ? "the file is still being read, and cannot be changed yet"
                                     : "only part of the file could be read; :reload it first");
    } else if (st != CX_OK && ed->message[0] == 0 && !ed->dialog.box.shown) {
        editor_message(ed, true, "%s: %s", what, status_name(st));
    }
    if (ed->doc->history_drops != ed->buffer->history_drops_told && ed->message[0] == 0) {
        editor_message_at(ed, MESSAGE_WARNING, "Undo history full: older undo steps were discarded");
        ed->buffer->history_drops_told = ed->doc->history_drops;
    }
}

// Runs the steps of an action bound in the configuration, stopping at the
// first that fails. A step of keys is pressed after the key in hand is done,
// and, as a macro does, refuses to run from inside a replay.
static Status run_action(Editor *ed, const Action *action) {
    isize i;
    for (i = 0; i < action->count; i++) {
        const ActionStep *step = &action->steps[i];
        if (step->command == ACTION_KEYS) {
            if (ed->replaying) {
                editor_message(ed, true, "A macro cannot replay a macro");
                return CX_OK;
            }
            return editor_replay_keys(ed, step->keys, step->key_count, 1);
        }
        if (step->command >= 0) {
            TRY(command_run(ed, step->command));
        } else {
            TRY(typed_command_run(ed, step->typed));
        }
        // Each step sees the selection as a command expects to find it.
        if (mode_has_block_cursor(ed)) TRY(command_normalize_selection(ed));
    }
    return CX_OK;
}

void editor_choose_register(Editor *ed, u32 name) {
    ed->register_name = name;
    ed->register_fresh = true;
}

// After a command, or a key that ran none: the count and the register that
// were given for it have been used. A command still waiting for its argument
// key keeps both, and a register chosen by this very key
// (editor_choose_register) is for the command to come, and so is the count
// given before it. The one place they are cleared after a key
// (editor/command.h).
static void forget_arguments(Editor *ed) {
    if (ed->next_key) return;
    if (ed->register_fresh) {
        ed->register_fresh = false;
        return;
    }
    ed->count = 0;
    ed->register_name = 0;
}

// `index` is what a keymap holds: a command's id, or the number of an action
// defined in the configuration (ACTION_ID_FIRST).
static void run_command(Editor *ed, isize index) {
    bool is_action = index <= ACTION_ID_FIRST;
    const char *name = is_action ? "key binding" : command_info(ed, index).name;
    Mode mode_before = ed->mode;
    Status st;

    ed->vertical_move = false;
    if (is_action) {
        st = run_action(ed, &ed->actions.items[ACTION_ID_FIRST - index]);
    } else {
        st = command_run(ed, index);
    }
    // Leaving insert mode ends the undo step that the typing built up.
    if (st == CX_OK && mode_before == MODE_INSERT && ed->mode != MODE_INSERT) {
        st = document_commit(ed->doc, ed->now_ms);
    }
    settle(ed, st, name);

    ed->pending_count = 0;
    ed->goals_live = ed->vertical_move;
    forget_arguments(ed);
}

LineEdit *editor_input(Editor *ed) {
    return ed->mode == MODE_PICKER ? &ed->picker.query : &ed->prompt;
}

// Inserts a typed character at the cursor of the line being typed in. False
// if it is refused: when the line is full, which the command line reports
// and the picker passes over, or when it is not a character.
static bool input_insert(Editor *ed, u32 codepoint) {
    u8 encoded[UTF8_MAX_BYTES];
    isize len;
    Status st = utf8_encode(codepoint, encoded, &len);
    if (st == CX_OK) st = line_edit_insert(editor_input(ed), (Str){encoded, len});
    if (st == CX_ERR_OVERFLOW && ed->mode == MODE_PROMPT) {
        editor_message(ed, true, "Line full: %d bytes", EDITOR_PROMPT_MAX);
    } else if (st != CX_OK && st != CX_ERR_OVERFLOW) {
        editor_message(ed, true, "typing: %s", status_name(st));
    }
    return st == CX_OK;
}

void editor_input_insert(Editor *ed, Str text) {
    isize at = 0;
    while (at < text.len) {
        Utf8Decoded d = utf8_decode(text, at);
        if (d.codepoint == '\n') break;
        if (d.valid && d.codepoint >= ' ' && !input_insert(ed, d.codepoint)) break;
        at += d.len;
    }
}

// After a key or a paste that left the command line open: if the line is a
// pattern, show what it would do as it now stands.
static void prompt_changed(Editor *ed) {
    if (ed->mode != MODE_PROMPT || !prompt_kind_previews(ed->prompt_kind)) return;
    settle(ed, search_prompt_preview(ed), "search");
}

static void handle_key(Editor *ed, Key key);

// The key entries of the layers (LAYERS). Each is offered a key that no
// layer above it took, and returns whether it took it. A layer with a keymap
// of its own takes it only while the mode's keymap is not in the middle of a
// sequence; of a sequence begun in the layer's keymap that comes to nothing,
// only the last key goes on to the layers below.

// Steps keymap `id` (KEYMAP_POPUP and the like) from `*state`, the layer's
// place in it, and runs the command the key completes: true unless the key
// is not bound there.
static bool layer_keymap_take(Editor *ed, i32 id, i32 *state, Key key) {
    i32 command = KEYMAP_NO_COMMAND;
    KeymapStep step = keymap_step(&ed->keymaps[id], state, key, &command);
    if (step == KEYMAP_MATCHED) run_command(ed, command);
    return step != KEYMAP_UNBOUND;
}

// A question being asked takes every key.
static bool dialog_key(Editor *ed, Key key) {
    if (!ed->dialog.box.shown) return false;
    layer_keymap_take(ed, KEYMAP_DIALOG, &ed->dialog.box.key_state, key);
    return true;
}

// A command waiting for a key as its argument takes the next one.
static bool argument_key(Editor *ed, Key key) {
    NextKeyFn fn = ed->next_key;
    CommandContext cc;
    if (!fn) return false;
    ed->next_key = NULL;
    ed->vertical_move = false;
    cc = command_context(ed);
    settle(ed, fn(&cc, key), "command");
    ed->goals_live = false;
    forget_arguments(ed);
    return true;
}

// The text popup takes the keys of its own keymap in normal and select mode;
// any other key puts it away and goes on. One left up when the mode changed
// with no key (a picker opened by an answer) is put away. The signature is
// left for whoever put it up to settle (language_servers_settle_signature).
static bool popup_key(Editor *ed, Key key) {
    if (!ed->popup.shown || ed->key_state != 0) return false;
    if ((ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT) &&
        layer_keymap_take(ed, KEYMAP_POPUP, &ed->popup.key_state, key)) {
        return true;
    }
    popup_hide(ed);
    return false;
}

// The file explorer, while it has the focus, takes the keys of its keymap;
// any other gives the focus back to the window and goes on.
static bool explorer_key(Editor *ed, Key key) {
    if (!explorer_focused(ed) || ed->key_state != 0) return false;
    if (layer_keymap_take(ed, KEYMAP_EXPLORER, &ed->explorer.key_state, key)) return true;
    ed->panel.focused = false;
    return false;
}

// An oil directory buffer, while focused in normal mode, takes the keys of
// KEYMAP_OIL before falling through to the mode's own bindings.
static bool oil_key(Editor *ed, Key key) {
    i32 command = KEYMAP_NO_COMMAND;
    KeymapStep step;
    if (!oil_focused(ed) || ed->key_state != 0) {
        ed->oil_key_state = 0;
        ed->oil_pending_count = 0;
        return false;
    }
    if (ed->oil_pending_count < KEYMAP_MAX_SEQUENCE) {
        ed->oil_pending_keys[ed->oil_pending_count++] = key;
    }
    step = keymap_step(&ed->keymaps[KEYMAP_OIL], &ed->oil_key_state, key, &command);
    if (step == KEYMAP_PENDING) return true;
    ed->oil_pending_count = 0;
    if (step == KEYMAP_MATCHED) {
        run_command(ed, command);
        return true;
    }
    return false;
}

// While shell commands run, the keys of their keymap stop them.
static bool shell_key(Editor *ed, Key key) {
    return shell_running(ed) && ed->key_state == 0 &&
           (ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT) &&
           layer_keymap_take(ed, KEYMAP_SHELL, &ed->shell.key_state, key);
}

// A menu takes the keys of its own keymap in the mode it was shown in. A
// menu for a word follows what any other key did (editor_handle_key), while
// a plain list is put away first.
static bool menu_key(Editor *ed, Key key) {
    if (!ed->menu.shown || ed->key_state != 0 || ed->mode != (Mode)ed->menu.mode) return false;
    if (layer_keymap_take(ed, KEYMAP_MENU, &ed->menu.key_state, key)) return true;
    if (ed->menu.listed) menu_hide(ed);
    return false;
}

// A snippet being filled in takes the keys of its keymap in insert mode,
// below the menu, which keeps its keys while it is up
// (snippet_session_follow).
static bool snippet_key(Editor *ed, Key key) {
    return ed->snippet.active && ed->key_state == 0 && ed->mode == MODE_INSERT &&
           layer_keymap_take(ed, KEYMAP_SNIPPET, &ed->snippet.key_state, key);
}

// The keys of the mode, which the text takes at the bottom of the layers:
// counts, key sequences and sticky prefixes, and, where text is typed (insert
// mode, the command line, the picker's query), characters. Takes every key.
static bool mode_key(Editor *ed, Key key) {
    i32 command = KEYMAP_NO_COMMAND;
    KeymapStep step;
    bool plain_char;

    // A sticky prefix is always where the keymap is; if something else moved
    // the keymap (a prompt opened, a mode set), it is no longer there.
    if (ed->key_state != ed->sticky_state) ed->sticky_state = 0;

    // A number before a command, in the modes that take one and not in the
    // middle of a key sequence. A leading zero is not a count.
    if ((ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT) && ed->key_state == 0 &&
        key.mods == 0 && key.code >= '0' && key.code <= '9' && (key.code != '0' || ed->count > 0)) {
        if (ed->count < 100000000) ed->count = ed->count * 10 + (isize)(key.code - '0');
        return true;
    }

    if (ed->pending_count < KEYMAP_MAX_SEQUENCE) ed->pending_keys[ed->pending_count++] = key;
    step = keymap_step(&ed->keymaps[ed->mode], &ed->key_state, key, &command);
    if (step == KEYMAP_PENDING) {
        if (ed->sticky_arm) {
            ed->sticky_arm = false;
            ed->sticky_state = ed->key_state;
            ed->sticky_count = ed->pending_count;
            memcpy(ed->sticky_keys, ed->pending_keys, (usize)ed->pending_count * sizeof(Key));
        }
        return true;
    }
    ed->sticky_arm = false;

    if (step == KEYMAP_MATCHED) {
        Mode mode_before = ed->mode;
        run_command(ed, command);
        if (ed->mode != mode_before || ed->next_key) ed->sticky_state = 0;
        if (ed->sticky_state != 0) {
            ed->key_state = ed->sticky_state;
            ed->pending_count = ed->sticky_count;
            memcpy(ed->pending_keys, ed->sticky_keys, (usize)ed->sticky_count * sizeof(Key));
        }
        return true;
    }

    // A key that is not bound under a sticky prefix leaves it, and is then
    // pressed as if the prefix had not been there.
    if (ed->sticky_state != 0) {
        ed->sticky_state = 0;
        ed->pending_count = 0;
        handle_key(ed, key);
        return true;
    }

    // Not bound. Where text is being typed, a plain character, pressed on
    // its own rather than as the tail of a failed sequence, is text.
    plain_char = ed->pending_count == 1 && key_is_char(key) &&
                 !(key.mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_SUPER));
    if (plain_char && ed->mode == MODE_INSERT) {
        Status st = snippet_session_replace(ed);
        if (st == CX_OK) st = command_insert_char(ed, key.code);
        if (st == CX_OK) st = language_servers_typed(ed, key.code);
        settle(ed, st, "insert");
        ed->goals_live = false;
    } else if (plain_char && (ed->mode == MODE_PROMPT || ed->mode == MODE_PICKER)) {
        // The picker's list is not matched against the query here but when
        // it is next needed (drawn, moved in, chosen from): keys that arrive
        // together cost one pass.
        input_insert(ed, key.code);
    }
    ed->pending_count = 0;
    forget_arguments(ed);
    return true;
}

// Out of memory, or text that cannot be kept, for keeping keys: the key
// itself was handled, but what was being kept is incomplete and must not be
// replayed.
static void stop_keeping_keys(Editor *ed, Status st) {
    ed->macro_recording = false;
    tape_clear(&ed->insert);
    ed->insert_open = false;
    editor_message(ed, true, "Stopped recording keys: %s", status_name(st));
}

// Reserves the room a paste is gathered in, the first time it is needed.
static Status paste_buffer_open(Editor *ed) {
    if (ed->paste_arena.base) return CX_OK;
    // Room for the longest paste however the buffer happens to grow.
    TRY(arena_init(&ed->paste_arena, 2 * EDITOR_PASTE_MAX));
    strbuf_init(&ed->paste, &ed->paste_arena);
    return CX_OK;
}

static void apply_paste(Editor *ed, Str text);

// Presses the keys that a command asked to have replayed. A run of pasted
// characters among them is inserted as one paste.
static void run_replay(Editor *ed) {
    if (ed->replay.len == 0 || ed->replaying) return;
    ed->replaying = true;
    // The list may grow, and move, as it is walked: a replayed key may ask
    // for a replay of its own.
    for (ed->replay_at = 0; ed->replay_at < ed->replay.len && !ed->quit; ed->replay_at++) {
        if (ed->replay.items[ed->replay_at].mods & KEY_MOD_PASTE) {
            isize end = ed->replay_at, i;
            Status st = paste_buffer_open(ed);
            do {
                end++;
            } while (end < ed->replay.len && (ed->replay.items[end].mods & KEY_MOD_PASTE) &&
                     !(ed->replay.items[end].mods & KEY_MOD_PASTE_START));
            strbuf_clear(&ed->paste);
            for (i = ed->replay_at; st == CX_OK && i < end; i++) {
                u8 encoded[UTF8_MAX_BYTES];
                isize encoded_len;
                st = utf8_encode(ed->replay.items[i].code, encoded, &encoded_len);
                if (st == CX_OK) st = strbuf_append(&ed->paste, (Str){encoded, encoded_len});
            }
            ed->replay_at = end - 1;
            if (st == CX_OK) {
                apply_paste(ed, strbuf_str(&ed->paste));
            } else {
                editor_message(ed, true, "Paste not inserted: %s", status_name(st));
            }
            strbuf_clear(&ed->paste);
        } else {
            handle_key(ed, ed->replay.items[ed->replay_at]);
        }
        while (ed->replay_depth > 0 && ed->replay_ends[ed->replay_depth - 1] <= ed->replay_at + 1) {
            ed->replay_depth--;
        }
    }
    ed->replaying = false;
    tape_clear(&ed->replay);
}

void editor_handle_key(Editor *ed, Key key) {
    Mode mode_before = ed->mode;
    Status st = CX_OK, followed;
    i32 i;

    key = key_normalize(key);
    ed->which_key.oil_was_listed = ed->which_key.oil_listed;
    ed->which_key.registers_listed = false;
    ed->which_key.oil_listed = false;
    // The keys of the command in progress, with the count and register
    // given for it, for whoever needs to know what began something (below).
    if (ed->key_state == 0 && !ed->next_key && ed->count == 0 && ed->register_name == 0) {
        ed->recent_count = 0;
    }
    if (ed->recent_count < EDITOR_RECENT_MAX) ed->recent_keys[ed->recent_count] = key;
    if (ed->recent_count <= EDITOR_RECENT_MAX) ed->recent_count++;
    if (ed->macro_recording) st = tape_push(&ed->macro, key);

    handle_key(ed, key);
    followed = menu_follow(ed);
    if (followed != CX_OK) settle(ed, followed, "menu");
    snippet_session_follow(ed);

    // A stay in insert mode is kept, from the keys of the command that
    // began it to the key that ended it, so that it can be repeated. One
    // whose beginning was not kept whole is not kept at all.
    if (mode_before != MODE_INSERT && ed->mode == MODE_INSERT) {
        tape_clear(&ed->insert);
        ed->insert_open = ed->recent_count <= EDITOR_RECENT_MAX;
        for (i = 0; ed->insert_open && i < ed->recent_count && st == CX_OK; i++) {
            st = tape_push(&ed->insert, ed->recent_keys[i]);
        }
    } else if (mode_before == MODE_INSERT && ed->insert_open) {
        if (st == CX_OK) st = tape_push(&ed->insert, key);
        if (ed->mode != MODE_INSERT) ed->insert_open = false;
    }
    if (st != CX_OK) stop_keeping_keys(ed, st);
    // Not for the key that opened the line: there is nothing typed yet.
    if (mode_before == MODE_PROMPT) prompt_changed(ed);
    run_replay(ed);
    popup_settle(ed);
    language_servers_settle_signature(ed);
    note_edits(ed);
    which_key_after_key(ed);
    ed->which_key.oil_was_listed = false;
    disk_watch_sync(ed);
}

// Inserts `text`, which may be a view of `ed->paste` but not of scratch.
static void apply_paste(Editor *ed, Str text) {
    bool input = ed->mode == MODE_PROMPT || ed->mode == MODE_PICKER;
    Status st;
    arena_reset(ed->scratch);
    ed->message[0] = 0;
    ed->next_key = NULL;
    popup_hide(ed);
    popup_hide_signature(ed);
    if (text.len == 0) return;

    st = text_convert_line_breaks(ed->scratch, text,
                                  input ? TEXT_LINE_ENDING_LF : ed->doc->line_ending, &text);
    if (st != CX_OK) {
        editor_message(ed, true, "paste: %s", status_name(st));
        return;
    }

    if (input) {
        editor_input_insert(ed, text);
        if (ed->mode == MODE_PROMPT) prompt_changed(ed);
        if (ed->mode == MODE_PICKER) global_search_follow(ed);
        return;
    }
    st = snippet_session_replace(ed);
    if (st == CX_OK) st = command_paste_text(ed, text);
    if (st == CX_OK) st = menu_follow(ed);
    snippet_session_follow(ed);
    settle(ed, st, "paste");
    ed->goals_live = false;
}

void editor_handle_paste(Editor *ed, Str text) {
    bool in_insert = ed->mode == MODE_INSERT && ed->insert_open;
    isize at = 0;
    Status st = CX_OK;
    if (ed->dialog.box.shown) return;
    while ((ed->macro_recording || in_insert) && at < text.len && st == CX_OK) {
        Utf8Decoded d = utf8_decode(text, at);
        Key key = key_new(d.codepoint,
                          at == 0 ? KEY_MOD_PASTE | KEY_MOD_PASTE_START : KEY_MOD_PASTE);
        at += d.len;
        if (!d.valid) st = CX_ERR_INVALID_ARG;
        if (st == CX_OK && ed->macro_recording) st = tape_push(&ed->macro, key);
        if (st == CX_OK && in_insert) st = tape_push(&ed->insert, key);
    }
    apply_paste(ed, text);
    if (st != CX_OK) stop_keeping_keys(ed, st);
}

void editor_paste_piece(Editor *ed, Str piece, bool last) {
    Status st = ed->paste_status;
    if (st == CX_OK) st = paste_buffer_open(ed);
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

// The selection of the text that `w` shows: the document's own, or the one it
// has parked.
static const Selection *window_selection(const Window *w) {
    return w->parked ? &w->selection.selection : &w->buffer->doc.selection;
}

// The columns the file name keeps before the branch name may take the room.
#define STATUS_PATH_ROOM 20

// The blank columns before each segment (EditorStatusSegment) of the status
// line: on the left, before the first of them too.
static const i32 STATUS_GAPS[] = {0, 0, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2};
_Static_assert(sizeof STATUS_GAPS / sizeof STATUS_GAPS[0] == EDITOR_STATUS_POSITION + 1,
               "a gap for every segment");

// The blank columns before a segment set by code (editor/segments.h).
#define STATUS_CUSTOM_GAP 2

// The most pieces a part of the status line can have: what the settings list
// and, in the right part, every segment set by code that they do not.
#define STATUS_PIECES_MAX (EDITOR_STATUS_SEGMENTS_MAX + SEGMENTS_MAX)

// A segment of the status line as it is drawn: its text, in scratch memory
// or the segment's own, the columns that text takes, its style, its gap
// (STATUS_GAPS), and whether it is left out when the row is short: no (0),
// or after (1) or before (2) the others that are.
typedef struct StatusPiece {
    Str text;
    i32 width;
    Style style;
    i32 gap;
    i32 yields;
} StatusPiece;

// The columns `count` pieces take side by side, each after its gap but the
// first unless `gap_first`.
static i32 status_width(const StatusPiece *pieces, i32 count, bool gap_first) {
    i32 total = 0, i;
    for (i = 0; i < count; i++) {
        total += (i > 0 || gap_first ? pieces[i].gap : 0) + pieces[i].width;
    }
    return total;
}

// Draws `count` pieces side by side in row `y` from column `*io_x`, each
// after its gap but the first unless `gap_first`, and nothing at or past
// column `end`. `*io_x` is left after the last column drawn.
static Status status_put(Grid *g, i32 y, i32 end, const StatusPiece *pieces, i32 count,
                         bool gap_first, i32 *io_x) {
    i32 i, shown;
    for (i = 0; i < count && *io_x < end; i++) {
        if (i > 0 || gap_first) *io_x += pieces[i].gap;
        if (*io_x >= end) break;
        TRY(grid_put_text_within(g, *io_x, y, end - *io_x, pieces[i].text, pieces[i].style,
                                 &shown));
        *io_x += shown;
    }
    return CX_OK;
}

// Appends what `segment` says of window `w` to `out`: nothing, if it has
// nothing to say. The mode, and what is being typed for a command, are said
// for the window being edited only.
static Status status_segment(Editor *ed, const Window *w, EditorStatusSegment segment,
                             StrBuf *out) {
    // How many things the language server says are wrong, by kind.
    static const char LETTER[DIAGNOSTIC_SEVERITY_COUNT] = {'E', 'W', 'I', 'H'};
    const Document *doc = &w->buffer->doc;
    bool focused = w == ed->window;
    Rope text = doc->text;
    Range primary = selection_primary(window_selection(w));
    isize cursor;
    u8 name[UTF8_MAX_BYTES];
    isize name_len;
    i32 i;
    switch (segment) {
    case EDITOR_STATUS_MODE:
        if (focused) TRY(strbuf_appendf(out, " %s ", mode_name(ed->mode)));
        break;
    case EDITOR_STATUS_RECORDING:
        if (focused && ed->macro_recording) {
            TRY(utf8_encode(ed->macro_register, name, &name_len));
            TRY(strbuf_appendf(out, "REC %.*s ", (int)name_len, (const char *)name));
        }
        break;
    case EDITOR_STATUS_FILE_NAME:
        TRY(strbuf_append(out, editor_display_path(ed, editor_buffer_name(w->buffer))));
        break;
    case EDITOR_STATUS_MODIFIED:
        if (document_is_modified(doc)) TRY(strbuf_append(out, S("[+]")));
        break;
    case EDITOR_STATUS_DISK_STATE:
        if (document_disk_state(doc) == DOCUMENT_DISK_CHANGED) TRY(strbuf_append(out, S("[!]")));
        if (document_disk_state(doc) == DOCUMENT_DISK_GONE) TRY(strbuf_append(out, S("[gone]")));
        break;
    case EDITOR_STATUS_BUFFER_INDEX:
        if (ed->buffer_count > 1) {
            TRY(strbuf_appendf(out, "%d/%d", (int)editor_buffer_index(ed, w->buffer) + 1,
                               (int)ed->buffer_count));
        }
        break;
    case EDITOR_STATUS_PARSING:
        // A large file is plain until it has been parsed, and short until it
        // has been read: say that the rest is coming, not broken.
        if (doc->load) {
            TRY(strbuf_appendf(out, "loading %d%%", (int)file_load_percent(doc->load)));
        } else if (doc->partial) {
            TRY(strbuf_append(out, S("[partial]")));
        } else if (syntax_is_parsing(&doc->syntax)) {
            TRY(strbuf_append(out, S("parsing...")));
        }
        break;
    case EDITOR_STATUS_LANGUAGE_SERVER:
        TRY(strbuf_append(out, language_servers_status(ed, w->buffer)));
        break;
    case EDITOR_STATUS_VERSION_CONTROL:
        TRY(strbuf_append(out, (Str){ed->vcs.branch, ed->vcs.branch_len}));
        break;
    case EDITOR_STATUS_PENDING_KEYS:
        if (focused && ed->count > 0) TRY(strbuf_appendf(out, "%d", (int)ed->count));
        for (i = 0; focused && i < ed->pending_count; i++) {
            if (out->len > 0) TRY(strbuf_append_byte(out, ' '));
            TRY(key_format(ed->pending_keys[i], out));
        }
        break;
    case EDITOR_STATUS_REGISTER:
        if (focused && ed->register_name) {
            TRY(utf8_encode(ed->register_name, name, &name_len));
            TRY(strbuf_appendf(out, "reg=%.*s", (int)name_len, (const char *)name));
        }
        break;
    case EDITOR_STATUS_DIAGNOSTICS:
        for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
            isize count = doc->diagnostics.by_severity[i];
            if (count == 0) continue;
            TRY(strbuf_appendf(out, "%s%c%d", out->len > 0 ? " " : "", LETTER[i], (int)count));
        }
        break;
    case EDITOR_STATUS_SELECTIONS:
        if (window_selection(w)->len > 1) {
            TRY(strbuf_appendf(out, "%d sel", (int)window_selection(w)->len));
        }
        break;
    case EDITOR_STATUS_FILE_TYPE:
        if (doc->syntax.language) TRY(strbuf_appendf(out, "%s", doc->syntax.language->name));
        break;
    case EDITOR_STATUS_ENCODING:
        if (doc->encoding != ENCODING_UTF8) TRY(strbuf_append(out, encoding_name(doc->encoding)));
        break;
    case EDITOR_STATUS_LINE_ENDING:
        if (doc->line_ending == TEXT_LINE_ENDING_CRLF) TRY(strbuf_append(out, S("CRLF")));
        break;
    case EDITOR_STATUS_BOM:
        if (doc->bom) TRY(strbuf_append(out, S("BOM")));
        break;
    case EDITOR_STATUS_POSITION:
        cursor = !focused || mode_has_block_cursor(ed) ? cursor_pos(text, primary) : primary.head;
        TRY(strbuf_appendf(out, "%d:%d/%d", (int)rope_byte_to_line(text, cursor) + 1,
                           (int)view_column(&w->view, doc, cursor, document_columns(ed, doc)) + 1,
                           (int)rope_line_count(text)));
        break;
    }
    return CX_OK;
}

// The status line of window `w`, in row `y` from column `x`, `width` wide:
// " NOR  path [+]            12:5/30 " and the like, by the segments of the
// settings. The left part is drawn from the left edge, the right part against
// it with a column to spare, and the centre part in the middle if it fits
// between them. The file name in the left part takes what room the others
// leave: it gives way from its left, and the segments after it give way
// whole when they would leave it fewer than two columns.
//
// A segment set by code is drawn where the settings name it, and first in
// the right part if they do not, in its style's colours over the status
// line's background unless the style has one of its own. When the parts
// would leave the file name fewer than STATUS_PATH_ROOM columns (or, with no
// file name on the left, do not fit), pieces are left out whole until they
// do: the segments set by code, from the last of the right part back to the
// first of the left, and then the branch name. Those after the file name
// give way with the others there.
static Status render_status(Editor *ed, Grid *g, const Window *w, i32 x, i32 y, i32 width) {
    const EditorStatusList *lists[3] = {&ed->status_left, &ed->status_center, &ed->status_right};
    Style mode_style = ed->mode == MODE_INSERT   ? ed->theme.status_insert
                       : ed->mode == MODE_SELECT ? ed->theme.status_select
                                                 : ed->theme.status_mode;
    StatusPiece pieces[3][STATUS_PIECES_MAX];
    i32 counts[3] = {0, 0, 0}, file = -1, side, i;
    i32 head, used, centre_width, right_width, right_x, centre_x, end, path_x, room, marks;
    i32 shown = 0, at;
    StrBuf path;
    Str name;

    for (side = 0; side < 3; side++) {
        i32 unplaced = side == 2 ? SEGMENTS_MAX : 0;
        for (i = -unplaced; i < lists[side]->count; i++) {
            i32 segment = i < 0 ? EDITOR_STATUS_CUSTOM + i + unplaced : (i32)lists[side]->items[i];
            i32 slot = segment - EDITOR_STATUS_CUSTOM;
            StatusPiece piece = {.style = ed->theme.status};
            if (slot >= 0) {
                const SegmentsText *said = segments_text(&ed->segments, slot, w->buffer->id);
                Style named;
                if (!said || (i < 0 && segments_is_placed(ed, slot))) continue;
                piece.text = (Str){said->text, said->len};
                piece.gap = STATUS_CUSTOM_GAP;
                piece.yields = 2;
                if (theme_style(&ed->theme, (Str){said->style, said->style_len}, &named)) {
                    if (named.bg == ed->theme.text.bg) named.bg = piece.style.bg;
                    piece.style = named;
                }
            } else {
                StrBuf text;
                strbuf_init(&text, ed->scratch);
                TRY(status_segment(ed, w, (EditorStatusSegment)segment, &text));
                if (text.len == 0) continue;
                if (side == 0 && segment == EDITOR_STATUS_FILE_NAME && file < 0) file = counts[0];
                if (segment == EDITOR_STATUS_MODE || segment == EDITOR_STATUS_RECORDING) {
                    piece.style = mode_style;
                }
                piece.text = strbuf_str(&text);
                piece.gap = STATUS_GAPS[segment];
                piece.yields = segment == EDITOR_STATUS_VERSION_CONTROL ? 1 : 0;
            }
            piece.width = (i32)grapheme_str_width(piece.text, ed->ambiguous_wide);
            pieces[side][counts[side]++] = piece;
        }
    }
    for (;;) {
        i32 from = -1, drop = 0;
        head = file >= 0 ? file : counts[0];
        used = status_width(pieces[0], head, true);
        centre_width = status_width(pieces[1], counts[1], false);
        right_width = status_width(pieces[2], counts[2], false) + (counts[2] > 0 ? 1 : 0);
        if (width - used - centre_width - right_width >= (file >= 0 ? STATUS_PATH_ROOM : 0)) break;
        for (side = 0; side < 3; side++) {
            for (i = 0; i < (side == 0 ? head : counts[side]); i++) {
                if (pieces[side][i].yields > 0 &&
                    (from < 0 || pieces[side][i].yields >= pieces[from][drop].yields)) {
                    from = side;
                    drop = i;
                }
            }
        }
        if (from < 0) break;
        memmove(&pieces[from][drop], &pieces[from][drop + 1],
                sizeof(StatusPiece) * (usize)(counts[from] - drop - 1));
        counts[from]--;
        if (from == 0 && file >= 0) file--;
    }

    grid_fill(g, x, y, width, 1, ed->theme.status);
    at = x;
    TRY(status_put(g, y, x + width, pieces[0], head, true, &at));
    right_x = width - right_width > used ? width - right_width : used;
    at = x + right_x;
    TRY(status_put(g, y, x + width, pieces[2], counts[2], false, &at));
    end = right_x;
    centre_x = (width - centre_width) / 2;
    if (counts[1] > 0 && centre_x >= used && centre_x + centre_width <= right_x) {
        at = x + centre_x;
        TRY(status_put(g, y, x + width, pieces[1], counts[1], false, &at));
        end = centre_x;
    }

    if (file < 0) return CX_OK;
    path_x = used + pieces[0][file].gap;
    room = end - path_x - 1;
    if (room <= 0) return CX_OK;
    marks = status_width(pieces[0] + file + 1, counts[0] - file - 1, true);
    if (room - marks < 2) {
        counts[0] = file + 1;
        marks = 0;
    }
    name = pieces[0][file].text;
    strbuf_init(&path, ed->scratch);
    if (pieces[0][file].width > room - marks) {
        TRY(strbuf_append(&path, S(ELLIPSIS)));
        name = grapheme_fit_tail(name, room - marks - 1, ed->ambiguous_wide);
    }
    TRY(strbuf_append(&path, name));
    TRY(grid_put_text_within(g, x + path_x, y, room, strbuf_str(&path), pieces[0][file].style,
                             &shown));
    at = x + path_x + shown;
    return status_put(g, y, x + path_x + room, pieces[0] + file + 1, counts[0] - file - 1, true,
                      &at);
}

// Lays out the buffer line: `labels[i]` is the text for buffer i, which
// starts in column `starts[i]` of the unscrolled row and ends where the next
// starts (`starts[buffer_count]` is the row's whole length), and `*out_left`
// is how many columns the row is scrolled by so that the current buffer's
// name is whole, with room for a "<" or ">" at an edge where names are cut.
// Names are as few of the last steps of the path as tell a buffer from the
// others, with "[+]" after those with unsaved changes. Both arrays have
// `buffer_count` (+ 1 for `starts`) places, in the scratch arena.
static Status bufferline_layout(Editor *ed, Str *labels, i32 *starts, i32 *out_left) {
    i32 total = 0, current_start = 0, current_end = 0, left = 0;
    isize i, j;

    *out_left = 0;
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
        if (document_disk_state(&b->doc) == DOCUMENT_DISK_CHANGED) {
            TRY(strbuf_append(&label, S("[!]")));
        }
        if (document_disk_state(&b->doc) == DOCUMENT_DISK_GONE) {
            TRY(strbuf_append(&label, S("[gone]")));
        }
        TRY(strbuf_append_byte(&label, ' '));
        labels[i] = strbuf_str(&label);
        starts[i] = total;
        if (b == ed->buffer) current_start = total;
        total += (i32)grapheme_str_width(labels[i], ed->ambiguous_wide);
        if (b == ed->buffer) current_end = total;
    }
    starts[ed->buffer_count] = total;
    if (total > ed->width) {
        // The current name ends a column before ">", or as far right as the
        // names go; and starts at least a column after "<", or at the start
        // of the row if it is wider than the row.
        left = current_end + 1 - ed->width;
        if (left > total - ed->width) left = total - ed->width;
        if (left > current_start - 1) left = current_start - 1;
        if (left < 0) left = 0;
    }
    *out_left = left;
    return CX_OK;
}

// In the top row, where there is a buffer line: " a.c  src/b.c[+]  tests/b.c "
// and the like (see bufferline_layout), the current buffer's name in a style
// of its own, with "<" or ">" at an edge where names are cut.
static Status render_bufferline(Editor *ed, Grid *g, LayerFrame *f) {
    Str *labels;
    i32 *starts;
    i32 left, x;
    isize i;

    (void)f;
    if (editor_view_top(ed) == 0) return CX_OK;
    if (topline_active(&ed->topline)) {
        return topline_render(&ed->topline, &ed->theme, ed->ambiguous_wide, g, ed->width);
    }
    labels = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
    starts = ARENA_ARRAY(ed->scratch, i32, ed->buffer_count + 1);
    if (!labels || !starts) return CX_ERR_OOM;
    TRY(bufferline_layout(ed, labels, starts, &left));
    grid_fill(g, 0, 0, ed->width, 1, ed->theme.bufferline);
    x = -left;
    for (i = 0; i < ed->buffer_count; i++) {
        bool current = ed->buffers[i] == ed->buffer;
        i32 used;
        TRY(grid_put_text(g, x, 0, labels[i],
                          current ? ed->theme.bufferline_active : ed->theme.bufferline, &used));
        x += used;
    }
    if (left > 0) TRY(grid_put_text(g, 0, 0, S("<"), ed->theme.bufferline, NULL));
    if (left + ed->width < starts[ed->buffer_count]) {
        TRY(grid_put_text(g, ed->width - 1, 0, S(">"), ed->theme.bufferline, NULL));
    }
    return CX_OK;
}

// The lines one step of the mouse wheel scrolls.
#define MOUSE_WHEEL_LINES 3

bool editor_handle_mouse(Editor *ed, const InputEvent *e) {
    bool block = mode_has_block_cursor(ed);
    LayoutRect rects[LAYOUT_NODES_MAX], area;
    Window *under;
    i32 node;
    Rope text;
    Range primary, r;
    isize pos;
    Status st = CX_OK;

    if (!ed->mouse || ed->mode == MODE_PICKER || ed->mode == MODE_PROMPT || ed->dialog.box.shown) {
        return false;
    }
    arena_reset(ed->scratch);
    if (e->action == MOUSE_RELEASE) {
        ed->mouse_down = false;
        return false;
    }
    if (explorer_mouse(ed, e)) return true;
    editor_place_windows(ed, rects);
    node = layout_window_at(&ed->layout, rects, e->column, e->row);
    under = node >= 0 ? ed->windows[node] : NULL;
    if (e->button == MOUSE_WHEEL_UP || e->button == MOUSE_WHEEL_DOWN) {
        Window *edited = ed->window;
        isize command = command_find(e->button == MOUSE_WHEEL_UP ? S("scroll_up") : S("scroll_down"));
        ASSERT(command >= 0);
        ed->message[0] = 0;
        if (under) st = editor_focus_window(ed, under);
        if (st == CX_OK) {
            ed->vertical_move = false;
            settle(ed, command_run_counted(ed, command, MOUSE_WHEEL_LINES), "scroll");
            ed->goals_live = ed->vertical_move;
            st = editor_focus_window(ed, edited);
        }
        settle(ed, st, "mouse");
        return true;
    }
    if (e->button != MOUSE_LEFT || (e->action != MOUSE_PRESS && e->action != MOUSE_DRAG)) {
        return false;
    }

    if (e->action == MOUSE_PRESS) {
        ed->next_key = NULL;
        ed->mouse_down = false;
        if (editor_view_top(ed) > 0 && e->row == 0) {
            if (topline_active(&ed->topline)) {
                i32 id = topline_buffer_at(&ed->topline, ed->ambiguous_wide, ed->width, e->column);
                if (id > 0) {
                    Buffer *b = editor_buffer_by_id(ed, id);
                    if (b) {
                        ed->message[0] = 0;
                        st = editor_show_buffer(ed, b);
                        settle(ed, st, "buffer");
                    }
                }
                return true;
            }
            Str *labels = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
            i32 *starts = ARENA_ARRAY(ed->scratch, i32, ed->buffer_count + 1);
            i32 left = 0, at;
            isize i;
            if (!labels || !starts) st = CX_ERR_OOM;
            if (st == CX_OK) st = bufferline_layout(ed, labels, starts, &left);
            at = e->column + left;
            for (i = 0; st == CX_OK && i < ed->buffer_count; i++) {
                if (at < starts[i] || at >= starts[i + 1]) continue;
                ed->message[0] = 0;
                st = editor_show_buffer(ed, ed->buffers[i]);
                break;
            }
            settle(ed, st, "buffer");
            return true;
        }
        if (!under) return false;
        ed->message[0] = 0;
        ed->panel.focused = false;
        st = editor_focus_window(ed, under);
        area = editor_window_area(ed, under);
        if (st != CX_OK || e->row >= area.y + area.height) {
            settle(ed, st, "mouse");
            return true;
        }
        ed->mouse_down = true;
    } else if (!ed->mouse_down) {
        return false;
    }

    ed->message[0] = 0;
    area = editor_window_area(ed, ed->window);
    text = ed->doc->text;
    pos = view_byte_at(ed->view, ed->doc, area.width, editor_columns(ed),
                       (i32)num_clamp(e->column - area.x, 0, area.width - 1),
                       (i32)num_clamp(e->row - area.y, 0, area.height - 1), ed->soft_wrap);
    if (block && pos > text_line_start(text, pos) && pos == text_line_end(text, pos)) {
        pos = text_prev_grapheme(text, pos);
    }
    primary = selection_primary(&ed->doc->selection);
    if (e->action == MOUSE_PRESS) {
        ed->mouse_anchor = pos;
        r = block ? cursor_move(text, primary, pos, false) : range_new(pos, pos);
    } else if (block) {
        r = cursor_move(text, cursor_move(text, primary, ed->mouse_anchor, false), pos, true);
    } else {
        return true;
    }
    st = editor_select(ed, &r, 1, 0);
    settle(ed, st, "mouse");
    ed->goals_live = false;
    return true;
}

// What is shown in front of the command line, saying what it is for.
static Str prompt_label(const Editor *ed) {
    switch (ed->prompt_kind) {
    case PROMPT_COMMAND: return S(":");
    case PROMPT_SEARCH: return S("search:");
    case PROMPT_SEARCH_BACKWARD: return S("rsearch:");
    case PROMPT_SELECT: return S("select:");
    case PROMPT_SPLIT: return S("split:");
    case PROMPT_KEEP: return S("keep:");
    case PROMPT_REMOVE: return S("remove:");
    case PROMPT_GLOBAL_SEARCH: return S("global search:");
    case PROMPT_GLOBAL_SEARCH_HERE: return S("search here:");
    case PROMPT_RENAME: return S("rename to:");
    case PROMPT_SHELL_PIPE: return S("pipe:");
    case PROMPT_SHELL_PIPE_TO: return S("pipe-to:");
    case PROMPT_SHELL_INSERT_OUTPUT: return S("insert-output:");
    case PROMPT_SHELL_APPEND_OUTPUT: return S("append-output:");
    case PROMPT_SHELL_KEEP: return S("keep-pipe:");
    case PROMPT_PLUGIN:
        return ed->plugin_prompt_label[0] ? str_from_cstr(ed->plugin_prompt_label) : S("input:");
    }
    return S(":");
}

#define MESSAGES_HINT " (:messages)"

// `text` as it fits in `limit` columns, in scratch. Text that does not fit
// and is kept in `messages` (`kept`) keeps its start and its end, which in
// the messages celix says are what failed and why it failed or what to do,
// and loses its middle to an ellipsis; then comes MESSAGES_HINT, which says
// where it can be read whole. The start runs to the first ": " or "; " if
// that takes no more than half the room, else a third of it. Other text,
// and any text in a row too narrow for the hint, loses its end.
static Status fit_message(Editor *ed, Str text, i32 limit, bool kept, Str *out) {
    bool wide = ed->ambiguous_wide;
    i32 hint = (i32)(sizeof MESSAGES_HINT - 1), room = limit - hint - 1, head = room / 3;
    Str start;
    StrBuf cut;
    isize i;
    *out = (Str){0};
    if (grapheme_str_width(text, wide) <= limit) {
        *out = text;
        return CX_OK;
    }
    strbuf_init(&cut, ed->scratch);
    if (!kept || limit < 2 * hint) {
        TRY(strbuf_append(&cut, grapheme_fit_head(text, limit > 0 ? limit - 1 : 0, wide)));
        TRY(strbuf_append(&cut, S(ELLIPSIS)));
        *out = strbuf_str(&cut);
        return CX_OK;
    }
    for (i = 0; i + 1 < text.len; i++) {
        if ((text.ptr[i] == ':' || text.ptr[i] == ';') && text.ptr[i + 1] == ' ') {
            isize upto = grapheme_str_width((Str){text.ptr, i + 2}, wide);
            if (upto <= room / 2) head = (i32)upto;
            break;
        }
    }
    start = grapheme_fit_head(text, head, wide);
    TRY(strbuf_append(&cut, start));
    TRY(strbuf_append(&cut, S(ELLIPSIS)));
    TRY(strbuf_append(&cut, grapheme_fit_tail(text, room - grapheme_str_width(start, wide), wide)));
    TRY(strbuf_append(&cut, S(MESSAGES_HINT)));
    *out = strbuf_str(&cut);
    return CX_OK;
}

// The bottom row: the command line while one is being typed, with the
// terminal's cursor, otherwise the message. A screen too short for status
// lines has the row for the command line only.
static Status render_bottom(Editor *ed, Grid *g, LayerFrame *f) {
    Str message = {(const u8 *)ed->message, (isize)strlen(ed->message)};
    Style style = ed->message_level == MESSAGE_ERROR     ? ed->theme.message_error
                  : ed->message_level == MESSAGE_WARNING ? ed->theme.message_warning
                                                         : ed->theme.message;
    bool kept = message.len > 0;
    i32 label = 0, room, note, y = ed->height - 1;
    isize column;
    if (ed->height <= 2 && ed->mode != MODE_PROMPT) return CX_OK;
    grid_fill(g, 0, y, ed->width, 1, ed->theme.message);
    if (ed->mode != MODE_PROMPT && message.len == 0 && command_awaits_flash(ed)) {
        StrBuf line;
        strbuf_init(&line, ed->scratch);
        if (ed->flash_query_len == 0) {
            TRY(strbuf_append(&line, S("flash:")));
            style = ed->theme.message;
        } else if (ed->flash_nearest >= 0) {
            TRY(strbuf_appendf(&line, "flash: %.*s", (int)ed->flash_query_len,
                               (const char *)ed->flash_query));
            style = ed->theme.message;
        } else {
            TRY(strbuf_appendf(&line, "flash: %.*s (no match)", (int)ed->flash_query_len,
                               (const char *)ed->flash_query));
            style = ed->theme.message_error;
        }
        message = strbuf_str(&line);
    } else if (ed->mode != MODE_PROMPT && message.len == 0) {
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
            if (said->related_count > 0) {
                TRY(strbuf_appendf(&line, " (+%d related)", (int)said->related_count));
            }
            message = strbuf_str(&line);
            style = ed->theme.diagnostic[said->severity];
        } else if (oil_is_buffer(ed->buffer)) {
            return oil_render_bottom(ed, g, y);
        }
    }
    TRY(fit_message(ed, message, ed->mode == MODE_PROMPT ? ed->width / 2 : ed->width, kept,
                    &message));
    if (ed->mode != MODE_PROMPT) return grid_put_text(g, 0, y, message, style, NULL);

    TRY(grid_put_text(g, 0, y, prompt_label(ed), ed->theme.message, &label));
    room = label < ed->width ? ed->width - label : 1;
    note = (i32)grapheme_str_width(message, ed->ambiguous_wide);
    if (note > 0) room = room > note + 1 ? room - note - 1 : 1;
    column = line_edit_fit(&ed->prompt, room, ed->ambiguous_wide);
    TRY(grid_put_text_within(
        g, label, y, room,
        (Str){ed->prompt.buf + ed->prompt.scroll, ed->prompt.len - ed->prompt.scroll},
        ed->theme.message, NULL));
    f->cursor = (ViewCursor){
        label + (i32)column < ed->width ? label + (i32)column : ed->width - 1, y, true};
    return grid_put_text(g, ed->width - note, y, message, style, NULL);
}

// The notifications, one row each from the top of the windows down, against
// the right edge, as many as there are rows for; each cut to three quarters
// of the screen's width.
static Status render_notifications(Editor *ed, Grid *g, LayerFrame *f) {
    i32 top = editor_view_top(ed), limit = ed->width - ed->width / 4, i;
    (void)f;
    if (limit < 3) return CX_OK;
    for (i = 0; i < ed->notification_count && i < editor_view_height(ed); i++) {
        const EditorMessage *m = &ed->notifications[i].message;
        Str text = str_from_cstr(m->text);
        Style style = style_over(ed->theme.popup, m->level == MESSAGE_ERROR ? ed->theme.message_error
                                                  : m->level == MESSAGE_WARNING
                                                      ? ed->theme.message_warning
                                                      : ed->theme.message);
        isize wanted = grapheme_str_width(text, ed->ambiguous_wide) + 2;
        i32 width = (i32)num_min(wanted, limit);
        TRY(fit_message(ed, text, limit - 2, true, &text));
        grid_fill(g, ed->width - width, top + i, width, 1, style);
        TRY(grid_put_text(g, ed->width - width + 1, top + i, text, style, NULL));
    }
    return CX_OK;
}

// The most rows of matching commands shown per column in the ":" hint box.
#define COMMAND_HINT_ROWS_MAX 14

typedef enum CommandHintRank {
    COMMAND_HINT_EXACT,
    COMMAND_HINT_NAME_PREFIX,
    COMMAND_HINT_ALIAS_PREFIX,
    COMMAND_HINT_NAME_CONTAINS,
    COMMAND_HINT_ALIAS_CONTAINS,
    COMMAND_HINT_NONE
} CommandHintRank;

typedef struct CommandHint {
    CommandHintRank rank;
    Str name; // for ordering within a rank
    Str key;  // what is drawn in the left column
    Str doc;
} CommandHint;

static CommandHintRank match_command_word(Str candidate, Str word, bool is_alias) {
    isize pos;
    if (word.len == 0) return COMMAND_HINT_EXACT;
    pos = str_find_ascii_case(candidate, word);
    if (pos < 0) return COMMAND_HINT_NONE;
    if (pos == 0 && candidate.len == word.len) return COMMAND_HINT_EXACT;
    if (pos == 0) return is_alias ? COMMAND_HINT_ALIAS_PREFIX : COMMAND_HINT_NAME_PREFIX;
    return is_alias ? COMMAND_HINT_ALIAS_CONTAINS : COMMAND_HINT_NAME_CONTAINS;
}

static int compare_command_hints(const void *a, const void *b, void *ctx) {
    const CommandHint *x = a, *y = b;
    (void)ctx;
    if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
    return str_compare(x->name, y->name);
}

// While a typed command line is being written: while the command name is
// still being typed, a hint box against the bottom right shows every typed
// or registered command whose name or alias contains it (all commands when
// nothing has been typed yet), exact and prefix matches first. Once a space
// follows the command name, the box narrows to that command's own doc line.
static Status render_command_hints(Editor *ed, Grid *g, LayerFrame *f) {
    Str line = line_edit_text(&ed->prompt), word;
    isize at = 0, i;
    i32 view_top = editor_view_top(ed), view_height = editor_view_height(ed);
    i32 box_height, box_top;
    ARRAY_OF(CommandHint) hints = {0};
    InfoRow *rows;
    StrBuf title;

    (void)f;
    if (ed->mode != MODE_PROMPT || ed->prompt_kind != PROMPT_COMMAND) return CX_OK;
    if (command_awaits_register(ed) || ed->key_state != 0) return CX_OK;
    word = str_next_word(line, &at);
    // Past the first word: show only the doc of the command being given arguments.
    if (word.len > 0 && at < line.len && ed->prompt.cursor > at) {
        Str name;
        InfoRow row;
        isize index = command_typed_lookup(ed, word);
        if (index >= 0) {
            CommandInfo info = command_info(ed, index);
            name = str_from_cstr(info.name);
            row = (InfoRow){S(""), str_from_cstr(info.doc)};
        } else {
            const TypedCommand *c;
            index = typed_command_find(word);
            if (index < 0) return CX_OK;
            c = typed_command_at(index);
            name = str_from_cstr(c->name);
            row = (InfoRow){str_from_cstr(c->aliases), str_from_cstr(c->doc)};
        }
        return info_box_render(name, &row, 1, &ed->theme, ed->scratch, g, 0, view_top, ed->width,
                               view_height);
    }
    TRY(ARRAY_RESERVE(ed->scratch, &hints, typed_command_count() + 16));
    for (i = 0; i < typed_command_count(); i++) {
        const TypedCommand *c = typed_command_at(i);
        Str name = str_from_cstr(c->name);
        bool name_live = command_typed_lookup(ed, name) < 0;
        CommandHintRank rank = name_live ? match_command_word(name, word, false)
                                         : COMMAND_HINT_NONE;
        CommandHintRank alias_rank = COMMAND_HINT_NONE;
        Str aliases = str_from_cstr(c->aliases), alias, first_alias = {0}, matched_alias = {0};
        isize pos = 0;
        CommandHint hint;

        while ((alias = str_next_word(aliases, &pos)).len > 0) {
            CommandHintRank r;
            if (command_typed_lookup(ed, alias) >= 0) continue;
            if (first_alias.len == 0) first_alias = alias;
            r = match_command_word(alias, word, true);
            if (r < alias_rank) {
                alias_rank = r;
                matched_alias = alias;
            }
        }
        if (alias_rank < rank) rank = alias_rank;
        if (rank == COMMAND_HINT_NONE) continue;
        hint.rank = rank;
        hint.doc = str_from_cstr(c->doc);
        if (name_live) {
            Str shown_alias = matched_alias.len > 0 ? matched_alias : first_alias;
            hint.name = name;
            if (shown_alias.len > 0) {
                StrBuf key;
                strbuf_init(&key, ed->scratch);
                TRY(strbuf_appendf(&key, "%.*s (%.*s)", (int)name.len, (const char *)name.ptr,
                                   (int)shown_alias.len, (const char *)shown_alias.ptr));
                hint.key = strbuf_str(&key);
            } else {
                hint.key = name;
            }
        } else {
            hint.name = matched_alias;
            hint.key = matched_alias;
        }
        TRY(ARRAY_PUSH(ed->scratch, &hints, &hint));
    }
    for (i = 0; i < command_id_count(ed); i++) {
        CommandInfo info = command_info(ed, i);
        Str name;
        CommandHintRank rank;
        CommandHint hint;
        if (!info.registered || !info.available) continue;
        name = str_from_cstr(info.name);
        rank = match_command_word(name, word, false);
        if (rank == COMMAND_HINT_NONE) continue;
        hint = (CommandHint){rank, name, name, str_from_cstr(info.doc)};
        TRY(ARRAY_PUSH(ed->scratch, &hints, &hint));
    }
    if (hints.len == 0) return CX_OK;
    sort_array(hints.items, hints.len, sizeof hints.items[0], compare_command_hints, NULL);
    rows = ARENA_ARRAY(ed->scratch, InfoRow, hints.len);
    if (!rows) return CX_ERR_OOM;
    for (i = 0; i < hints.len; i++) rows[i] = (InfoRow){hints.items[i].key, hints.items[i].doc};

    strbuf_init(&title, ed->scratch);
    if (word.len == 0) {
        TRY(strbuf_append(&title, S(": commands")));
    } else {
        TRY(strbuf_append_byte(&title, ':'));
        TRY(strbuf_append(&title, word));
    }
    box_height = (i32)num_min(view_height, COMMAND_HINT_ROWS_MAX + 2);
    box_top = view_top + view_height - box_height;
    return info_box_render(strbuf_str(&title), rows, hints.len, &ed->theme, ed->scratch, g, 0,
                           box_top, ed->width, box_height);
}

static bool prompt_missing_grammar(Editor *ed, Document *d);

void editor_attach_loop(Editor *ed, Loop *loop, EditorWakeFn wake, void *user) {
    i32 i;
    ed->loop = loop;
    ed->wake = wake;
    ed->wake_user = user;
    ed->disk_watch_on = true;
    auto_save_update(ed);
    disk_watch_sync(ed);
    // The notifications made before the first frame have their time from now.
    for (i = 0; i < ed->notification_count; i++) {
        ed->notifications[i].until_ms = loop_now_ms(loop) + (u64)ed->notification_timeout_ms;
    }
    if (ed->notification_count > 0) arm_notifications(ed);
    file_load_resume(ed);
    {
        LayoutRect rects[LAYOUT_NODES_MAX];
        editor_place_windows(ed, rects);
        for (i = 0; i < LAYOUT_NODES_MAX; i++) {
            Window *w = ed->windows[i];
            if (!w || rects[i].width == 0 || !w->buffer) continue;
            if (w->buffer->doc.load != NULL || w->buffer->doc.text.len >= SYNTAX_WINDOW_BYTES) {
                editor_refresh_syntax(ed, &w->buffer->doc);
            }
        }
    }
    undo_log_attach_waiting(ed);
    if (prompt_missing_grammar(ed, ed->doc)) editor_wake(ed);
}

static void health_job_work(Job *job, void *user) {
    EditorHealthJob *j = user;
    if (job_is_cancelled(job)) return;
    j->status = health_probe(&j->health, &j->perm, &j->scratch);
}

static void release_health_job(EditorHealthJob *j) {
    Arena perm = j->perm;
    arena_destroy(&j->scratch);
    arena_destroy(&perm);
}

static void health_job_done(void *user, bool cancelled) {
    EditorHealthJob *j = user;
    Editor *ed = j->ed;
    if (ed) {
        ed->health_job = NULL;
        if (!cancelled) {
            Status st = j->status;
            if (st == CX_OK && !ed->health_probed) {
                st = health_copy(&ed->health, &j->health, ed->perm);
                if (st == CX_OK) ed->health_probed = true;
            }
            if (st == CX_OK && !ed->clipboard.probed) {
                if (ed->health_probed) {
                    ed->clipboard = ed->health.clipboard_tools;
                } else {
                    st = clipboard_copy(&ed->clipboard, &j->health.clipboard_tools, ed->perm);
                }
            }
            if (st != CX_OK) {
                log_write(&ed->log, LOG_WARN, "tools not probed: %s", status_name(st));
            }
        }
    }
    release_health_job(j);
}

Status editor_probe_health(Editor *ed) {
    if (ed->health_probed) return CX_OK;
    if (ed->health_job) job_cancel(ed->health_job->job);
    TRY(health_probe(&ed->health, ed->perm, ed->scratch));
    if (!ed->clipboard.probed) ed->clipboard = ed->health.clipboard_tools;
    ed->health_probed = true;
    return CX_OK;
}

Status editor_probe_health_soon(Editor *ed) {
    Arena perm;
    EditorHealthJob *j;
    Status st;
    if (ed->health_probed || ed->health_job) return CX_OK;
    if (!ed->loop) return editor_probe_health(ed);
    TRY(arena_init(&perm, MB(1)));
    j = ARENA_NEW(&perm, EditorHealthJob);
    if (!j) {
        arena_destroy(&perm);
        return CX_ERR_OOM;
    }
    j->perm = perm;
    st = arena_init(&j->scratch, MB(4));
    if (st != CX_OK) {
        arena_destroy(&perm);
        return st;
    }
    j->ed = ed;
    st = job_start(ed->loop, health_job_work, health_job_done, j, &j->job, NULL);
    if (st != CX_OK) {
        release_health_job(j);
        return st;
    }
    ed->health_job = j;
    return CX_OK;
}

void editor_focus_gained(Editor *ed) {
    Status st;
    ed->focus_events_seen = true;
    disk_watch_check_all(ed);
    explorer_focus_gained(ed);
    oil_focus_gained(ed);
    st = vcs_refresh_branch(ed);
    if (st != CX_OK) editor_message(ed, true, "Branch not read: %s", status_name(st));
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_FOCUS_GAINED});
}

bool editor_focus_lost(Editor *ed) {
    bool saved = auto_save_focus_lost(ed);
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_FOCUS_LOST});
    return saved;
}

void editor_wake(Editor *ed) {
    if (ed->wake) ed->wake(ed->wake_user);
}

Status editor_add_runtime_dir(Editor *ed, Str dir) {
    TRY(languages_add_runtime_dir(&ed->languages, dir));
    ed->languages_report = (LanguagesFileReport){0};
    return languages_file_load(&ed->languages, ed->scratch, &ed->languages_report);
}

Status editor_runtime_dirs(Arena *a, Str out[EDITOR_RUNTIME_DIRS], isize *out_count) {
    Str dir, exe;
    isize count = 0;
    Status st;
    *out_count = 0;
    // Each of these may simply not be there to ask about.
    if (os_env_get(a, S("CELIX_RUNTIME"), &dir) == CX_OK) out[count++] = dir;
    st = std_dir_get(a, STD_DIR_CONFIG, &dir);
    if (st == CX_OK) {
        st = path_join(a, dir, S("runtime"), &out[count++]);
    } else if (st == CX_ERR_NOT_FOUND) {
        st = CX_OK;
    }
    if (st == CX_OK && os_exe_path(a, &exe) == CX_OK) {
        st = path_join(a, path_dir(exe), S("runtime"), &out[count++]);
    }
    if (st == CX_OK) *out_count = count;
    return st;
}

Status editor_doc_path(Arena *a, Str name, Str *out) {
    static const char *const PLACES[] = {"docs", "../../share/doc/celix", "../../docs"};
    Str exe, dir, path;
    usize i;
    *out = (Str){0};
    TRY(os_exe_path(a, &exe));
    for (i = 0; i < ARRAY_COUNT(PLACES); i++) {
        TRY(path_join(a, path_dir(exe), str_from_cstr(PLACES[i]), &dir));
        TRY(path_join(a, dir, name, &path));
        TRY(path_normalize(a, path, &path));
        if (file_exists(a, path)) {
            *out = path;
            return CX_OK;
        }
    }
    return CX_ERR_NOT_FOUND;
}

Status editor_find_runtime(Editor *ed) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str dirs[EDITOR_RUNTIME_DIRS];
    isize count = 0, i;
    Status st = editor_runtime_dirs(ed->scratch, dirs, &count);
    for (i = 0; st == CX_OK && i < count; i++) {
        st = languages_add_runtime_dir(&ed->languages, dirs[i]);
    }
    if (st == CX_OK && count > 0) {
        ed->languages_report = (LanguagesFileReport){0};
        st = languages_file_load(&ed->languages, ed->scratch, &ed->languages_report);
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

Status editor_log_path(Editor *ed, Str *out) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str dir;
    Status st = CX_OK;
    if (ed->log_path.len == 0) {
        st = std_dir_get(ed->scratch, STD_DIR_LOG, &dir);
        if (st == CX_OK) st = path_join(ed->perm, dir, S("celix.log"), &ed->log_path);
    }
    arena_rewind(mark);
    *out = st == CX_OK ? ed->log_path : (Str){0};
    return st;
}

void editor_log_flush(Editor *ed) {
    Err err = {0};
    Str path = {0}, dir;
    Status st = CX_OK;
    if (ed->log.len == 0) return;
    if (!ed->log_file.open) {
        st = editor_log_path(ed, &path);
        if (st != CX_OK) st = ERR(&err, st, "the system gives no place for it");
        dir = path_dir(path);
        if (st == CX_OK && dir.len > 0) {
            st = dir_create_all(ed->scratch, dir);
            if (st != CX_OK) {
                st = ERR(&err, st, "cannot make '%.*s': %s", (int)dir.len, (const char *)dir.ptr,
                         status_name(st));
            }
        }
        if (st == CX_OK) st = file_open(ed->scratch, path, FILE_APPEND, &ed->log_file, &err);
    }
    if (st == CX_OK) {
        st = file_write(&ed->log_file, (Str){ed->log.buf, ed->log.len});
        if (st != CX_OK) {
            st = ERR(&err, st, "cannot write '%.*s': %s", (int)ed->log_path.len,
                     (const char *)ed->log_path.ptr, status_name(st));
        }
    }
    if (st != CX_OK) {
        editor_message(ed, true, "The log is off: %s", err.msg);
        ed->log.level = LOG_OFF;
        file_close(&ed->log_file);
    }
    log_clear(&ed->log);
}

static void refresh_picker(Editor *ed) {
    Status st;
    global_search_follow(ed);
    st = match_picker(ed);
    if (st != CX_OK) editor_message(ed, true, "picker: %s", status_name(st));
}

static bool document_uses_windowed_syntax(const Document *d) {
    return d->load != NULL || d->text.len >= SYNTAX_WINDOW_BYTES;
}

static void detect_document_language(Editor *ed, Document *d) {
    const Language *before;
    isize i;
    if (ed->languages.runtime_dir_count == 0) return;
    if (d->load && d->text.len == 0) return;
    before = d->syntax.language;
    document_set_language(d, d->language_chosen ? d->language_chosen
                                                : document_detect_language(d, &ed->languages));
    for (i = 0; d->syntax.language && d->syntax.language != before && i < ed->buffer_count; i++) {
        if (&ed->buffers[i]->doc != d) continue;
        editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_FILE_TYPE,
                                       .buffer = ed->buffers[i]->id});
    }
}

static void focus_document_syntax(const Editor *ed, Document *d) {
    SyntaxSpan spans[SYNTAX_FOCUS_MAX];
    isize count = 0, i;
    Range primary;
    isize pos;

    if (!document_uses_windowed_syntax(d)) {
        syntax_focus(&d->syntax, NULL, 0);
        return;
    }
    primary = selection_primary(&d->selection);
    pos = num_clamp(primary.head, 0, d->text.len);
    spans[count++] = (SyntaxSpan){pos, pos};
    for (i = 0; i < LAYOUT_NODES_MAX && count < SYNTAX_FOCUS_MAX; i++) {
        const Window *w = ed->windows[i];
        isize top_line, end_line, from, to;
        if (!w || !w->buffer || &w->buffer->doc != d) continue;
        top_line = num_clamp(w->view.top_line, 0, d->text.newlines);
        end_line = num_clamp(top_line + ed->height + 2, 0, d->text.newlines);
        from = rope_line_to_byte(d->text, top_line);
        to = end_line < d->text.newlines ? rope_line_to_byte(d->text, end_line) : d->text.len;
        spans[count++] = (SyntaxSpan){from, num_max(from, to)};
    }
    syntax_focus(&d->syntax, spans, count);
}

static Status update_syntax(Editor *ed, Document *d, bool wait_window, Err *err) {
    SyntaxBackground background = {ed->loop, on_background_done, ed};
    i64 budget;
    if (ed->languages.runtime_dir_count == 0 || (d->load && d->text.len == 0)) return CX_OK;
    detect_document_language(ed, d);
    if (ed->syntax_held) return CX_OK;
    if (!ed->loop && document_uses_windowed_syntax(d)) return CX_OK;
    focus_document_syntax(ed, d);
    budget = ed->loop ? (document_uses_windowed_syntax(d) && !wait_window &&
                                 syntax_needs_fresh_window(&d->syntax, d->text.len)
                             ? 0
                             : ed->parse_budget_ms)
                      : PARSE_BUDGET_ALONE_MS;
    return syntax_update(&d->syntax, &ed->languages, ed->scratch, d->text, budget,
                         ed->loop ? &background : NULL, err);
}

Status editor_update_syntax(Editor *ed, Document *d, Err *err) {
    return update_syntax(ed, d, false, err);
}

#define GRAMMAR_PROMPT_MARKER "no-grammar-prompt"

Status editor_grammar_prompt_keep(Editor *ed) {
    return std_dir_get(ed->perm, STD_DIR_STATE, &ed->grammar_prompt_dir);
}

void editor_set_grammar_prompt(Editor *ed, bool enabled) {
    ed->grammar_prompt = enabled;
    ed->grammar_prompt_configured = true;
    ed->grammar_prompt_checked = true;
    if (enabled && ed->loop && ed->grammar_prompt_dir.len > 0) {
        ArenaMark mark = arena_mark(ed->scratch);
        Str path = {0};
        if (path_join(ed->scratch, ed->grammar_prompt_dir, S(GRAMMAR_PROMPT_MARKER), &path) ==
            CX_OK) {
            Status ignored = file_remove(ed->scratch, path);
            (void)ignored; // absent when never dismissed
        }
        arena_rewind(mark);
    }
}

Status editor_dismiss_grammar_prompt(Editor *ed) {
    ed->grammar_prompt = false;
    ed->grammar_prompt_configured = true;
    ed->grammar_prompt_checked = true;
    if (ed->grammar_prompt_dir.len > 0) {
        ArenaMark mark = arena_mark(ed->scratch);
        Str path = {0};
        Status st = dir_create_all(ed->scratch, ed->grammar_prompt_dir);
        if (st == CX_OK) {
            st = path_join(ed->scratch, ed->grammar_prompt_dir, S(GRAMMAR_PROMPT_MARKER), &path);
        }
        if (st == CX_OK) {
            Err ignored = {0};
            st = file_write_replacing(ed->scratch, path, S("1\n"), &ignored);
        }
        if (st != CX_OK) {
            log_write(&ed->log, LOG_WARN, "grammar prompt choice not saved: %s", status_name(st));
        }
        arena_rewind(mark);
    }
    editor_message(ed, false,
                   "Grammar install prompts off (:set grammar-prompt true to turn back on)");
    return CX_OK;
}

static bool grammar_prompt_allowed(Editor *ed) {
    if (!ed->grammar_prompt) return false;
    if (!ed->grammar_prompt_configured && !ed->grammar_prompt_checked &&
        ed->grammar_prompt_dir.len > 0) {
        ArenaMark mark = arena_mark(ed->scratch);
        Str path = {0};
        ed->grammar_prompt_checked = true;
        if (path_join(ed->scratch, ed->grammar_prompt_dir, S(GRAMMAR_PROMPT_MARKER), &path) ==
                CX_OK &&
            file_exists(ed->scratch, path)) {
            ed->grammar_prompt = false;
        }
        arena_rewind(mark);
    }
    return ed->grammar_prompt;
}

static bool prompt_missing_grammar(Editor *ed, Document *d) {
    Language *lang = d ? d->syntax.language : NULL;
    ArenaMark mark;
    StrBuf question, install;
    PopupAnswer answers[3];
    Status st;
    if (!ed->loop || !lang || lang->state != LANGUAGE_MISSING ||
        (!lang->source[0] && !lang->path[0])) {
        return false;
    }
    if (d != ed->doc || ed->mode != MODE_NORMAL || ed->dialog.box.shown ||
        ed->grammar_install.running || editor_install_dir(ed).len == 0) {
        return false;
    }
    if (!grammar_prompt_allowed(ed)) return false;
    if (!language_note_prompted(lang)) return false;
    (void)language_note_missing(lang);
    mark = arena_mark(ed->scratch);
    strbuf_init(&question, ed->scratch);
    strbuf_init(&install, ed->scratch);
    st = strbuf_appendf(&question,
                        "No grammar for %s is installed.\n"
                        "Install it now? (needs git and a compiler)",
                        lang->name);
    if (st == CX_OK) st = strbuf_appendf(&install, "grammar-install %s", lang->name);
    answers[0] = (PopupAnswer){S("Yes"), strbuf_str(&install)};
    answers[1] = (PopupAnswer){S("No"), (Str){0}};
    answers[2] = (PopupAnswer){S("No (don't ask again)"), S("grammar-prompt-dismiss")};
    if (st == CX_OK) st = popup_ask_choices(ed, strbuf_str(&question), answers, 3, 1);
    arena_rewind(mark);
    if (st != CX_OK) {
        editor_message_at(ed, MESSAGE_WARNING,
                          "No grammar for %s is installed: :grammar-install %s", lang->name,
                          lang->name);
        return false;
    }
    return true;
}

static void refresh_syntax(Editor *ed, Document *d, bool wait_window) {
    Err err = {0};
    Status st = update_syntax(ed, d, wait_window, &err);
    const char *problems =
        st == CX_OK && d->syntax.language ? language_note_problems(d->syntax.language) : NULL;
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    } else if (problems) {
        editor_message_at(ed, MESSAGE_WARNING, "%s: some of its queries are not used: %s",
                          d->syntax.language->name, problems);
    } else if (prompt_missing_grammar(ed, d)) {
        return;
    } else if (d->syntax.language &&
               (d->syntax.language->source[0] || d->syntax.language->path[0]) &&
               language_note_missing(d->syntax.language) && ed->message[0] == 0) {
        // A language the editor knows and has no grammar for, whose list
        // entry says where one is to be had: say once how to get it, and
        // not over something else being said.
        const char *name = d->syntax.language->name;
        editor_message_at(ed, MESSAGE_WARNING, "No grammar for %s is installed: :grammar-install %s",
                          name, name);
    }
}

void editor_refresh_syntax(Editor *ed, Document *d) {
    refresh_syntax(ed, d, false);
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
    if (language->state == LANGUAGE_LOADING) {
        editor_message(ed, false, "%s: its grammar is being loaded", language->name);
        return CX_OK;
    }
    // The directory the runtime directory goes in may not be there yet
    // (nothing has been configured): that one level is made too.
    parent = path_dir(dir);
    st = parent.len > 0 ? dir_create(ed->scratch, parent) : CX_OK;
    if (st != CX_OK && st != CX_ERR_EXISTS && !dir_exists(ed->scratch, parent)) {
        editor_message(ed, true, "cannot make '%.*s': %s", (int)parent.len,
                       (const char *)parent.ptr, status_name(st));
        return CX_OK;
    }
    st = grammar_install_start(&ed->grammar_install, ed->loop, &ed->languages, language, dir,
                               (Str){0}, GRAMMAR_FETCH | GRAMMAR_BUILD, on_grammar_installed, ed);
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
    const Syntax *s = &ed->doc->syntax;
    refresh_syntax(ed, ed->doc, true);
    if (syntax_is_current(s)) return true;
    // Whatever went wrong in getting one has just been said, and says more.
    if (ed->message[0]) return false;
    if (syntax_is_parsing(s)) {
        editor_message(ed, true, "This file is still being parsed");
    } else if (s->language && s->language->state == LANGUAGE_LOADING) {
        editor_message(ed, true, "The %s grammar is still being loaded", s->language->name);
    } else {
        editor_message(ed, true, "There is no syntax tree for this file");
    }
    return false;
}

// Draws every window shown into its place (editor_place_windows): its text,
// its status line below unless the screen is too short for status lines, and
// a separator column between windows side by side. The window being edited
// draws its cursors as the mode has them; the others draw every cursor as
// selected text and no cursor line, so that one place only looks like where
// keys go. Each window is first scrolled to its primary cursor, and the cell
// of the one being edited goes in `f->primary`.
static Status render_windows(Editor *ed, Grid *g, LayerFrame *f) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    bool fits = editor_place_windows(ed, rects), block = mode_has_block_cursor(ed);
    bool flashing = command_awaits_flash(ed);
    i32 status_rows = ed->height > 2 ? 1 : 0;
    ViewOptions options = {editor_columns(ed), false, !block, ed->cursorline, ed->rulers,
                           ed->ruler_count, NULL,           ed->whitespace, 0, ed->soft_wrap,
                           NULL,           0,               ed->cursorcolumn, ed->rainbow_brackets,
                           flashing};
    bool terminal_cursor = ed->mode == MODE_INSERT || (ed->mode <= MODE_SELECT &&
                                                       editor_cursor_shape(ed) != CURSOR_BLOCK);
    Theme theme = ed->theme, others = ed->theme;
    Regex flash_re = {0};
    Status highlight = flashing ? CX_OK : search_shown_pattern(ed, &options.search);
    Status st = CX_OK;
    isize i;

    if (text_mode(ed) == MODE_SELECT) theme.cursor = theme.cursor_select;
    if (terminal_cursor && text_mode(ed) != MODE_INSERT) theme.cursor = theme.selection;
    others.cursor = others.selection;
    others.cursor_secondary = others.selection;
    if (highlight != CX_OK && ed->message[0] == 0) {
        editor_message(ed, true, "Search matches not shown: %s", status_name(highlight));
    }
    // Before scrolling: whether a window has the diff column decides how
    // wide its text is.
    vcs_diff_sync(ed);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        Range primary;
        if (!w || rects[i].width == 0) continue;
        primary = selection_primary(window_selection(w));
        detect_document_language(ed, &w->buffer->doc);
        view_scroll_to(&w->view, &w->buffer->doc,
                       w == ed->window && !block ? primary.head
                                                 : cursor_pos(w->buffer->doc.text, primary),
                       rects[i].width, rects[i].height - status_rows,
                       document_columns(ed, &w->buffer->doc), ed->scrolloff, ed->soft_wrap);
        editor_refresh_syntax(ed, &w->buffer->doc);
    }
    // Before drawing: the server hears of the latest change as soon as
    // it is on screen, and a document just shown is opened in it.
    language_servers_sync(ed);

    if (flashing) {
        st = command_flash_prepare(ed, &flash_re);
        if (st != CX_OK) goto done;
    }

    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        bool focused = w == ed->window;
        LayoutRect r = rects[i];
        ViewOptions o = options;
        ViewCursor text_cursor;
        if (!w || r.width == 0) continue;
        o.insert_mode = focused && !block;
        o.absolute_numbers = !focused || text_mode(ed) == MODE_INSERT;
        o.cursorline = focused && ed->cursorline;
        o.cursorcolumn = focused && ed->cursorcolumn;
        o.cols = document_columns(ed, &w->buffer->doc);
        if (ed->indent_guides) o.indent_guides = document_indent_width(ed, &w->buffer->doc);
        if (focused && flashing) {
            o.search = flash_re.code ? &flash_re : NULL;
            o.labels = ed->jump_labels;
            o.label_count = ed->jump_label_count;
        } else if (focused && command_awaits_jump_label(ed)) {
            o.labels = ed->jump_labels;
            o.label_count = ed->jump_label_count;
        }
        st = view_render(&w->view, &w->buffer->doc, window_selection(w), focused ? &theme : &others,
                         ed->scratch, o, g, r.x, r.y, r.width, r.height - status_rows,
                         &text_cursor, &highlight);
        if (st != CX_OK) goto done;
        if (highlight != CX_OK && ed->message[0] == 0) {
            editor_message_at(ed, MESSAGE_WARNING, "Text shown without colour: %s",
                              status_name(highlight));
        }
        // The terminal's own cursor is drawn where the mode's shape asks
        // for it (a bar in insert mode by default), and on the command line
        // while typing there.
        if (focused && terminal_cursor) f->cursor = text_cursor;
        if (focused) f->primary = text_cursor;
        if (status_rows > 0) {
            st = render_status(ed, g, w, r.x, r.y + r.height - 1, r.width);
            if (st != CX_OK) goto done;
        }
    }

    for (i = 0; fits && i < LAYOUT_NODES_MAX; i++) {
        i32 child, y;
        if (ed->layout.nodes[i].kind != LAYOUT_ROW) continue;
        for (child = ed->layout.nodes[i].first; ed->layout.nodes[child].next >= 0;
             child = ed->layout.nodes[child].next) {
            for (y = rects[i].y; y < rects[i].y + rects[i].height; y++) {
                st = grid_put_cluster(g, rects[child].x + rects[child].width, y,
                                      grid_line(g, GRID_LINE_VERTICAL), 1, ed->theme.status);
                if (st != CX_OK) goto done;
            }
        }
    }
done:
    regex_destroy(&flash_re);
    return st;
}

// The picker, in picker mode, with its query and the terminal's cursor: over
// the text, leaving a margin where there is room for one; the preview, where
// there is room for it, takes the right half.
static Status render_picker(Editor *ed, Grid *g, LayerFrame *f) {
    i32 view_top = editor_view_top(ed), view_height = editor_view_height(ed);
    i32 margin_x = ed->width >= 60 ? 4 : 0, margin_y = view_height >= 12 ? 1 : 0;
    i32 width = ed->width - 2 * margin_x, list_width = width;
    if (ed->mode != MODE_PICKER) return CX_OK;
    refresh_picker(ed);
    if (ed->preview.enabled && ed->picker.place && width >= PREVIEW_MIN_WIDTH) {
        list_width = width / 2;
        TRY(preview_render(ed, g, margin_x + list_width, view_top + margin_y, width - list_width,
                           view_height - 2 * margin_y));
    }
    return picker_render(&ed->picker, &ed->theme, ed->scratch, g, margin_x, view_top + margin_y,
                         list_width, view_height - 2 * margin_y, &f->cursor);
}

// A layer of the screen: what it draws, if anything, and the keys it takes,
// if any (the key entries are with layer_keymap_take).
typedef struct EditorLayer {
    Status (*draw)(Editor *ed, Grid *g, LayerFrame *f);
    bool (*key)(Editor *ed, Key key);
} EditorLayer;

// The layers, from the bottom up. Each one draws, if it is up, over those
// below it. A key is offered to them from the top down, and the first that
// takes it has it: that is the focus. Most take keys only while they are up
// and in the modes they are drawn in; the text, at the bottom, takes every
// key by the keymap of the mode, and so has the picker's and the command
// line's, which are modes.
static Status ext_ui_render(Editor *ed, Grid *g, LayerFrame *f) {
    return ed->ext_ui_draw ? ed->ext_ui_draw(ed, g, f, ed->ext_ui_user) : CX_OK;
}

static bool ext_ui_take_key(Editor *ed, Key key) {
    return ed->ext_ui_key && ed->ext_ui_key(ed, key, ed->ext_ui_user);
}

static const EditorLayer LAYERS[] = {
    {render_windows, mode_key},         // the windows and their status lines
    {explorer_render, NULL},            // the panel at the left
    {ext_ui_render, NULL},              // plugin panels and floats
    {NULL, snippet_key},                // a snippet being filled in
    {menu_render, menu_key},            // completions, code actions
    {NULL, shell_key},                  // shell commands running
    {NULL, explorer_key},               // the explorer while it has the focus
    {NULL, oil_key},                    // an oil directory buffer while focused
    {NULL, ext_ui_take_key},            // a focused plugin window
    {popup_render, popup_key},          // the text popup and the signature
    {render_notifications, NULL},       // against the top right
    {render_bufferline, NULL},          // the top row
    {render_bottom, NULL},              // the message, or the command line
    {render_picker, NULL},              // with its preview
    {which_key_render, NULL},           // what the keys that can follow do
    {render_command_hints, NULL},       // matching typed commands and their docs
    {NULL, argument_key},               // a command waiting for its argument key
    {popup_render_dialog, dialog_key},  // a question
};

static void handle_key(Editor *ed, Key key) {
    isize i;
    arena_reset(ed->scratch);
    ed->message[0] = 0;
    key = key_normalize(key);
    for (i = (isize)ARRAY_COUNT(LAYERS) - 1; i >= 0; i--) {
        if (LAYERS[i].key && LAYERS[i].key(ed, key)) {
            global_search_follow(ed);
            return;
        }
    }
}

Status editor_render(Editor *ed, Grid *g, ViewCursor *out_cursor) {
    LayerFrame f = {{0, 0, false}, {0, 0, false}};
    isize i;

    arena_reset(ed->scratch);
    *out_cursor = (ViewCursor){0, 0, false};
    if (g->width != ed->width || g->height != ed->height) return CX_ERR_INVALID_ARG;
    // Start from a clean grid; this also empties its store of long clusters,
    // which would otherwise grow from frame to frame.
    grid_clear(g, ed->theme.text, ed->ambiguous_wide);
    for (i = 0; i < (isize)ARRAY_COUNT(LAYERS); i++) {
        if (LAYERS[i].draw) TRY(LAYERS[i].draw(ed, g, &f));
    }
    *out_cursor = f.cursor;
    return CX_OK;
}
