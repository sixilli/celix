// EditorConfig: reading the text of an .editorconfig file and matching its
// section globs against a file's path. Pure: the caller finds and reads the
// files, nearest first, stopping after one that says `root = true`
// (editorconfig_is_root); it then applies them, farthest first, to one
// EditorconfigProps, so that a nearer file, and a later section of a file,
// wins; and settles the result (editorconfig_settle).
//
// Keys and values are not case sensitive. Lines that are blank or start with
// '#' or ';' are comments. Unknown keys are ignored.
#ifndef CELIX_CORE_EDITORCONFIG_H
#define CELIX_CORE_EDITORCONFIG_H

#include "base/base.h"

typedef enum EditorconfigStyle {
    EDITORCONFIG_STYLE_NONE,
    EDITORCONFIG_STYLE_TAB,
    EDITORCONFIG_STYLE_SPACE
} EditorconfigStyle;

typedef enum EditorconfigEol {
    EDITORCONFIG_EOL_NONE,
    EDITORCONFIG_EOL_LF,
    EDITORCONFIG_EOL_CRLF,
    EDITORCONFIG_EOL_CR
} EditorconfigEol;

typedef enum EditorconfigCharset {
    EDITORCONFIG_CHARSET_NONE,
    EDITORCONFIG_CHARSET_UTF8,
    EDITORCONFIG_CHARSET_UTF8_BOM,
    EDITORCONFIG_CHARSET_OTHER
} EditorconfigCharset;

typedef enum EditorconfigFlag {
    EDITORCONFIG_FLAG_NONE,
    EDITORCONFIG_FLAG_FALSE,
    EDITORCONFIG_FLAG_TRUE
} EditorconfigFlag;

// What the files ask for. Every field is 0 where nothing is asked; "unset" in
// a file takes back what an earlier file or section asked. `indent_size` is
// EDITORCONFIG_INDENT_TAB for "tab" until editorconfig_settle.
typedef struct EditorconfigProps {
    i32 indent_style;             // EditorconfigStyle
    i32 indent_size;              // spaces in a level of indentation
    i32 tab_width;                // columns a tab is
    i32 end_of_line;              // EditorconfigEol
    i32 charset;                  // EditorconfigCharset
    i32 insert_final_newline;     // EditorconfigFlag
    i32 trim_trailing_whitespace; // EditorconfigFlag
} EditorconfigProps;

#define EDITORCONFIG_INDENT_TAB 0x7FFF

// What reading one file found wrong, for the caller to say: how many lines
// or values were not understood, and the first such line, counting from 1.
typedef struct EditorconfigReport {
    isize problems;
    isize first_problem_line;
} EditorconfigReport;

// True if `pattern`, the text between the brackets of a section header,
// matches `path`: the file's path below the directory of the .editorconfig
// file, with '/' between its steps. A pattern with no '/' matches at any
// depth. Letter case matters.
//
//   *         any run of characters except '/'
//   **        any run of characters
//   ?         any one character except '/'
//   [seq]     one of these characters; [a-z] a range
//   [!seq]    one that is not among them
//   {a,b,c}   any of these, each a pattern; {1..9} a whole number in the
//             range (a single choice, {a}, is the text itself)
//   \x        the character x
bool editorconfig_match(Str pattern, Str path);

// True if the text, before any section, says `root = true`.
bool editorconfig_is_root(Str text);

// Adds to `props` what the sections of `text` that match `path` (as for
// editorconfig_match) say; a property named again replaces what was there.
EditorconfigReport editorconfig_apply(Str text, Str path, EditorconfigProps *props);

// Settles what follows from several properties together, once every file
// has been applied: indent_size "tab" takes tab_width; indent_size left
// unasked under tab indentation takes tab_width; and tab_width left unasked
// takes indent_size.
void editorconfig_settle(EditorconfigProps *props);

#endif
