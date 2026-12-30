// Theme: the styles the editor draws with. One struct of named styles; the
// renderer never chooses a colour itself.
//
// There are three built-in themes (ThemeBase), and each style of the one in
// use can be replaced by name. The names are of two kinds:
//
//   - what a piece of source text is: any dotted name a highlight query
//     gives its captures ("keyword", "keyword.return",
//     "function.builtin"). Text a query names is drawn in the style of the
//     longest leading part of its name that the theme has, so a theme can be
//     as fine or as coarse as it likes. A name that syntax/scope.h knows by
//     another ("conditional" is "keyword") is that one.
//   - a part of the editor's own interface, all beginning "ui." but for
//     those of diagnostics and the diff gutter ("ui.selection",
//     "ui.statusline", "error", "diagnostic.error", "diff.plus").
//
// Some names of the interface are a general form of others: "ui.cursor" is
// every cursor and "ui.cursor.primary" the main one, which
// "ui.cursor.normal" and "ui.cursor.select" tell by mode; "ui.statusline"
// is the row and the mode's name in it, which "ui.statusline.normal",
// ".insert" and ".select" tell by mode. Setting the general name sets the
// particular ones too, so set the general first.
//
// This module is the names and the colours. Reading them from a file, and
// finding a theme by name, is config.c's.
#ifndef CELIX_EDITOR_THEME_H
#define CELIX_EDITOR_THEME_H

#include "core/diff.h"
#include "core/grid.h"
#include "editor/diagnostics.h"

// The most names of source text a theme can style, plain text (index 0)
// included, and the most bytes their names can take together. A value of a
// syntax highlight is an index below THEME_SCOPES_MAX, so it fits a byte.
#define THEME_SCOPES_MAX 256
#define THEME_SCOPE_TEXT_MAX 4096

// A name of source text and its style. Only the foreground, the attributes
// and the underline's colour are used, laid over the text's own style; a
// default foreground leaves the colour alone.
typedef struct ThemeScope {
    Style style;
    u16 at; // the name: `len` bytes of the theme's `scope_text` from here
    u16 len;
} ThemeScope;

typedef struct Theme {
    Style text;
    Style selection;
    Style cursor;           // the primary cursor's character
    Style cursor_secondary; // every other cursor's
    Style line_number;
    Style line_number_current;
    Style past_end; // the marker on screen rows below the last line
    Style overflow; // the marks where a line runs off the left or right of the view
    Style status;
    Style status_mode;
    Style message;
    Style message_warning;
    Style message_error;
    Style picker_border;
    Style picker_selected; // the row of the item that Enter would choose
    Style picker_match;    // added to the letters that matched what was typed
    Style info;            // a box of hints (which keys do what): its frame and text
    Style info_key;        // the keys in it
    Style popup;           // a box of text at the cursor (editor/popup.h): its text
    Style popup_border;    // and its frame
    Style popup_active;    // the part of its text that is marked (the parameter being written)
    Style menu;            // a list at the cursor (editor/menu.h): its rows
    Style menu_selected;   // and the row of the item that accepting would choose
    Style bufferline;        // the row of open buffers' names
    Style bufferline_active; // the name of the buffer being edited, in that row
    // What differs in insert and select mode: the mode's name in the status
    // line (`status_mode` is normal mode's), and, in select mode, the
    // primary cursor's character (`cursor` is normal mode's). Insert mode
    // shows the terminal's own cursor, so it has no cursor style.
    Style status_insert;
    Style status_select;
    Style cursor_select;
    // The diff gutter's marks, by DiffMark ("diff.plus", "diff.delta",
    // "diff.minus"); nothing is drawn for DIFF_MARK_NONE.
    Style diff[DIFF_MARK_COUNT];
    // A diagnostic, by severity: its mark in the gutter and its message.
    Style diagnostic[DIAGNOSTIC_SEVERITY_COUNT];
    // Laid over the text a diagnostic is about, as syntax styles are: only
    // the foreground (when not default), the attributes and the underline's
    // colour are used.
    Style diagnostic_text[DIAGNOSTIC_SEVERITY_COUNT];
    // Laid over the text a server calls unnecessary (unused, unreachable) or
    // deprecated, after the style of its severity, in the same way.
    Style diagnostic_unnecessary;
    Style diagnostic_deprecated;
    // Laid over the stand-in drawn for a character with no width of its own
    // (a control character, a byte order mark) or for bytes that are not
    // UTF-8, as syntax styles are.
    Style control;
    // Laid over the marks of the `whitespace` setting and the guides of the
    // `indent-guides` setting in the same way.
    Style whitespace;
    Style indent_guide;
    // The labels `goto_word` draws over the words on screen: drawn as they
    // are, not laid over the text.
    Style jump_label;
    // Laid over the text with style_over, so that what they leave at the
    // default shows what is beneath: the line of the primary cursor (with
    // the `cursorline` setting), its column (with the `cursorcolumn`
    // setting), the columns of the `rulers` setting, the bracket that pairs
    // with the one under the primary cursor, and every match of the last
    // search on screen.
    Style cursorline;
    Style cursorcolumn;
    Style ruler;
    Style cursor_match;
    Style search_match;
    // Inlay hints, laid over the text's style with style_over, and the one
    // for a hint's kind, where it is given, laid over that.
    Style inlay_hint;
    Style inlay_hint_type;
    Style inlay_hint_parameter;
    // The text of a line's diagnostic drawn after it (`inline-diagnostics`),
    // by severity, laid with style_over over its `diagnostic` style: as that
    // is, where this leaves it at the default.
    Style inline_diagnostic[DIAGNOSTIC_SEVERITY_COUNT];
    // Unmatched text while `flash` is active: muted monochrome laid over
    // the text, defaulting to the theme's `comment` foreground.
    Style jump_backdrop;
    // Which derived styles theme_set has been given (bit 0: the buffer
    // line's row, bit 1: its current name, bit 2: `jump_backdrop`):
    // theme_finish fills in the rest from status/comment.
    u32 bufferline_given;
    // What each kind of source text looks like, by name: entries 1 to
    // `scope_count` - 1 in the order they were first set. Entry 0 is
    // plain text, and styles nothing.
    i32 scope_count;
    i32 scope_text_len;
    ThemeScope scopes[THEME_SCOPES_MAX];
    char scope_text[THEME_SCOPE_TEXT_MAX];
} Theme;

// The themes that are built in.
typedef enum ThemeBase {
    // The dark colours of "One" (after vim-one and Atom's One Dark): fixed
    // colours, and a background of its own, so that it looks the same in
    // any terminal. The default.
    THEME_ONE_DARK,
    // Only attributes and the terminal's own 16 colours: it follows the
    // terminal's palette, light or dark, and leaves its background alone.
    THEME_TERMINAL,
    // Dark text on a warm white, in fixed colours of this project's own.
    THEME_PAPER,
    THEME_BASE_COUNT
} ThemeBase;

// A built-in theme, as something to lay styles over with theme_set: call
// theme_finish when that is done.
Theme theme_base(ThemeBase base);
// "one-dark", "terminal" or "paper". False, and the default, for any other
// name.
bool theme_base_from_name(Str name, ThemeBase *out);
// The name a built-in theme goes by.
const char *theme_base_name(ThemeBase base);

// The default theme, ready to draw with.
Theme theme_default(void);

typedef enum ThemeKey {
    THEME_KEY_SET,     // the style was put in place
    THEME_KEY_UNKNOWN, // no such name: one of the interface's that is not
                       // known, or not a name at all
    THEME_KEY_FULL     // a new name of source text, and there is no room
                       // for it (THEME_SCOPES_MAX, THEME_SCOPE_TEXT_MAX)
} ThemeKey;

// Replaces the style that goes by `key`, whole: what `style` leaves at its
// default is default afterwards, whatever the built-in theme had there.
// Two names are not whole styles: "ui.background" sets only the background
// that everything is drawn over, and "ui.text" leaves it alone. A name of
// source text is any dotted name not of the interface ("ui", "diagnostic"
// and "diff" and the names under them), each of its parts letters, digits,
// "_" or "-".
ThemeKey theme_set(Theme *t, Str key, Style style);

// The style that goes by `key` in a finished theme: one of the interface's,
// or of source text as theme_scope_for finds it (so "keyword.control" is
// "keyword" in a theme with only that). False, and the style of plain source
// text, if the theme has no such name.
bool theme_style(const Theme *t, Str key, Style *out);

// Call after the last theme_set: gives the buffer line the status line's
// styles where it was given none of its own ("ui.statusline" for the row,
// "ui.statusline.mode" for the current name), then gives the theme's
// background to every style that has none of its own, so that a theme with
// a background is drawn over all of the screen and not just under the text.
void theme_finish(Theme *t);

// Which of the theme's styles of source text (an index into `scopes`) a
// highlight query's capture name is drawn in: the style of the name
// itself, or else of the longest leading part of it that the theme has, a
// part that syntax/scope.h knows by another name counting as that name. 0,
// plain text, if none. Its cost grows with the theme's names: ask it once
// for each capture of a query, not for each piece of text drawn.
u8 theme_scope_for(const Theme *t, Str name);

// A colour from how a theme writes one: a name ("red", "light-blue",
// "gray", "default"), "#rrggbb" or "#rgb" (each digit doubled: "#f80" is
// "#ff8800"), or a number from 0 to 255 for one of the
// terminal's 256 colours. False if it is none of these.
bool theme_color_from_name(Str name, Color *out);

// An attribute from its name: "bold", "dim", "italic", "underlined",
// "reversed", "crossed_out". False if there is no such attribute.
bool theme_attr_from_name(Str name, u32 *out);

// The attribute of an underline from the name of its shape: "line",
// "curl", "dotted", "dashed", "double". False if there is no such shape.
bool theme_underline_from_name(Str name, u32 *out);

#endif
