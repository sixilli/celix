// Popup: a framed box of text at the primary cursor, such as what a language
// server says of the thing under it (hover).
//
// The text is wrapped to the box (core/wrap). The box goes in the rows below
// the cursor's when they have room for all of it, or more room than those
// above; otherwise above. It is as wide as its longest line, up to
// POPUP_WIDTH_MAX and the screen, and as tall as its rows, up to
// POPUP_ROWS_MAX and the room there is; what does not fit is scrolled to.
// While it is up, keys go first to its own keymap (`[keys.popup]`, the
// popup_* commands); any key not bound there puts it away and then does what
// it always does. It is drawn in normal and select mode, and in insert mode
// beside the menu (editor/menu.h), from its top, on the side with more room,
// to say what is said of the item selected. It is `Editor.popup`.
//
// The other popup, `Editor.signature`, is the signature of the call being
// typed (what a language server says of it, with the parameter being written
// marked in `popup_active`): drawn in insert mode only, in the rows above the
// cursor's line, or above the menu where the menu is drawn above that line, and
// left up while typing goes on. Keys pass through it; whoever put it up
// (language_servers.c) puts it away when the cursor leaves the call. The two
// are shown and put away apart, so a signature and what is said of a
// completion item are up together; drawn together, neither covers the other
// or the menu, and one without room where it goes is not drawn.
//
// The text popup may instead be centred on the windows (popup_show_centred):
// it is then drawn whatever the cursor does, in normal and select mode, and
// put away by its keys as at the cursor.
//
// A dialog, `Editor.dialog`, is a question with answers to choose from: a
// centred box with the question's text and a row of buttons below it, the
// answers in the order given and then "Cancel", one of them chosen (the first
// to begin with) and drawn in `menu_selected`. While it is up it takes every
// key (`[keys.dialog]`, the dialog_* commands; any other key does nothing), in
// whatever mode, and it is drawn over everything else; the mouse and pastes
// are ignored. An answer is a typed command line, run as if typed after ":"
// when it is chosen; Cancel runs nothing. Either way the dialog goes first.
#ifndef CELIX_EDITOR_POPUP_H
#define CELIX_EDITOR_POPUP_H

#include "base/base.h"
#include "core/grid.h"
#include "core/markdown.h"
#include "core/rope.h"
#include "editor/view.h"
#include "mem/arena.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;

// The widest a box is drawn, frame included.
#define POPUP_WIDTH_MAX 80
// The most rows of text a box shows at once.
#define POPUP_ROWS_MAX 20
// How far apart tab stops are in a popup's text.
#define POPUP_TAB_WIDTH 4

// One popup: the text popup or the signature.
typedef struct Popup {
    bool shown;
    Rope text; // retained while shown; lines end in "\n"
    // The signature: the bytes of `text` drawn in `popup_active`, the byte
    // offset of the call's opening bracket, and the window and buffer it
    // was asked for.
    isize mark_from;
    isize mark_to;
    isize anchor;
    i32 window;
    i32 buffer;
    isize scroll; // rows of the wrapped text above the box's first
    // As the last frame drew it, for the commands that scroll: the rows of
    // text the box had room for (0 if it was not drawn), and how many rows
    // the text wrapped to.
    isize rows_shown;
    isize rows_total;
    i32 key_state; // the text popup: the position in the popup keymap
    // The document and the primary cursor's position when it was shown or
    // the last key was handled (popup_settle).
    const Document *doc;
    isize at;
    bool centred; // drawn in the middle of the windows, not at the cursor
    Arena arena;  // holds `spans`, reserved only when span_count > 0
    MarkdownSpan *spans;
    isize span_count;
} Popup;

// The most answers a question offers, Cancel not counted, and the longest
// label and command line an answer has.
#define POPUP_ANSWERS_MAX 3
#define POPUP_LABEL_MAX 40
#define POPUP_LINE_MAX 512

// An answer to a question, as popup_ask is given it.
typedef struct PopupAnswer {
    Str label; // on its button
    Str line;  // the typed command line it runs, without its ":"
} PopupAnswer;

typedef struct PopupChoice {
    char label[POPUP_LABEL_MAX];
    char line[POPUP_LINE_MAX];
} PopupChoice;

// The dialog: its text in `box`, which is centred, and its buttons; `cancel`
// is the index chosen by dialog_no (n / Esc / C-c), usually the last button.
typedef struct PopupDialog {
    Popup box;
    PopupChoice choices[POPUP_ANSWERS_MAX + 1];
    i32 count;
    i32 chosen;
    i32 cancel;
} PopupDialog;

// Shows `text`, which is not empty, in the text popup in place of anything
// shown there before, scrolled to its start. Any line break in it is taken
// for one.
MUST_CHECK Status popup_show(Editor *ed, Str text);
// Shows `text`, which is not empty and whose lines end in "\n", in the text
// popup with `spans` (`span_count` of them) styling its byte ranges.
MUST_CHECK Status popup_show_styled(Editor *ed, Str text, const MarkdownSpan *spans,
                                    isize span_count);
// Parses `markdown` (markdown_parse) and shows the result in the text popup,
// styled by its spans.
MUST_CHECK Status popup_show_markdown(Editor *ed, Str markdown);
// The same, centred on the windows.
MUST_CHECK Status popup_show_centred(Editor *ed, Str text);
// Asks `question`, which is not empty, in the dialog, in place of any
// question up before: `answers` are its first `count` buttons (1 to
// POPUP_ANSWERS_MAX), then Cancel. CX_ERR_OVERFLOW, and nothing asked, if a
// label or a line is longer than the dialog keeps.
MUST_CHECK Status popup_ask(Editor *ed, Str question, const PopupAnswer *answers, i32 count);
// The same, with all `count` buttons (1 to POPUP_ANSWERS_MAX + 1) given by
// the caller; `cancel` (0 to count - 1) is the button dialog_no chooses and
// may have an empty command line.
MUST_CHECK Status popup_ask_choices(Editor *ed, Str question, const PopupAnswer *answers, i32 count,
                                    i32 cancel);
// Shows `text`, which is not empty, as the signature of the call whose
// opening bracket is at `anchor` in the document being edited, in place of
// the signature shown before. [mark_from, mark_to) of `text` is drawn marked;
// `text` must not hold a line break or a carriage return before them, since
// those are taken for line breaks, which changes where the marks are.
MUST_CHECK Status popup_show_signature(Editor *ed, Str text, isize mark_from, isize mark_to,
                                       isize anchor);
// Puts the text popup away, if it is up.
void popup_hide(Editor *ed);
// Puts the signature away, if it is up.
void popup_hide_signature(Editor *ed);
// Puts the dialog away, if it is up, answering nothing.
void popup_hide_dialog(Editor *ed);
// Takes the document and the primary cursor as they are to be where the
// popups that are up belong: called after each key, so that popup_render can
// tell a move that no key made (an answer from a language server) and put
// them away.
void popup_settle(Editor *ed);

// Draws the popups that are up and drawn in the mode, beside `f->primary`, the
// primary cursor's cell (nothing if it is not visible), within the rows the
// windows have (editor_view_top, editor_view_height). In insert mode the text
// popup goes beside the menu as the last frame drew it (draw the menu first),
// and not without one. A box is not drawn without room for a frame and one row
// of text where it goes. The dialog is not drawn here: see
// popup_render_dialog.
MUST_CHECK Status popup_render(Editor *ed, Grid *g, LayerFrame *f);
// Draws the dialog, if it is up: last, over everything. With too few rows for
// its frame, a row of text and its buttons, the text is left out, and with
// too few for the buttons it is not drawn at all. `f` is not read.
MUST_CHECK Status popup_render_dialog(Editor *ed, Grid *g, LayerFrame *f);

// Commands, for the text popup. Each scrolls by half of the rows shown, and no
// further than the text goes.
MUST_CHECK Status popup_scroll_down(const CommandContext *cc);
MUST_CHECK Status popup_scroll_up(const CommandContext *cc);
MUST_CHECK Status popup_close(const CommandContext *cc);

// Commands, for the dialog: choose the first answer, Cancel, the answer
// chosen; and move the choice along the buttons, going round the ends.
MUST_CHECK Status popup_dialog_yes(const CommandContext *cc);
MUST_CHECK Status popup_dialog_no(const CommandContext *cc);
MUST_CHECK Status popup_dialog_accept(const CommandContext *cc);
MUST_CHECK Status popup_dialog_next(const CommandContext *cc);
MUST_CHECK Status popup_dialog_previous(const CommandContext *cc);

#endif
