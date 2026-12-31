// The file explorer: the working directory as a tree in the side panel.
#include "editor/explorer.h"

#include "core/input.h"
#include "core/path.h"
#include "platform/file_watch.h"
#include "platform/job.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define ROOT "celix_test_explorer"

static const char *const TREE[] = {
    ROOT "/",
    ROOT "/.git/",
    ROOT "/.gitignore=*.log\n",
    ROOT "/a.txt=a\n",
    ROOT "/b.log=x",
    ROOT "/src/",
    ROOT "/src/main.c=int main;\n",
    ROOT "/src/deep/",
    ROOT "/src/deep/x.c=x\n",
    ROOT "/empty/",
};

// Starts an editor 60 columns wide whose working directory is the tree, made
// afresh below the build directory; `*home` is where to go back to.
static bool start_in_tree(Fixture *f, Str *home) {
    Err err = {0};
    if (!fixture_start(f)) return false;
    editor_resize(&f->ed, 60, 10);
    CHECK(os_cwd(f->ed.perm, home) == CX_OK);
    CHECK(test_remove_all(&f->check, S(ROOT)));
    CHECK(test_make_tree(&f->check, TREE, ARRAY_COUNT(TREE)));
    CHECK(os_chdir(&f->check, S(ROOT), &err) == CX_OK && editor_refresh_cwd(&f->ed) == CX_OK);
    return true;
}

static void end_in_tree(Fixture *f, Str home) {
    Err err = {0};
    CHECK(os_chdir(&f->check, home, &err) == CX_OK);
    CHECK(test_remove_all(&f->check, S(ROOT)));
    fixture_end(f);
}

// True if the entry chosen in the explorer is called `name`.
static bool chosen_is(Fixture *f, const char *name) {
    const Explorer *x = &f->ed.explorer;
    Str have = x->nodes.len > 0 ? x->nodes.items[x->selected].name : (Str){0};
    bool ok = str_eq(have, str_from_cstr(name));
    if (!ok) fprintf(stderr, "  chosen is \"%.*s\"\n", (int)have.len, (const char *)have.ptr);
    return ok;
}

// True if some row of a frame drawn now contains `part`.
static bool screen_has(Fixture *f, const char *part) {
    Grid g;
    ViewCursor cursor;
    char row[512];
    i32 y;
    if (!draw(f, &g, &cursor)) return false;
    for (y = 0; y < g.height; y++) {
        if (row_text(&g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

// True if the command line holds `command`, a space, and `path` with the
// system's separators in place of '/'.
static bool prompt_is(Fixture *f, const char *command, const char *path) {
    char want[256];
    Str have = line_edit_text(&f->ed.prompt);
    isize i, n = snprintf(want, sizeof want, "%s %s", command, path);
    bool ok;
    if (n < 0 || n >= (isize)sizeof want) return false;
    for (i = (isize)strlen(command); i < n; i++) {
        if (want[i] == '/') want[i] = CX_DIR_SEP;
    }
    ok = f->ed.mode == MODE_PROMPT && str_eq(have, (Str){(const u8 *)want, n});
    if (!ok) fprintf(stderr, "  command line is \"%.*s\"\n", (int)have.len, (const char *)have.ptr);
    return ok;
}

// Nothing is read until the explorer is shown; then the root is listed,
// directories first, without hidden or ignored entries, in a panel left of
// the windows, and each directory is read when it is first opened.
static void test_explorer_tree(void) {
    static Fixture f; // too big for the stack
    Str home;
    Grid g;
    ViewCursor cursor;
    isize read;
    if (!start_in_tree(&f, &home)) return;
    CHECK(f.ed.explorer.nodes.len == 0 && f.ed.explorer.listing.base == NULL);
    press(&f, "space e e");
    CHECK(f.ed.panel.shown && explorer_focused(&f.ed));
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 0, ROOT));
    CHECK(row_has(&g, 1, "empty") && row_has(&g, 2, "src") && row_has(&g, 3, "a.txt"));
    CHECK(style_eq(grid_cell_const(&g, 2, 1)->style, f.ed.theme.picker_selected));
    CHECK(str_eq(grid_cell_text(&g, grid_cell_const(&g, PANEL_WIDTH_DEFAULT - 1, 1)),
                 grid_line(&g, GRID_LINE_VERTICAL)));
    CHECK(!screen_has(&f, "b.log") && !screen_has(&f, ".gitignore"));

    read = f.ed.explorer.nodes.len;
    press(&f, "j l");
    CHECK(f.ed.explorer.nodes.len == read + 2);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 3, "deep") && row_has(&g, 4, "main.c") && row_has(&g, 5, "a.txt"));
    press(&f, "h");
    CHECK(!screen_has(&f, "main.c") && chosen_is(&f, "src"));
    press(&f, "l");
    CHECK(f.ed.explorer.nodes.len == read + 2 && screen_has(&f, "main.c"));

    // Hidden entries on request; what is ignored stays out.
    press(&f, "A-h");
    CHECK(screen_has(&f, ".gitignore") && !screen_has(&f, "b.log") && chosen_is(&f, "src"));
    end_in_tree(&f, home);
}

// A file opens in the window, which takes the focus back; so does any key
// the explorer does not bind, which then does what it always does.
static void test_explorer_focus(void) {
    static Fixture f; // too big for the stack
    Str home;
    if (!start_in_tree(&f, &home)) return;
    press(&f, "space e e j j");
    CHECK(chosen_is(&f, "a.txt"));
    press(&f, "enter");
    CHECK(!explorer_focused(&f.ed) && f.ed.panel.shown && text_is(&f, "a\n"));
    press(&f, "space e f");
    CHECK(explorer_focused(&f.ed));
    press(&f, ":");
    CHECK(f.ed.mode == MODE_PROMPT && !f.ed.panel.focused);
    press(&f, "esc space e f q");
    CHECK(!f.ed.panel.shown && editor_window_area(&f.ed, f.ed.window).x == 0);
    end_in_tree(&f, home);
}

// Reveal opens the directories down to the file being edited and chooses it.
static void test_explorer_reveal(void) {
    static Fixture f; // too big for the stack
    Str home;
    Err err = {0};
    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("src/deep/x.c"), &err) == CX_OK);
    press(&f, "space e r");
    CHECK(explorer_focused(&f.ed) && chosen_is(&f, "x.c") && screen_has(&f, "deep"));
    end_in_tree(&f, home);
}

// A new file or directory is asked about, made, and chosen in the tree read
// again; a name that is taken is refused without asking.
static void test_explorer_new(void) {
    static Fixture f; // too big for the stack
    Str home;
    if (!start_in_tree(&f, &home)) return;
    press(&f, "space e e j a");
    CHECK(prompt_is(&f, "explorer-new", "src/"));
    type(&f, "new.c");
    press(&f, "enter");
    CHECK(asking(&f, "Create the file"));
    press(&f, "y");
    CHECK(file_exists(&f.check, S("src/new.c")) && chosen_is(&f, "new.c") && message_text(&f, "Created"));
    CHECK(screen_has(&f, "main.c")); // src opened to show it

    command(&f, "explorer-new! made/sub/");
    CHECK(dir_exists(&f.check, S("made/sub")) && chosen_is(&f, "sub"));
    command(&f, "explorer-new a.txt");
    CHECK(message_text(&f, "already exists") && !f.ed.dialog.box.shown);
    end_in_tree(&f, home);
}

// Renaming asks first; a buffer of the file, or of a file in the directory,
// follows it to its new name.
static void test_explorer_rename(void) {
    static Fixture f; // too big for the stack
    Str home;
    Err err = {0};
    Buffer *b;
    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("src/main.c"), &err) == CX_OK);
    CHECK(editor_open(&f.ed, S("a.txt"), &err) == CX_OK);
    press(&f, "space e e j j r");
    CHECK(prompt_is(&f, "explorer-rename", "a.txt"));
    press(&f, "C-u");
    type(&f, "explorer-rename c.txt");
    press(&f, "enter");
    CHECK(asking(&f, "Rename"));
    press(&f, "y");
    CHECK(file_exists(&f.check, S("c.txt")) && !file_exists(&f.check, S("a.txt")));
    b = editor_buffer_for_path(&f.ed, S("c.txt"));
    CHECK(b && str_eq(path_base(b->doc.path), S("c.txt")) && chosen_is(&f, "c.txt"));

    press(&f, "k");
    CHECK(chosen_is(&f, "src"));
    command(&f, "explorer-rename! lib");
    CHECK(dir_exists(&f.check, S("lib")) && !dir_exists(&f.check, S("src")));
    b = editor_buffer_for_path(&f.ed, S("lib/main.c"));
    CHECK(b && str_eq(path_base(path_dir(b->doc.path)), S("lib")));

    command(&f, "explorer-rename c.txt");
    CHECK(message_text(&f, "already exists") && !f.ed.dialog.box.shown);
    end_in_tree(&f, home);
}

// Deleting asks first; a buffer of the file stays open. A directory goes with
// everything in it, after a question that says how many entries that is, and a
// buffer of a file in it stays open with its text; the working directory is
// refused.
static void test_explorer_delete(void) {
    static Fixture f; // too big for the stack
    Str home;
    Err err = {0};
    isize buffers;
    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("a.txt"), &err) == CX_OK);
    CHECK(editor_open(&f.ed, S("src/main.c"), &err) == CX_OK);
    buffers = f.ed.buffer_count;
    press(&f, "space e e j j d");
    CHECK(asking(&f, "Delete the file"));
    press(&f, "y");
    CHECK(!file_exists(&f.check, S("a.txt")) && f.ed.buffer_count == buffers &&
          message_text(&f, "Deleted") && chosen_is(&f, "empty"));
    press(&f, "g g j d");
    CHECK(chosen_is(&f, "src") && asking(&f, "Delete the directory") &&
          asking(&f, "and the 3 entries in it"));
    press(&f, "esc");
    CHECK(dir_exists(&f.check, S("src/deep")) && !f.ed.dialog.box.shown);
    press(&f, "d y");
    CHECK(!dir_exists(&f.check, S("src")) && f.ed.buffer_count == buffers &&
          message_text(&f, "Deleted") && chosen_is(&f, "empty"));
    CHECK(text_is(&f, "int main;\n"));
    press(&f, "d");
    CHECK(asking(&f, "Delete the directory empty?"));
    press(&f, "y");
    CHECK(!dir_exists(&f.check, S("empty")));
    command(&f, "explorer-delete! .");
    CHECK(message_text(&f, "working directory") && dir_exists(&f.check, S(".")));
    end_in_tree(&f, home);
}

// The longest a test waits for the editor to ask for a frame.
#define WAKE_WAIT_MS 5000
// How long a test waits to be sure that nothing more happens.
#define QUIET_WAIT_MS 300

static void stop_on_wake(void *user) {
    Fixture *f = user;
    f->wakes++;
    loop_stop(f->loop);
}

// Runs the loop until the editor asks for a frame or `ms` have passed.
// Whether it asked.
static bool run_until_wake(Fixture *f, u64 ms) {
    TestTimeout timeout;
    int before = f->wakes;
    if (!test_timeout_start(&timeout, f->loop, ms)) return false;
    while (f->wakes == before && !timeout.expired) loop_turn(f->loop);
    test_timeout_cancel(&timeout);
    return f->wakes > before;
}

// Runs the loop until `want` appears on screen or `ms` have passed. Handles
// platforms (macOS FSEvents) that may deliver an earlier wake before the new
// entry is picked up.
static bool wait_for_screen(Fixture *f, const char *want, u64 ms) {
    TestTimeout timeout;
    if (!test_timeout_start(&timeout, f->loop, ms)) return false;
    while (!screen_has(f, want) && !timeout.expired) loop_turn(f->loop);
    test_timeout_cancel(&timeout);
    return screen_has(f, want);
}

// Runs the loop until no directory is being listed on a job. A change the
// watches hear may read the tree again meanwhile and start the job over.
static bool wait_for_listings(Fixture *f) {
    int i;
    for (i = 0; i < 20 && f->ed.explorer.jobs_running > 0; i++) {
        bool woke = run_until_wake(f, WAKE_WAIT_MS);
        (void)woke;
    }
    return f->ed.explorer.jobs_running == 0;
}

// Makes `dir` ("many/", below the root, which is made; or "" for the root
// itself) hold 2100 files, and shrinks the room a listing has on the main
// thread so that they do not fit.
static void make_many(Fixture *f, const char *dir) {
    char name[64];
    int i;
    arena_destroy(&f->ed.explorer.listing);
    CHECK(arena_init(&f->ed.explorer.listing, KB(64)) == CX_OK);
    if (dir[0]) CHECK(dir_create(&f->check, S("many")) == CX_OK);
    for (i = 0; i < 2100; i++) {
        snprintf(name, sizeof name, "%sf%04d", dir, i);
        CHECK(test_write_file(&f->check, str_from_cstr(name), S("")));
    }
}

// A directory with more entries than a listing on the main thread has room for
// is listed on a job: marked as being read until the entries arrive, and not
// listed again if the tree is read again meanwhile. One with more than the job's
// room is not listed, and says so. The editor ends with a job still going.
static void test_explorer_huge(void) {
    static Fixture f;
    Str home;
    isize nodes;
    if (!start_in_tree(&f, &home) || !fixture_attach_loop(&f, stop_on_wake, &f)) return;
    press(&f, "space e e");
    make_many(&f, "many/");
    press(&f, "R j");
    CHECK(chosen_is(&f, "many"));
    press(&f, "l");
    CHECK(f.ed.explorer.jobs_running == 1 && f.ed.explorer.nodes.items[f.ed.explorer.selected].loading &&
          !f.ed.explorer.nodes.items[f.ed.explorer.selected].read && !f.ed.message[0]);
    CHECK(wait_for_listings(&f));
    CHECK(f.ed.explorer.nodes.items[f.ed.explorer.selected].read &&
          f.ed.explorer.nodes.items[f.ed.explorer.selected].count == 2100 && screen_has(&f, "f0000"));

    nodes = f.ed.explorer.nodes.len;
    press(&f, "R");
    CHECK(f.ed.explorer.jobs_running == 1);
    press(&f, "R");
    CHECK(wait_for_listings(&f));
    CHECK(f.ed.explorer.nodes.len == nodes && chosen_is(&f, "many") && screen_has(&f, "f0000"));

    f.ed.explorer.job_bytes = KB(16);
    press(&f, "R");
    CHECK(wait_for_listings(&f));
    CHECK(message_text(&f, "more entries than the explorer lists") &&
          !f.ed.explorer.nodes.items[f.ed.explorer.selected].open);
    press(&f, "l");
    end_in_tree(&f, home);
}

// A root with more entries than a listing on the main thread has room for
// says that it is being listed until the entries arrive, and then has its
// first row chosen.
static void test_explorer_huge_root(void) {
    static Fixture f;
    Str home;
    if (!start_in_tree(&f, &home) || !fixture_attach_loop(&f, stop_on_wake, &f)) return;
    press(&f, "space e e");
    make_many(&f, "");
    press(&f, "R");
    CHECK(f.ed.explorer.jobs_running == 1 && f.ed.explorer.nodes.items[0].loading);
    CHECK(screen_has(&f, "Listing..."));
    CHECK(wait_for_listings(&f));
    CHECK(screen_has(&f, "f0000") && !screen_has(&f, "Listing...") && chosen_is(&f, "empty"));
    end_in_tree(&f, home);
}

// With a loop, a directory is deleted on a job: the panel and the message
// line say that it is under way, the editor takes commands meanwhile (one to
// delete what is already going is refused), and the tree is read again when
// it is done. One that ends after the panel was put away says so in the
// message line and reads no tree.
static void test_explorer_delete_job(void) {
    static Fixture f;
    Str home;
    Grid g;
    ViewCursor cursor;
    u64 generation;
    if (!start_in_tree(&f, &home) || !fixture_attach_loop(&f, stop_on_wake, &f)) return;
    press(&f, "space e e j");
    CHECK(chosen_is(&f, "src"));
    press(&f, "d y");
    CHECK(f.ed.explorer.jobs_running == 1 && message_text(&f, "Deleting 'src'"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "Deleting src..."));
    command(&f, "explorer-delete! src/deep");
    CHECK(message_text(&f, "is being deleted"));
    press(&f, "space e f k");
    CHECK(chosen_is(&f, "empty") && f.ed.explorer.jobs_running == 1);
    CHECK(wait_for_listings(&f));
    CHECK(!dir_exists(&f.check, S("src")) && message_text(&f, "Deleted 'src'"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, ROOT) && chosen_is(&f, "empty"));

    command(&f, "explorer-new! gone/sub/");
    command(&f, "explorer-delete! gone");
    press(&f, "space e e");
    CHECK(!f.ed.panel.shown && f.ed.explorer.jobs_running == 1);
    generation = f.ed.explorer.generation;
    CHECK(wait_for_listings(&f));
    CHECK(!dir_exists(&f.check, S("gone")) && message_text(&f, "Deleted 'gone'"));
    CHECK(!f.ed.panel.shown && f.ed.explorer.generation == generation);
    end_in_tree(&f, home);
}

// A click chooses a row and gives the panel the focus; a second opens it; the
// wheel scrolls the rows and leaves the row chosen alone. The panel has room
// for two rows of a tree of three.
static void test_explorer_mouse(void) {
    static Fixture f;
    Str home;
    LayoutRect panel;
    Grid g;
    ViewCursor cursor;
    InputEvent e = {0};
    if (!start_in_tree(&f, &home)) return;
    editor_resize(&f.ed, 60, 4);
    press(&f, "space e e");
    CHECK(draw(&f, &g, &cursor) && f.ed.explorer.rows_shown == 2);
    f.ed.panel.focused = false;
    panel_place(&f.ed, &panel);
    e.kind = INPUT_MOUSE;
    e.action = MOUSE_PRESS;
    e.column = 3;

    e.button = MOUSE_WHEEL_DOWN;
    e.row = panel.y + 1;
    CHECK(editor_handle_mouse(&f.ed, &e) && !explorer_focused(&f.ed));
    CHECK(draw(&f, &g, &cursor) && f.ed.explorer.scroll == 1 && chosen_is(&f, "empty") &&
          row_has(&g, panel.y + 1, "src") && row_has(&g, panel.y + 2, "a.txt"));
    e.button = MOUSE_LEFT;
    e.row = panel.y + 2;
    CHECK(editor_handle_mouse(&f.ed, &e) && explorer_focused(&f.ed) && chosen_is(&f, "a.txt"));
    CHECK(text_is(&f, ""));
    CHECK(editor_handle_mouse(&f.ed, &e) && !explorer_focused(&f.ed) && text_is(&f, "a\n"));

    press(&f, "space e f");
    CHECK(draw(&f, &g, &cursor));
    e.button = MOUSE_WHEEL_UP;
    CHECK(editor_handle_mouse(&f.ed, &e));
    CHECK(draw(&f, &g, &cursor) && f.ed.explorer.scroll == 0 && chosen_is(&f, "a.txt"));
    e.button = MOUSE_LEFT;
    e.row = panel.y + 2;
    CHECK(editor_handle_mouse(&f.ed, &e) && chosen_is(&f, "src"));
    CHECK(editor_handle_mouse(&f.ed, &e) && f.ed.explorer.nodes.items[f.ed.explorer.selected].open);
    e.row = panel.y;
    CHECK(editor_handle_mouse(&f.ed, &e) && chosen_is(&f, "src"));
    e.column = 40;
    CHECK(editor_handle_mouse(&f.ed, &e) && !explorer_focused(&f.ed));
    end_in_tree(&f, home);
}

// The directories the explorer holds a working watch on.
static isize watched(Fixture *f) {
    isize i, n = 0;
    for (i = 0; i < EXPLORER_WATCH_MAX; i++) {
        if (f->ed.explorer.watches[i].dir.len > 0 && f->ed.explorer.watches[i].watch) n++;
    }
    return n;
}

// A change made behind the editor's back shows in the tree: heard through the
// watches of the open directories, which exist only while they are shown, and
// where nothing is heard, when the terminal gets the focus back. The row chosen
// stays chosen.
static void test_explorer_watch(void) {
    static Fixture f;
    Str home, dir;
    Err err = {0};
    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 60, 10);
    CHECK(os_cwd(f.ed.perm, &home) == CX_OK);
    CHECK(test_watch_dir(&f.perm, "celix_test_explorer_watch", &dir));
    CHECK(test_remove_all(&f.check, dir) && dir_create_all(&f.check, dir) == CX_OK);
    CHECK(os_chdir(&f.check, dir, &err) == CX_OK && editor_refresh_cwd(&f.ed) == CX_OK);
    CHECK(dir_create(&f.check, S("sub")) == CX_OK && test_write_file(&f.check, S("b.txt"), S("b")));
    CHECK(test_write_file(&f.check, S("sub/s.txt"), S("s")));
    if (!fixture_attach_loop(&f, stop_on_wake, &f)) return;
    CHECK(file_watch_live_count(f.loop) == 0);
    press(&f, "space e e");
    CHECK(watched(&f) == 1);
    test_watch_settle(f.loop);
    press(&f, "j");
    CHECK(chosen_is(&f, "b.txt"));

    CHECK(test_write_file(&f.check, S("a.txt"), S("a")));
    CHECK(wait_for_screen(&f, "a.txt", WAKE_WAIT_MS) && chosen_is(&f, "b.txt"));
    CHECK(!run_until_wake(&f, QUIET_WAIT_MS));

    press(&f, "g g l");
    CHECK(chosen_is(&f, "sub") && watched(&f) == 2);
    test_watch_settle(f.loop);
    CHECK(test_write_file(&f.check, S("sub/t.txt"), S("t")));
    CHECK(wait_for_screen(&f, "t.txt", WAKE_WAIT_MS) && chosen_is(&f, "sub"));
    press(&f, "h");
    CHECK(watched(&f) == 1);
    press(&f, "l");
    CHECK(watched(&f) == 2);
    press(&f, "q");
    CHECK(!f.ed.panel.shown && watched(&f) == 0);

    press(&f, "space e e");
    CHECK(watched(&f) == 2);
    CHECK(test_write_file(&f.check, S("c.txt"), S("c")));
    editor_focus_gained(&f.ed);
    CHECK(screen_has(&f, "c.txt"));
    CHECK(os_chdir(&f.check, home, &err) == CX_OK);
    CHECK(test_remove_all(&f.check, dir));
    fixture_end(&f);
}

void test_explorer(void) {
    test_explorer_tree();
    test_explorer_focus();
    test_explorer_reveal();
    test_explorer_new();
    test_explorer_rename();
    test_explorer_delete();
    test_explorer_huge();
    test_explorer_huge_root();
    test_explorer_delete_job();
    test_explorer_mouse();
    test_explorer_watch();
}
