#include "editor/editor.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/array.h"
#include "core/changeset.h"
#include "core/grapheme.h"
#include "core/input.h"
#include "core/num.h"
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/transaction.h"
#include "core/utf8.h"
#include "editor/command.h"
#include "editor/config.h"
#include "editor/cursor.h"
#include "editor/info_box.h"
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

#define ELLIPSIS "\xE2\x80\xA6"

static void say(Editor *ed, MessageLevel level, const char *fmt, va_list ap) {
    EditorMessage *kept = &ed->messages[ed->messages_said % EDITOR_MESSAGES_KEPT];
    int wanted = vsnprintf(kept->text, sizeof kept->text, fmt, ap);
    usize len, i;

    if (wanted < 0) {
        kept->text[0] = 0;
    } else if ((usize)wanted >= sizeof kept->text) {
        len = sizeof kept->text - sizeof ELLIPSIS;
        while (len > 0 && ((u8)kept->text[len] & 0xC0) == 0x80) len--;
        memcpy(kept->text + len, ELLIPSIS, sizeof ELLIPSIS);
    }
    for (i = 0; kept->text[i]; i++) {
        if ((u8)kept->text[i] < ' ' || kept->text[i] == 0x7F) kept->text[i] = ' ';
    }
    if (i == 0) return;
    kept->level = level;
    ed->messages_said++;
    if (ed->message[0] && level < ed->message_level) return;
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
    return CX_OK;
}

#define DEFAULT_TAB_WIDTH 4
#define DEFAULT_SCROLLOFF 5
#define DEFAULT_ESCAPE_DELAY_MS 25
#define DEFAULT_LANGUAGE_SERVER_TIMEOUT_S 20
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
    ed->tab_width = DEFAULT_TAB_WIDTH;
    ed->indent = 0;
    ed->auto_pairs = true;
    ed->true_color = false;
    ed->mouse = true;
    ed->escape_delay_ms = DEFAULT_ESCAPE_DELAY_MS;
    ed->scrolloff = DEFAULT_SCROLLOFF;
    ed->language_server_timeout_s = DEFAULT_LANGUAGE_SERVER_TIMEOUT_S;
    ed->line_numbers = VIEW_NUMBERS_ABSOLUTE;
    ed->bufferline = EDITOR_BUFFERLINE_MULTIPLE;
    ed->cursor_shapes[MODE_NORMAL] = CURSOR_BLOCK;
    ed->cursor_shapes[MODE_INSERT] = CURSOR_BAR;
    ed->cursor_shapes[MODE_SELECT] = CURSOR_BLOCK;
    ed->cursorline = false;
    ed->search_highlight = true;
    ed->ruler_count = 0;
    ed->whitespace = VIEW_WHITESPACE_NONE;
    ed->indent_guides = false;
    ed->soft_wrap = false;
    ed->format_on_save = false;
    ed->jump_label_alphabet = S(JUMP_LABEL_ALPHABET_DEFAULT);
    ed->file_picker.show_hidden = false;
    ed->preview.enabled = true;
    ed->theme = theme_default();
    which_key_stop(ed);
    ed->which_key = (WhichKey){true, 0, false, NULL, false};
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
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        if (!w) continue;
        jumps_forget_buffer(&w->jumps, b->id);
        if (w->last_buffer == b) w->last_buffer = NULL;
    }
    language_servers_closing(ed, b);
    document_destroy(&b->doc);
    pool_free(&ed->buffer_pool, b);
}

Status editor_init(Editor *ed, Arena *perm, Arena *scratch, Err *err) {
    Status st;
    isize i;
    memset(ed, 0, sizeof *ed);
    ed->perm = perm;
    ed->scratch = scratch;
    ed->theme = theme_default();
    ed->tab_width = DEFAULT_TAB_WIDTH;
    ed->mouse = true;
    ed->scrolloff = DEFAULT_SCROLLOFF;
    ed->language_server_timeout_s = DEFAULT_LANGUAGE_SERVER_TIMEOUT_S;
    ed->line_numbers = VIEW_NUMBERS_ABSOLUTE;
    ed->jump_label_alphabet = S(JUMP_LABEL_ALPHABET_DEFAULT);
    ed->width = 80;
    ed->height = 24;
    ed->shell.timeout_ms = SHELL_TIMEOUT_MS;
    line_edit_init(&ed->prompt, ed->prompt_buf, EDITOR_PROMPT_MAX);
    languages_init(&ed->languages);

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
    isize i;
    // First, so that closing the buffers below tells no server anything.
    language_servers_destroy(ed);
    which_key_stop(ed);
    grammar_install_destroy(&ed->grammar_install);
    global_search_stop(ed);
    shell_destroy(ed);
    file_picker_stop(ed);
    preview_forget(ed);
    stop_picker_timer(ed);
    while (ed->buffer_count > 0) buffer_destroy(ed, ed->buffers[ed->buffer_count - 1]);
    ed->buffer = NULL;
    ed->doc = NULL;
    ed->view = NULL;
    // Parses the documents had going in the background have been told to
    // stop; they are waited for, since what they are using is about to go.
    while (ed->loop && (ed->languages.parses_running > 0 || file_picker_running(ed) > 0 ||
                        preview_running(ed) > 0)) {
        loop_turn(ed->loop);
    }
    file_picker_destroy(ed);
    popup_hide(ed);
    popup_hide_signature(ed);
    menu_destroy(&ed->menu);
    snippet_session_destroy(&ed->snippet);
    preview_destroy(ed);
    languages_destroy(&ed->languages); // after the documents: their trees are made by grammars
    if (ed->ropes.nodes.pool.arena) rope_pool_destroy(&ed->ropes);
    arena_destroy(&ed->rope_arena);
    if (ed->registers.arena[0].base) registers_destroy(&ed->registers);
    arena_destroy(&ed->config_arena);
    arena_destroy(&ed->prompt_arena);
    arena_destroy(&ed->cwd_arena);
    arena_destroy(&ed->complete_arena);
    search_shown_destroy(ed);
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
    ed->buffer = b;
    ed->doc = &b->doc;
    ed->view = &ed->window->view;
    // Whatever was half done belonged to the other buffer.
    ed->next_key = NULL;
    ed->goals_live = false;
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
    isize i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        if (w && w != ed->window && w->buffer == b) TRY(editor_close_window(ed, w));
    }
    if (b == ed->buffer) {
        // Something must take its place before it goes.
        isize at = editor_buffer_index(ed, b);
        Buffer *next = ed->window->last_buffer;
        if (!next && ed->buffer_count > 1) {
            next = ed->buffers[at + 1 < ed->buffer_count ? at + 1 : at - 1];
        }
        if (!next) TRY(buffer_create(ed, &next));
        TRY(editor_show_buffer(ed, next));
    }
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
    return shown <= 1 && b->doc.path.len == 0 && b->doc.text.len == 0 &&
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
    if (replaced) {
        ed->window->last_buffer = last_before; // it was never really there
        buffer_destroy(ed, replaced);
    }
    return CX_OK;
}

Status editor_open(Editor *ed, Str path, Err *err) {
    Buffer *b = editor_buffer_for_path(ed, path);
    Buffer *replaced = ed->buffer && buffer_is_untouched(ed, ed->buffer) ? ed->buffer : NULL;
    Buffer *last_before = ed->window->last_buffer;
    Status st;

    if (b) return editor_show_buffer(ed, b);
    if (dir_exists(ed->scratch, path)) {
        return ERR(err, CX_ERR_IS_DIR, "'%.*s' is a directory", (int)path.len,
                   (const char *)path.ptr);
    }
    st = buffer_create(ed, &b);
    if (st == CX_ERR_OVERFLOW) {
        return ERR(err, st, "cannot open '%.*s': %d files are open, the most there can be",
                   (int)path.len, (const char *)path.ptr, EDITOR_BUFFERS_MAX);
    }
    if (st != CX_OK) return ERR(err, st, "cannot open another buffer: %s", status_name(st));
    st = document_load(&b->doc, ed->scratch, path, ed->now_ms, err);
    if (st == CX_ERR_NOT_FOUND) {
        // A new file: nothing to load, and the name is already remembered.
        Str parent = path_dir(path);
        if (err) *err = (Err){0};
        if (parent.len > 0 && !dir_exists(ed->scratch, parent)) {
            editor_message_at(ed, MESSAGE_WARNING,
                              "New file: %.*s (the directory %.*s does not exist)", (int)path.len,
                              (const char *)path.ptr, (int)parent.len, (const char *)parent.ptr);
        } else {
            editor_message(ed, false, "New file: %.*s", (int)path.len, (const char *)path.ptr);
        }
        st = CX_OK;
    } else if (st == CX_OK && text_is_binary(b->doc.text)) {
        editor_message_at(ed, MESSAGE_WARNING, "Binary file: %.*s", (int)path.len,
                          (const char *)path.ptr);
    }
    if (st != CX_OK) {
        buffer_destroy(ed, b);
        return st;
    }
    return show_new_buffer(ed, b, replaced, last_before);
}

Status editor_open_at(Editor *ed, Str path, isize line, isize column, Err *err) {
    Rope text;
    isize at;
    Range moved;
    Status st;

    TRY(editor_open(ed, path, err));
    text = ed->doc->text;
    at = rope_line_to_byte(text, num_clamp(line - 1, 0, text.newlines));
    if (column > 1) at = text_at_column(text, at, column - 1, editor_tab_width(ed));
    moved = cursor_move(text, selection_primary(&ed->doc->selection), at, false);
    st = editor_select(ed, &moved, 1, 0);
    if (st != CX_OK) return ERR(err, st, "cannot move to line %d of the file", (int)line);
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

// --- Windows -------------------------------------------------------------------

// The rows a window needs: one of text and its status line.
#define WINDOW_MIN_HEIGHT 2

bool editor_place_windows(const Editor *ed, LayoutRect rects[LAYOUT_NODES_MAX]) {
    bool status = ed->height > 2;
    LayoutRect area = {0, editor_view_top(ed), ed->width,
                       editor_view_height(ed) + (status ? 1 : 0)};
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
    preview_forget(ed);
    stop_picker_timer(ed);
    ed->mode = ed->picker_return;
    ed->key_state = 0;
    ed->pending_count = 0;
}

Status editor_record_jump(Editor *ed) {
    return jumps_record(&ed->window->jumps, ed->scratch, ed->buffer->id, &ed->doc->selection);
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
        TRY(jumps_backward(&ed->window->jumps, ed->scratch, ed->buffer->id, &ed->doc->selection,
                           count, &jump, &moved));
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

// The unit of indentation of `d`: what its file was found to use, else its
// language's, else the `indent` setting.
static i32 document_indent(const Editor *ed, const Document *d) {
    const Language *language = d->syntax.language;
    if (d->indent_known) return d->indent;
    return language && language->indent.unit_known ? language->indent.unit : ed->indent;
}

i32 editor_indent(const Editor *ed) {
    return document_indent(ed, ed->doc);
}

// editor_tab_width for `d`, shown in any window.
static i32 document_tab_width(const Editor *ed, const Document *d) {
    const Language *language = d->syntax.language;
    return language && language->indent.tab_width > 0 ? language->indent.tab_width : ed->tab_width;
}

i32 editor_tab_width(const Editor *ed) {
    return document_tab_width(ed, ed->doc);
}

// editor_indent_width for `d`, shown in any window.
static i32 document_indent_width(const Editor *ed, const Document *d) {
    i32 indent = document_indent(ed, d);
    return indent > 0 ? indent : document_tab_width(ed, d);
}

i32 editor_indent_width(const Editor *ed) {
    return document_indent_width(ed, ed->doc);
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
// register chosen by this very key is for the command to come, and so is the
// count given before it.
static void forget_arguments(Editor *ed) {
    if (ed->next_key) return;
    if (ed->register_fresh) {
        ed->register_fresh = false;
        return;
    }
    ed->count = 0;
    ed->register_name = 0;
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
        ed->goals_live = false;
        forget_arguments(ed);
        return;
    }

    // The text popup takes the keys of its own keymap; any other puts it away
    // and goes on as usual. Of a sequence begun there that comes to nothing,
    // only the last key goes on. One left up when the mode changed with no
    // key (a picker opened by an answer) is put away. The signature is left
    // for whoever put it up to settle (language_servers_settle_signature).
    if (ed->popup.shown && ed->key_state == 0) {
        step = ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT
                   ? keymap_step(&ed->keymaps[KEYMAP_POPUP], &ed->popup.key_state, key, &command)
                   : KEYMAP_UNBOUND;
        if (step == KEYMAP_PENDING) return;
        if (step == KEYMAP_MATCHED) {
            run_command(ed, command);
            return;
        }
        popup_hide(ed);
    }

    // While shell commands run, the keys of their keymap stop them; any
    // other goes on as usual.
    if (shell_running(ed) && ed->key_state == 0 &&
        (ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT)) {
        step = keymap_step(&ed->keymaps[KEYMAP_SHELL], &ed->shell.key_state, key, &command);
        if (step == KEYMAP_PENDING) return;
        if (step == KEYMAP_MATCHED) {
            run_command(ed, command);
            return;
        }
    }

    // A menu takes the keys of its own keymap; any other goes on as usual,
    // and a menu for a word follows what it did (editor_handle_key), while a
    // plain list is put away first.
    if (ed->menu.shown && ed->key_state == 0 && ed->mode == (Mode)ed->menu.mode) {
        step = keymap_step(&ed->keymaps[KEYMAP_MENU], &ed->menu.key_state, key, &command);
        if (step == KEYMAP_PENDING) return;
        if (step == KEYMAP_MATCHED) {
            run_command(ed, command);
            return;
        }
        if (ed->menu.listed) menu_hide(ed);
    }

    // So does a snippet being filled in, after the menu, which keeps its
    // keys while it is up (snippet_session_follow).
    if (ed->snippet.active && ed->key_state == 0 && ed->mode == MODE_INSERT) {
        step = keymap_step(&ed->keymaps[KEYMAP_SNIPPET], &ed->snippet.key_state, key, &command);
        if (step == KEYMAP_PENDING) return;
        if (step == KEYMAP_MATCHED) {
            run_command(ed, command);
            return;
        }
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
    Status st = CX_OK, followed;
    i32 i;

    key = key_normalize(key);
    ed->which_key.registers_listed = false;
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
    popup_settle(ed);
    language_servers_settle_signature(ed);
    which_key_after_key(ed);
}

void editor_handle_paste(Editor *ed, Str text) {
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
        return;
    }
    st = snippet_session_replace(ed);
    if (st == CX_OK) st = command_insert_text(ed, text);
    if (st == CX_OK) st = menu_follow(ed);
    snippet_session_follow(ed);
    settle(ed, st, "paste");
    ed->goals_live = false;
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

// The selection of the text that `w` shows: the document's own, or the one it
// has parked.
static const Selection *window_selection(const Window *w) {
    return w->parked ? &w->selection.selection : &w->buffer->doc.selection;
}

// " NOR  path [+]            12:5  g " and the like, for window `w`, in row
// `y` from column `x`, `width` wide. The mode, and what is being typed for a
// command, are shown for the window being edited only.
static Status render_status(Editor *ed, Grid *g, const Window *w, i32 x, i32 y, i32 width) {
    const Document *doc = &w->buffer->doc;
    bool focused = w == ed->window;
    Rope text = doc->text;
    Range primary = selection_primary(window_selection(w));
    isize cursor =
        !focused || mode_has_block_cursor(ed) ? cursor_pos(text, primary) : primary.head;
    StrBuf left, right, path;
    Str file;
    i32 used = 0, right_width, right_x, room, marks, shown = 0, i;

    strbuf_init(&left, ed->scratch);
    if (focused) TRY(strbuf_appendf(&left, " %s ", mode_name(ed->mode)));
    if (focused && ed->macro_recording) {
        u8 name[UTF8_MAX_BYTES];
        isize name_len;
        TRY(utf8_encode(ed->macro_register, name, &name_len));
        TRY(strbuf_appendf(&left, "REC %.*s ", (int)name_len, (const char *)name));
    }
    grid_fill(g, x, y, width, 1, ed->theme.status);
    TRY(grid_put_text_within(g, x, y, width, strbuf_str(&left),
                             ed->mode == MODE_INSERT   ? ed->theme.status_insert
                             : ed->mode == MODE_SELECT ? ed->theme.status_select
                                                       : ed->theme.status_mode,
                             &used));

    // Right-aligned: any count and pending keys, selections, language,
    // line:column of the total.
    strbuf_init(&right, ed->scratch);
    if (focused && ed->count > 0) TRY(strbuf_appendf(&right, "%d", (int)ed->count));
    for (i = 0; focused && i < ed->pending_count; i++) {
        if (right.len > 0) TRY(strbuf_append_byte(&right, ' '));
        TRY(key_format(ed->pending_keys[i], &right));
    }
    if (right.len > 0) TRY(strbuf_append(&right, S("  ")));
    if (focused && ed->register_name) {
        u8 name[UTF8_MAX_BYTES];
        isize name_len;
        TRY(utf8_encode(ed->register_name, name, &name_len));
        TRY(strbuf_appendf(&right, "reg=%.*s  ", (int)name_len, (const char *)name));
    }
    {
        // How many things the language server says are wrong, by kind.
        static const char LETTER[DIAGNOSTIC_SEVERITY_COUNT] = {'E', 'W', 'I', 'H'};
        const isize *counts = doc->diagnostics.by_severity;
        bool any = false;
        for (i = 0; i < DIAGNOSTIC_SEVERITY_COUNT; i++) {
            if (counts[i] == 0) continue;
            TRY(strbuf_appendf(&right, "%c%d ", LETTER[i], (int)counts[i]));
            any = true;
        }
        if (any) TRY(strbuf_append(&right, S(" ")));
    }
    if (window_selection(w)->len > 1)
        TRY(strbuf_appendf(&right, "%d sel  ", (int)window_selection(w)->len));
    if (doc->syntax.language) TRY(strbuf_appendf(&right, "%s  ", doc->syntax.language->name));
    if (doc->line_ending == TEXT_LINE_ENDING_CRLF) TRY(strbuf_append(&right, S("CRLF  ")));
    TRY(strbuf_appendf(&right, "%d:%d/%d ", (int)rope_byte_to_line(text, cursor) + 1,
                       (int)view_column(&w->view, doc, cursor, document_tab_width(ed, doc)) + 1,
                       (int)rope_line_count(text)));
    right_width = (i32)grapheme_str_width(strbuf_str(&right));
    right_x = width - right_width > used ? width - right_width : used;
    TRY(grid_put_text_within(g, x + right_x, y, width - right_x, strbuf_str(&right),
                             ed->theme.status, NULL));

    // The left part gets what the right leaves; the path gives way, from its
    // left, to the marks that follow it.
    strbuf_clear(&left);
    if (document_is_modified(doc)) TRY(strbuf_append(&left, S(" [+]")));
    if (ed->buffer_count > 1) {
        TRY(strbuf_appendf(&left, "  %d/%d", (int)editor_buffer_index(ed, w->buffer) + 1,
                           (int)ed->buffer_count));
    }
    // A large file is plain until it has been parsed: say that it is
    // coming, not broken.
    if (syntax_is_parsing(&doc->syntax)) TRY(strbuf_append(&left, S("  parsing...")));
    {
        Str server = language_servers_status(ed, w->buffer);
        if (server.len > 0) {
            TRY(strbuf_append(&left, S("  ")));
            TRY(strbuf_append(&left, server));
        }
    }
    room = right_x - used - 2;
    if (room <= 0) return CX_OK;
    marks = (i32)grapheme_str_width(strbuf_str(&left));
    if (room - marks < 2) {
        strbuf_clear(&left);
        marks = 0;
    }
    file = editor_display_path(ed, editor_buffer_name(w->buffer));
    strbuf_init(&path, ed->scratch);
    if (grapheme_str_width(file) > room - marks) {
        TRY(strbuf_append(&path, S(ELLIPSIS)));
        file = grapheme_fit_tail(file, room - marks - 1);
    }
    TRY(strbuf_append(&path, file));
    TRY(grid_put_text_within(g, x + used + 1, y, room, strbuf_str(&path), ed->theme.status,
                             &shown));
    return grid_put_text_within(g, x + used + 1 + shown, y, room - shown, strbuf_str(&left),
                                ed->theme.status, NULL);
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
        TRY(strbuf_append_byte(&label, ' '));
        labels[i] = strbuf_str(&label);
        starts[i] = total;
        if (b == ed->buffer) current_start = total;
        total += (i32)grapheme_str_width(labels[i]);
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

// " a.c  src/b.c[+]  tests/b.c " and the like (see bufferline_layout), the
// current buffer's name in a style of its own, with "<" or ">" at an edge
// where names are cut.
static Status render_bufferline(Editor *ed, Grid *g, i32 y) {
    Str *labels = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
    i32 *starts = ARENA_ARRAY(ed->scratch, i32, ed->buffer_count + 1);
    i32 left, x;
    isize i;

    if (!labels || !starts) return CX_ERR_OOM;
    TRY(bufferline_layout(ed, labels, starts, &left));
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
    if (left + ed->width < starts[ed->buffer_count]) {
        TRY(grid_put_text(g, ed->width - 1, y, S(">"), ed->theme.bufferline, NULL));
    }
    return CX_OK;
}

// The lines one step of the mouse wheel scrolls.
#define MOUSE_WHEEL_LINES 3

void editor_handle_mouse(Editor *ed, const InputEvent *e) {
    bool block = mode_has_block_cursor(ed);
    LayoutRect rects[LAYOUT_NODES_MAX], area;
    Window *under;
    i32 node;
    Rope text;
    Range primary, r;
    isize pos;
    Status st = CX_OK;

    if (!ed->mouse || ed->mode == MODE_PICKER || ed->mode == MODE_PROMPT) return;
    arena_reset(ed->scratch);
    if (e->action == MOUSE_RELEASE) {
        ed->mouse_down = false;
        return;
    }
    editor_place_windows(ed, rects);
    node = layout_window_at(&ed->layout, rects, e->column, e->row);
    under = node >= 0 ? ed->windows[node] : NULL;
    if (e->button == MOUSE_WHEEL_UP || e->button == MOUSE_WHEEL_DOWN) {
        Window *edited = ed->window;
        isize typed = ed->count;
        isize command = command_find(e->button == MOUSE_WHEEL_UP ? S("scroll_up") : S("scroll_down"));
        ASSERT(command >= 0);
        ed->message[0] = 0;
        if (under) st = editor_focus_window(ed, under);
        if (st == CX_OK) {
            ed->count = MOUSE_WHEEL_LINES;
            run_command(ed, command);
            ed->count = typed;
            st = editor_focus_window(ed, edited);
        }
        settle(ed, st, "mouse");
        return;
    }
    if (e->button != MOUSE_LEFT || (e->action != MOUSE_PRESS && e->action != MOUSE_DRAG)) return;

    if (e->action == MOUSE_PRESS) {
        ed->mouse_down = false;
        if (editor_view_top(ed) > 0 && e->row == 0) {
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
            return;
        }
        if (!under) return;
        ed->message[0] = 0;
        st = editor_focus_window(ed, under);
        area = editor_window_area(ed, under);
        if (st != CX_OK || e->row >= area.y + area.height) {
            settle(ed, st, "mouse");
            return;
        }
        ed->mouse_down = true;
    } else if (!ed->mouse_down) {
        return;
    }

    ed->message[0] = 0;
    area = editor_window_area(ed, ed->window);
    text = ed->doc->text;
    pos = view_byte_at(ed->view, ed->doc, area.width, editor_tab_width(ed),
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
        return;
    }
    st = editor_select(ed, &r, 1, 0);
    settle(ed, st, "mouse");
    ed->goals_live = false;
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
    case PROMPT_GLOBAL_SEARCH_HERE: return S("search here:");
    case PROMPT_RENAME: return S("rename to:");
    case PROMPT_SHELL_PIPE: return S("pipe:");
    case PROMPT_SHELL_PIPE_TO: return S("pipe-to:");
    case PROMPT_SHELL_INSERT_OUTPUT: return S("insert-output:");
    case PROMPT_SHELL_APPEND_OUTPUT: return S("append-output:");
    case PROMPT_SHELL_KEEP: return S("keep-pipe:");
    }
    return S(":");
}

// The bottom row: the command line while one is being typed, otherwise the
// message.
static Status render_bottom(Editor *ed, Grid *g, i32 y, ViewCursor *out_cursor) {
    Str message = {(const u8 *)ed->message, (isize)strlen(ed->message)};
    Style style = ed->message_level == MESSAGE_ERROR     ? ed->theme.message_error
                  : ed->message_level == MESSAGE_WARNING ? ed->theme.message_warning
                                                         : ed->theme.message;
    StrBuf cut;
    i32 label = 0, room, note, limit;
    isize column;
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
            message = strbuf_str(&line);
            style = ed->theme.diagnostic[said->severity];
        }
    }
    limit = ed->mode == MODE_PROMPT ? ed->width / 2 : ed->width;
    if (grapheme_str_width(message) > limit) {
        strbuf_init(&cut, ed->scratch);
        TRY(strbuf_append(&cut, grapheme_fit_head(message, limit > 0 ? limit - 1 : 0)));
        TRY(strbuf_append(&cut, S(ELLIPSIS)));
        message = strbuf_str(&cut);
    }
    if (ed->mode != MODE_PROMPT) return grid_put_text(g, 0, y, message, style, NULL);

    TRY(grid_put_text(g, 0, y, prompt_label(ed->prompt_kind), ed->theme.message, &label));
    room = label < ed->width ? ed->width - label : 1;
    note = (i32)grapheme_str_width(message);
    if (note > 0) room = room > note + 1 ? room - note - 1 : 1;
    column = line_edit_fit(&ed->prompt, room);
    TRY(grid_put_text_within(
        g, label, y, room,
        (Str){ed->prompt.buf + ed->prompt.scroll, ed->prompt.len - ed->prompt.scroll},
        ed->theme.message, NULL));
    *out_cursor = (ViewCursor){
        label + (i32)column < ed->width ? label + (i32)column : ed->width - 1, y, true};
    return grid_put_text(g, ed->width - note, y, message, style, NULL);
}

// While a typed command line is being written and its first word names a
// command: the command's name, its other names and what it does, in a box
// against the bottom right of the text.
static Status render_command_doc(Editor *ed, Grid *g) {
    Str line = line_edit_text(&ed->prompt);
    isize at = 0, index;
    const TypedCommand *c;
    InfoRow row;
    if (ed->mode != MODE_PROMPT || ed->prompt_kind != PROMPT_COMMAND) return CX_OK;
    index = typed_command_find(str_next_word(line, &at));
    if (index < 0) return CX_OK;
    c = typed_command_at(index);
    row = (InfoRow){str_from_cstr(c->aliases), str_from_cstr(c->doc)};
    return info_box_render(str_from_cstr(c->name), &row, 1, &ed->theme, ed->scratch, g, 0,
                           editor_view_top(ed), ed->width, editor_view_height(ed));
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

Status editor_update_syntax(Editor *ed, Document *d, Err *err) {
    SyntaxBackground background = {ed->loop, on_parsed, ed};
    if (ed->languages.runtime_dir_count == 0) return CX_OK;
    document_set_language(d, d->language_chosen ? d->language_chosen
                                                : document_detect_language(d, &ed->languages));
    return syntax_update(&d->syntax, &ed->languages, ed->scratch, d->text,
                         ed->loop ? PARSE_BUDGET_MS : PARSE_BUDGET_ALONE_MS,
                         ed->loop ? &background : NULL, err);
}

// Brings the syntax tree of a document on screen up to date. Whatever goes
// wrong leaves the text plain, and is said once: the tree and the language
// each remember that they are not to be tried again.
static void refresh_syntax(Editor *ed, Document *d) {
    Err err = {0};
    const char *problems;
    Status st = editor_update_syntax(ed, d, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    } else if (d->syntax.language && (problems = language_note_problems(d->syntax.language))) {
        editor_message_at(ed, MESSAGE_WARNING, "%s: some of its queries are not used: %s",
                          d->syntax.language->name, problems);
    } else if (d->syntax.language && language_note_missing(d->syntax.language) &&
               ed->message[0] == 0) {
        // A language the editor knows and has no grammar for: say once
        // how to get it, and not over something else being said.
        const char *name = d->syntax.language->name;
        editor_message_at(ed, MESSAGE_WARNING, "No grammar for %s is installed: :grammar-install %s",
                          name, name);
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
    refresh_syntax(ed, ed->doc);
    if (syntax_is_current(&ed->doc->syntax)) return true;
    // Whatever went wrong in getting one has just been said, and says more.
    if (ed->message[0]) return false;
    editor_message(ed, true, "%s",
                   syntax_is_parsing(&ed->doc->syntax) ? "This file is still being parsed"
                                                       : "There is no syntax tree for this file");
    return false;
}

// Draws every window shown into its place (editor_place_windows): its text,
// its status line below unless the screen is too short for status lines, and
// a separator column between windows side by side. The window being edited
// draws its cursors as the mode has them; the others draw every cursor as
// selected text and no cursor line, so that one place only looks like where
// keys go. Each window is first scrolled to its primary cursor, and the cell
// of the one being edited goes in `*out_primary`.
static Status render_windows(Editor *ed, Grid *g, ViewCursor *out_cursor,
                             ViewCursor *out_primary) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    bool fits = editor_place_windows(ed, rects), block = mode_has_block_cursor(ed);
    i32 status_rows = ed->height > 2 ? 1 : 0;
    ViewOptions options = {ed->tab_width,  ed->line_numbers, !block, ed->cursorline, ed->rulers,
                           ed->ruler_count, NULL,           ed->whitespace, 0, ed->soft_wrap,
                           NULL,           0};
    bool terminal_cursor = ed->mode == MODE_INSERT || (ed->mode <= MODE_SELECT &&
                                                       editor_cursor_shape(ed) != CURSOR_BLOCK);
    Theme theme = ed->theme, others = ed->theme;
    Status highlight = search_shown_pattern(ed, &options.search);
    isize i;

    if (text_mode(ed) == MODE_SELECT) theme.cursor = theme.cursor_select;
    if (terminal_cursor && text_mode(ed) != MODE_INSERT) theme.cursor = theme.selection;
    others.cursor = others.selection;
    others.cursor_secondary = others.selection;
    if (highlight != CX_OK && ed->message[0] == 0) {
        editor_message(ed, true, "Search matches not shown: %s", status_name(highlight));
    }
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        Range primary;
        if (!w || rects[i].width == 0) continue;
        primary = selection_primary(window_selection(w));
        refresh_syntax(ed, &w->buffer->doc);
        view_scroll_to(&w->view, &w->buffer->doc,
                       w == ed->window && !block ? primary.head
                                                 : cursor_pos(w->buffer->doc.text, primary),
                       rects[i].width, rects[i].height - status_rows,
                       document_tab_width(ed, &w->buffer->doc), ed->scrolloff, ed->soft_wrap);
    }
    // Before drawing: the server hears of the latest change as soon as
    // it is on screen, and a document just shown is opened in it.
    language_servers_sync(ed);

    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = ed->windows[i];
        bool focused = w == ed->window;
        LayoutRect r = rects[i];
        ViewOptions o = options;
        ViewCursor text_cursor;
        if (!w || r.width == 0) continue;
        o.insert_mode = focused && !block;
        o.cursorline = focused && ed->cursorline;
        o.tab_width = document_tab_width(ed, &w->buffer->doc);
        if (ed->indent_guides) o.indent_guides = document_indent_width(ed, &w->buffer->doc);
        if (focused && command_awaits_jump_label(ed)) {
            o.labels = ed->jump_labels;
            o.label_count = ed->jump_label_count;
        }
        TRY(view_render(&w->view, &w->buffer->doc, window_selection(w), focused ? &theme : &others,
                        ed->scratch, o, g, r.x, r.y, r.width, r.height - status_rows,
                        &text_cursor, &highlight));
        if (highlight != CX_OK && ed->message[0] == 0) {
            editor_message_at(ed, MESSAGE_WARNING, "Text shown without colour: %s",
                              status_name(highlight));
        }
        // The terminal's own cursor is drawn where the mode's shape asks
        // for it (a bar in insert mode by default), and on the command line
        // while typing there.
        if (focused && terminal_cursor) *out_cursor = text_cursor;
        if (focused) *out_primary = text_cursor;
        if (status_rows > 0) {
            TRY(render_status(ed, g, w, r.x, r.y + r.height - 1, r.width));
        }
    }

    for (i = 0; fits && i < LAYOUT_NODES_MAX; i++) {
        i32 child, y;
        if (ed->layout.nodes[i].kind != LAYOUT_ROW) continue;
        for (child = ed->layout.nodes[i].first; ed->layout.nodes[child].next >= 0;
             child = ed->layout.nodes[child].next) {
            for (y = rects[i].y; y < rects[i].y + rects[i].height; y++) {
                TRY(grid_put_cluster(g, rects[child].x + rects[child].width, y, S("\xE2\x94\x82"),
                                     1, ed->theme.status));
            }
        }
    }
    return CX_OK;
}

Status editor_render(Editor *ed, Grid *g, ViewCursor *out_cursor) {
    i32 view_top = editor_view_top(ed), view_height = editor_view_height(ed);
    ViewCursor primary = {0, 0, false};

    arena_reset(ed->scratch);
    *out_cursor = (ViewCursor){0, 0, false};
    if (g->width != ed->width || g->height != ed->height) return CX_ERR_INVALID_ARG;
    // Start from a clean grid; this also empties its store of long clusters,
    // which would otherwise grow from frame to frame.
    grid_clear(g, ed->theme.text);
    TRY(render_windows(ed, g, out_cursor, &primary));
    TRY(menu_render(ed, g, primary));
    TRY(popup_render(ed, g, primary));
    if (view_top > 0) TRY(render_bufferline(ed, g, 0));
    if (ed->height > 2) {
        TRY(render_bottom(ed, g, ed->height - 1, out_cursor));
    } else if (ed->mode == MODE_PROMPT) {
        TRY(render_bottom(ed, g, ed->height - 1, out_cursor));
    }
    if (ed->mode == MODE_PICKER) {
        refresh_picker(ed);
        // Over the text, leaving a margin where there is room for one; the
        // preview, where there is room for it, takes the right half.
        i32 margin_x = ed->width >= 60 ? 4 : 0, margin_y = view_height >= 12 ? 1 : 0;
        i32 width = ed->width - 2 * margin_x, list_width = width;
        if (ed->preview.enabled && ed->picker.place && width >= PREVIEW_MIN_WIDTH) {
            list_width = width / 2;
            TRY(preview_render(ed, g, margin_x + list_width, view_top + margin_y,
                               width - list_width, view_height - 2 * margin_y));
        }
        TRY(picker_render(&ed->picker, &ed->theme, ed->scratch, g, margin_x, view_top + margin_y,
                          list_width, view_height - 2 * margin_y, out_cursor));
    }
    TRY(which_key_render(ed, g));
    TRY(render_command_doc(ed, g));
    return CX_OK;
}
