// Theme: the styles the editor draws with. One struct of named styles; the
// renderer never chooses a colour itself.
//
// There are two built-in themes (ThemeBase), and each style of the one in
// use can be replaced by name. The names are of two kinds:
//
//   - what a piece of source text is: the scopes of syntax/scope.h
//     ("keyword", "function.builtin", "comment");
//   - a part of the editor's own interface, all beginning "ui."
//     ("ui.selection", "ui.statusline").
//
// Some names are a general form of others: "ui.cursor" is every cursor and
// "ui.cursor.primary" the main one, which "ui.cursor.normal" and
// "ui.cursor.select" tell by mode; "ui.statusline"
// is the row and the mode's name in it, which "ui.statusline.normal",
// ".insert" and ".select" tell by mode. Setting the general name sets the
// particular ones too, so set the general first.
//
// This module is the names and the colours. Reading them from a
// configuration file is config.c's.
#ifndef CELIX_EDITOR_THEME_H
#define CELIX_EDITOR_THEME_H

#include "core/grid.h"
#include "editor/diagnostics.h"
#include "syntax/scope.h"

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
    // A diagnostic, by severity: its mark in the gutter and its message.
    Style diagnostic[DIAGNOSTIC_SEVERITY_COUNT];
    // Laid over the text a diagnostic is about, as syntax styles are: only
    // the foreground (when not default) and the attributes are used.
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
    // the `cursorline` setting), the columns of the `rulers` setting, the
    // bracket that pairs with the one under the primary cursor, and every
    // match of the last search on screen.
    Style cursorline;
    Style ruler;
    Style cursor_match;
    Style search_match;
    // What each kind of source text looks like. Only the foreground and
    // the attributes are used, laid over the text's own style; a default
    // foreground leaves the colour alone.
    Style syntax[SCOPE_COUNT];
    // Which of the buffer line's two styles theme_set has been given (bit 0
    // the row, bit 1 the current name): theme_finish gives the others the
    // status line's.
    u32 bufferline_given;
} Theme;

// The themes that are built in.
typedef enum ThemeBase {
    // The dark colours of "One" (after vim-one and Atom's One Dark): fixed
    // colours, and a background of its own, so that it looks the same in
    // any terminal. The default.
    THEME_ONE_DARK,
    // Only attributes and the terminal's own 16 colours: it follows the
    // terminal's palette, light or dark, and leaves its background alone.
    THEME_TERMINAL
} ThemeBase;

// A built-in theme, as something to lay styles over with theme_set: call
// theme_finish when that is done.
Theme theme_base(ThemeBase base);
// "one-dark" or "terminal". False, and the default, for any other name.
bool theme_base_from_name(Str name, ThemeBase *out);

// The default theme, ready to draw with.
Theme theme_default(void);

typedef enum ThemeKey {
    THEME_KEY_SET,     // the style was put in place
    THEME_KEY_FINER,   // a finer form of a scope the editor knows
                       // ("keyword.control"): nothing is drawn that finely,
                       // so there is nothing to set, and nothing wrong
    THEME_KEY_UNKNOWN  // no such name
} ThemeKey;

// Replaces the style that goes by `key`, whole: what `style` leaves at its
// default is default afterwards, whatever the built-in theme had there.
// Two names are not whole styles: "ui.background" sets only the background
// that everything is drawn over, and "ui.text" leaves it alone.
ThemeKey theme_set(Theme *t, Str key, Style style);

// Call after the last theme_set: gives the buffer line the status line's
// styles where it was given none of its own ("ui.statusline" for the row,
// "ui.statusline.mode" for the current name), then gives the theme's
// background to every style that has none of its own, so that a theme with
// a background is drawn over all of the screen and not just under the text.
void theme_finish(Theme *t);

// A colour from how a theme writes one: a name ("red", "light-blue",
// "gray", "default"), "#rrggbb" or "#rgb" (each digit doubled: "#f80" is
// "#ff8800"), or a number from 0 to 255 for one of the
// terminal's 256 colours. False if it is none of these.
bool theme_color_from_name(Str name, Color *out);

// An attribute from its name: "bold", "dim", "italic", "underlined",
// "reversed", "crossed_out". False if there is no such attribute.
bool theme_attr_from_name(Str name, u32 *out);

#endif
