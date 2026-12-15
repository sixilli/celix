// Explorer: the files of the working directory as a tree, drawn in the panel
// (editor/panel.h), for opening, creating, renaming and deleting them.
//
// Its root is the working directory as it was when the explorer was shown;
// shown again after a `:cd`, it starts over from the new one. Nothing is read
// and nothing watched before it is first shown. After that a directory is read
// when it is first opened, through file_walk_dir: hidden entries (unless asked
// for) and what the ignore rules leave out are not listed, as in the file
// picker. Directories come first, then files, each in the order of their
// names' bytes; a link to a directory is a directory. A directory closed and
// opened again is not read again; the tree as a whole, each open directory of
// it, is read again when the explorer is shown, after each of its own changes,
// on explorer_refresh, when the disk changes under an open directory, and when
// the terminal gets the focus back, keeping the row chosen (by its path, or
// failing that the nearest directory above it that is still there).
//
// A directory is listed on the main thread into an arena of
// EXPLORER_SYNC_BYTES, which holds some 8,000 entries. One with more is listed
// on a job (platform/job.h) with an arena of its own of `job_bytes`
// (EXPLORER_LIST_BYTES, some tens of thousands of entries; one with more is
// not listed, and the message line says so): the directory is drawn open and
// empty, marked as being read, until the entries arrive; a tree read again
// meanwhile drops the answer. The job touches only a record of its own; the
// main thread reads what it left once its `done` has run, and the editor
// waits for jobs still going when the explorer is destroyed.
//
// Every open directory that is shown (and none while the panel is hidden) is
// watched with platform/file_watch, up to EXPLORER_WATCH_MAX of them: a change
// there reads the tree again after EXPLORER_SETTLE_MS, however many came
// meanwhile. Where a watch is not working (it could not be made, it failed, or
// the system says nothing, as on a Windows drive seen from WSL) the tree is
// still read again when the terminal reports that it has the focus back.
//
// While the panel has the focus, in normal mode, keys go first to
// `[keys.explorer]` (the explorer_* commands); any key not bound there gives
// the focus back to the window and is then handled as usual (of a sequence
// begun there that comes to nothing, only the last key goes on). A file is
// opened in the window last edited, which then has the focus.
//
// The mouse: a click on a row chooses it and gives the panel the focus; a
// second click on the row chosen by the first opens it (a file) or opens or
// closes it (a directory); the wheel scrolls the rows, EXPLORER_WHEEL_ROWS a
// step, without moving the row chosen.
//
// Creating, renaming and deleting are typed commands that take names relative
// to the root (`:explorer-new`, `:explorer-rename`, `:explorer-delete`): the
// keys put one on the command line, filled in, and it asks in the dialog
// (popup_ask) before it acts; the `!` form acts. A name for a new entry that
// ends in a separator makes a directory, and the directories on its way are
// made as needed. A directory is deleted with everything in it (dir_remove_all:
// a link inside it goes as a link, and what it leads to stays); the dialog says
// how many entries go, counting no more than EXPLORER_DELETE_COUNT_MAX, past
// which it says "more than" that. A failure is said in the message line;
// either way the tree is read again.
//
// With an event loop, a directory is deleted on a job (a file, a link or
// anything else is one call, made at once): the worker has the path and an
// arena of its own in a record, and leaves there what dir_remove_all
// answered. Meanwhile the message line and the panel's title row say
// "Deleting <name>...", the editor takes keys as ever, and deleting that
// directory or anything in it again is refused. When the job ends the message
// line says "Deleted <name>", or what could not be deleted, and the tree is
// read again if the panel is shown; if it was put away meanwhile only the
// message is said. The record outlasts the panel and the tree: it is the
// explorer's, which lives as long as the editor, and explorer_destroy waits
// for the job.
//
// A root too large to list on the main thread has a row saying "Listing..."
// until its entries arrive. A file open in a buffer that is renamed,
// itself or with its directory, stays open under its new name. One that is
// deleted, or whose directory is, stays open with its text, which a save
// writes again (disk_watch says it has gone).
#ifndef CELIX_EDITOR_EXPLORER_H
#define CELIX_EDITOR_EXPLORER_H

#include "base/base.h"
#include "core/grid.h"
#include "core/key.h"
#include "editor/keymap.h"
#include "editor/view.h"
#include "mem/arena.h"
#include "mem/pool.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;
typedef struct InputEvent InputEvent;
typedef struct Loop Loop;
typedef struct LoopTimer LoopTimer;
typedef struct FileWatch FileWatch;
typedef struct ExplorerListing ExplorerListing;
typedef struct ExplorerDelete ExplorerDelete;

// Directories this far below the root are not opened.
#define EXPLORER_DEPTH_MAX 64
// The room a directory's listing has on the main thread. One that does not
// fit is listed on a job.
#define EXPLORER_SYNC_BYTES KB(512)
// The room a job's listing has.
#define EXPLORER_LIST_BYTES MB(8)
// The room the tree has, in each of its two arenas.
#define EXPLORER_TREE_BYTES MB(64)
// Directories watched at once; a tree with more open is read again on focus.
#define EXPLORER_WATCH_MAX 32
// How long after the first change in a watched directory the tree is read.
#define EXPLORER_SETTLE_MS 100
// The most entries counted for the dialog that asks about deleting a directory.
#define EXPLORER_DELETE_COUNT_MAX 10000
// The rows one step of the wheel scrolls.
#define EXPLORER_WHEEL_ROWS 3

// An entry of the tree. The entries of a directory are next to one another,
// in the order shown.
typedef struct ExplorerNode {
    Str name;   // in the tree's arena; empty for the root
    i32 parent; // -1 for the root
    i32 first;  // a directory read: its entries are [first, first + count)
    i32 count;
    i32 depth; // 0 for the root
    bool is_dir;
    bool read;
    bool open;    // read, and its entries shown
    bool loading; // being listed on a job; `read` is false until it answers
} ExplorerNode;

typedef struct ExplorerNodes {
    ExplorerNode *items;
    isize len;
    isize cap;
} ExplorerNodes;

// A watched directory; `dir` is empty for a free slot, and `watch` NULL where
// it could not be made or has failed (the slot is kept so as not to try again
// at every change of the tree).
typedef struct ExplorerWatch {
    Editor *ed;
    Str dir; // a full path, in Explorer.watch_names
    FileWatch *watch;
    bool used; // explorer's own mark while the set is brought into line
} ExplorerWatch;

typedef struct Explorer {
    // The tree, in arenas[slot]; reading it again builds it in the other.
    // Reserved when the explorer is first shown.
    Arena arenas[2];
    i32 slot;
    Arena listing;       // one directory's entries, while they are read
    Str root;            // a full path; empty until first shown
    ExplorerNodes nodes; // [0] is the root
    i32 selected;        // the node of the row chosen; 0 (the root) while there are no rows
    i32 scroll;          // the rows above the first one drawn
    i32 rows_shown;      // the rows of entries the last frame had room for
    i32 key_state;       // the position in its keymap
    i32 clicked;         // the node the last mouse click chose, or -1
    i32 followed;        // the node the scroll last followed
    bool wheeled;        // the wheel scrolled: the rows stay as they are until the row chosen moves
    bool show_hidden;
    isize job_bytes; // the room a job's listing has; EXPLORER_LIST_BYTES unless a test says
    // Directories being listed on jobs. A record belongs to the explorer, not
    // to the tree: it is let go when its job has ended. `generation` counts
    // the times the tree was built afresh; an answer from an earlier one is
    // dropped. `loop` is the editor's, kept for explorer_destroy to wait on.
    Pool listing_pool;
    bool listing_pool_ready;
    ExplorerListing *listings;
    isize jobs_running;
    u64 generation;
    Loop *loop;
    ExplorerWatch watches[EXPLORER_WATCH_MAX];
    Arena watch_names[2];
    i32 watch_names_slot;
    LoopTimer *settle; // running from the first change until the tree is read
    // Directories being deleted on jobs, the newest first; they count in
    // `jobs_running`. A record is the explorer's, like a listing's, and is let
    // go when its job has ended.
    Pool delete_pool;
    bool delete_pool_ready;
    ExplorerDelete *deletes;
    bool ending; // explorer_destroy is waiting for the jobs: their answers change nothing
} Explorer;

// Stops the watches, calls off the jobs listing directories, and waits for
// those and for the jobs deleting directories, which are not cut short: a
// tree is not left half deleted because the editor was closed.
void explorer_destroy(Explorer *x);

// A mouse report. If it is a press of the left button or a wheel step over the
// panel, does what the header says and returns true. Anything else, and
// anything outside the panel, is false and not looked at.
bool explorer_mouse(Editor *ed, const InputEvent *e);
// The terminal has the focus back: when the panel is shown, the open directories
// are read again, for the changes a watch did not hear.
void explorer_focus_gained(Editor *ed);

// True while keys go to the explorer: the panel is drawn and has the focus,
// in normal mode.
bool explorer_focused(const Editor *ed);
// Draws the panel, when it is shown and has room (panel_place): a title row
// with the root's name, and the rows of the tree below it, scrolled to the row
// chosen, which is marked (in `picker_selected` while it has the focus).
// While it has the focus the terminal's cursor is hidden (`f->cursor`).
MUST_CHECK Status explorer_render(Editor *ed, Grid *g, LayerFrame *f);

// Commands. Showing the explorer reads the tree; what cannot be read is said.
MUST_CHECK Status explorer_toggle(const CommandContext *cc);        // shows and focuses it, or puts it away
MUST_CHECK Status explorer_focus(const CommandContext *cc);         // shows it if need be, and focuses it
MUST_CHECK Status explorer_reveal(const CommandContext *cc);        // that, with the current file chosen
MUST_CHECK Status explorer_leave(const CommandContext *cc);         // gives the focus back to the window
MUST_CHECK Status explorer_next(const CommandContext *cc);          // the row below
MUST_CHECK Status explorer_previous(const CommandContext *cc);      // the row above
MUST_CHECK Status explorer_page_down(const CommandContext *cc);     // a panel of rows down
MUST_CHECK Status explorer_page_up(const CommandContext *cc);       // a panel of rows up
MUST_CHECK Status explorer_first(const CommandContext *cc);         // the first row
MUST_CHECK Status explorer_last(const CommandContext *cc);          // the last row
MUST_CHECK Status explorer_open(const CommandContext *cc);          // opens the file, or opens or closes the directory
MUST_CHECK Status explorer_close_dir(const CommandContext *cc);     // closes the directory, or the one it is in
MUST_CHECK Status explorer_new(const CommandContext *cc);           // `:explorer-new <directory>/` on the command line
MUST_CHECK Status explorer_rename(const CommandContext *cc);        // `:explorer-rename <entry>` on the command line
MUST_CHECK Status explorer_delete(const CommandContext *cc);        // `:explorer-delete` of the entry chosen
MUST_CHECK Status explorer_refresh(const CommandContext *cc);       // reads the tree again
MUST_CHECK Status explorer_toggle_hidden(const CommandContext *cc); // lists hidden entries, or not

// Typed commands. A relative name is taken from the root (the working
// directory before the explorer is first shown). The forms without `!` ask
// first, and refuse at once where the `!` form would fail for a reason they
// can see (a name that is taken, a directory that is not empty).
MUST_CHECK Status explorer_typed_new(const CommandContext *cc, Str argument);
MUST_CHECK Status explorer_typed_new_force(const CommandContext *cc, Str argument);
// Renames the entry chosen in the explorer.
MUST_CHECK Status explorer_typed_rename(const CommandContext *cc, Str argument);
MUST_CHECK Status explorer_typed_rename_force(const CommandContext *cc, Str argument);
// Deletes the entry named, or the one chosen in the explorer if none is.
MUST_CHECK Status explorer_typed_delete(const CommandContext *cc, Str argument);
MUST_CHECK Status explorer_typed_delete_force(const CommandContext *cc, Str argument);

#endif
