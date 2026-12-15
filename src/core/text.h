// Text: reading a rope as text rather than as bytes. Code points, grapheme
// clusters, lines and display columns at a byte position.
//
// This is where the rope (which knows only bytes and newlines) meets the
// Unicode modules (which know only contiguous strings). Motions, rendering
// and selections build on these functions and never touch chunks directly.
//
// All positions are byte offsets and are expected to lie on grapheme
// cluster boundaries unless stated.
#ifndef CELIX_CORE_TEXT_H
#define CELIX_CORE_TEXT_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "core/utf8.h"
#include "mem/arena.h"

// --- Code points -----------------------------------------------------------

// The code point starting at `at`. Requires 0 <= at < r.len.
Utf8Decoded text_codepoint_at(Rope r, isize at);
// Start of the code point that ends at `at`. Requires 0 < at <= r.len.
isize text_prev_codepoint(Rope r, isize at);

// --- Grapheme clusters -------------------------------------------------------

// End of the cluster starting at `at`; r.len if `at` is at the end.
isize text_next_grapheme(Rope r, isize at);
// Start of the cluster ending at `at`; 0 if `at` is at the start.
isize text_prev_grapheme(Rope r, isize at);
// Start of the cluster that holds the byte at `at`, which may be any byte
// of the text: for a position kept from before the text changed, which need
// no longer lie on a boundary. Past the end of the text, its end.
isize text_cluster_start(Rope r, isize at);

// Clusters longer than this many bytes are split, so that no input can make
// a single step unbounded. Real text is nowhere near it.
#define TEXT_CLUSTER_MAX 4096

// The bytes [from, to) as one string: a view straight into the rope when
// they lie within one chunk, otherwise a copy in `buf` (cut short at a
// code-point boundary if `buf` is too small).
// Requires 0 <= from <= to <= r.len.
Str text_slice(Rope r, isize from, isize to, u8 *buf, isize cap);

// --- Lines -------------------------------------------------------------------

// Start of the line containing `at`.
isize text_line_start(Rope r, isize at);
// End of the text of the line containing `at`: just before its line break
// ("\n" or "\r\n"), or r.len on the last line.
isize text_line_end(Rope r, isize at);
// Start of the next line; r.len if `at` is on the last line.
isize text_next_line_start(Rope r, isize at);
// Start of the last line that holds anything: of the line before the empty
// one that a final line break leaves, or of the only line.
isize text_last_line_start(Rope r);
// End of the indentation of the line containing `at`: the run of spaces and
// tabs it begins with, which is [text_line_start, text_indent_end). That is
// the first character that is not blank, or the end of the line if there is
// none.
isize text_indent_end(Rope r, isize at);
// Start of the run of spaces and tabs the line containing `at` ends with,
// before its line break: [text_trailing_start, text_line_end). The end of
// the line if it ends in neither; its start if it holds nothing else.
isize text_trailing_start(Rope r, isize at);
// True if the line containing `at` has nothing on it but characters of
// class CHAR_SPACE (see text_char_class), or nothing at all.
bool text_line_is_blank(Rope r, isize at);

// The unit of indentation the text is written with, judged from its first
// TEXT_INDENT_SAMPLE_LINES lines: 0 for a tab, or a number of spaces from 1
// to TEXT_INDENT_DETECT_MAX. False, with `*out_indent` 0, when those lines
// give no evidence. A tab wins if more lines begin with one than with a
// space; otherwise the step by which a line most often goes deeper in spaces
// than the one before it, the smaller on a tie. Blank lines, lines that
// begin with spaces and then a tab, and lines whose first character that is
// not blank is `*` (the middle of a block comment) are not counted.
#define TEXT_INDENT_SAMPLE_LINES 500
#define TEXT_INDENT_DETECT_MAX 8
bool text_detect_indent(Rope r, i32 *out_indent);

// True if a NUL byte is among the first TEXT_BINARY_SAMPLE bytes: the text
// is most likely not text at all.
#define TEXT_BINARY_SAMPLE 8192
bool text_is_binary(Rope r);

// True if the whole text is well-formed UTF-8. Each leaf is checked on its
// own: a rope of valid text never has a leaf that starts inside a code point.
bool text_is_utf8(Rope r);

// The hash of the whole text's bytes (core/hash), whatever its leaves.
u64 text_hash(Rope r);

// --- Line endings ---------------------------------------------------------------

// How a text ends its lines. A lone carriage return in a text is not a line
// break (lines are counted by line feeds); in text coming in from outside it
// is one (text_convert_line_breaks).
typedef enum TextLineEnding { TEXT_LINE_ENDING_LF, TEXT_LINE_ENDING_CRLF } TextLineEnding;

// What a text with no line break to go by uses: "\r\n" on Windows, "\n"
// elsewhere, as Helix and Neovim do.
#define TEXT_LINE_ENDING_NATIVE (CX_CRLF_NATIVE ? TEXT_LINE_ENDING_CRLF : TEXT_LINE_ENDING_LF)

// The line ending of the text's first line break; `none` if it has none.
TextLineEnding text_detect_line_ending(Rope r, TextLineEnding none);
// The bytes of a line break: "\n" or "\r\n".
Str text_line_ending_str(TextLineEnding ending);
// `s` with every line break in it, "\r\n", "\n" or a lone "\r", written as
// `ending`: `s` itself when there is none to change, otherwise a copy built
// in `a`.
MUST_CHECK Status text_convert_line_breaks(Arena *a, Str s, TextLineEnding ending, Str *out);
// The changes, built in `a`, that tidy a text for saving: with `trim`, the
// spaces and tabs before each line break and at the end of the text are
// taken out; with `final_newline`, `eol` is added to a text that does not end
// in a line break (once any trailing blanks are gone), unless nothing is
// left of it. An identity change if there is nothing to do.
MUST_CHECK Status text_tidy_changes(Arena *a, Rope r, bool trim, bool final_newline, Str eol,
                                    ChangeSet *out);

// --- Display columns -----------------------------------------------------------

// How the columns of text are counted, as the terminal draws it: a tab
// reaches to the next multiple of `tab_width` (at least 1), and a character
// of East Asian ambiguous width takes two columns if `ambiguous_wide`
// (grapheme_width). Everything that turns text into columns takes one.
typedef struct TextColumns {
    i32 tab_width;
    bool ambiguous_wide;
} TextColumns;

static inline bool text_columns_eq(TextColumns a, TextColumns b) {
    return a.tab_width == b.tab_width && a.ambiguous_wide == b.ambiguous_wide;
}

// Columns the cluster [from, to) takes when drawn starting at `column`: its
// display width, except that a tab reaches to the next tab stop, and a
// cluster with no width of its own (a control character, a byte order mark,
// a stray combining mark) takes one, where a stand-in for it is drawn.
isize text_cluster_columns(Rope r, isize from, isize to, isize column, TextColumns cols);

// A walk over a text a cluster at a time (text_step), which keeps the chunk
// it last looked in: a run of ASCII then costs no lookup in the rope per
// character. Made by text_walk; for one rope, which must not change while
// it is walked.
typedef struct TextWalk {
    Rope r;
    Str chunk;
    isize chunk_start;
} TextWalk;

static inline TextWalk text_walk(Rope r) {
    TextWalk w = {r, {0}, 0};
    return w;
}

// The end of the cluster starting at `pos` (which is before the end of the
// text), as text_next_grapheme gives it, with the columns it takes drawn from
// `column` in `*out_columns`, as text_cluster_columns counts them. A byte
// below 0x80 followed by another is a cluster of its own (but for "\r\n"),
// one column wide unless it is a tab: that much is read straight from the
// chunk.
static inline isize text_step(TextWalk *w, isize pos, isize column, TextColumns cols,
                              isize *out_columns) {
    isize i = pos - w->chunk_start, next;
    if (i < 0 || i >= w->chunk.len - 1) {
        w->chunk = rope_chunk_at(w->r, pos, &w->chunk_start);
        i = pos - w->chunk_start;
    }
    if (i < w->chunk.len - 1) {
        u8 c = w->chunk.ptr[i], after = w->chunk.ptr[i + 1];
        if (c < 0x80 && after < 0x80 && !(c == '\r' && after == '\n')) {
            *out_columns = c != '\t'           ? 1
                           : cols.tab_width > 0 ? cols.tab_width - column % cols.tab_width
                                                : 1;
            return pos + 1;
        }
    }
    next = text_next_grapheme(w->r, pos);
    *out_columns = text_cluster_columns(w->r, pos, next, column, cols);
    return next;
}

// Steps from `pos`, a cluster start at column `*io_column` of its line, over
// whole clusters until `stop` (a cluster reaching past it is not stepped
// over) or the first cluster that reaches past column `target`, which is
// then the one that covers it. Returns where it stopped, and its column in
// `*io_column`. Costs time proportional to the distance walked, a small
// part of that for ASCII (text_step).
isize text_column_walk(Rope r, isize pos, isize stop, isize target, TextColumns cols,
                       isize *io_column);

// Column of `at` within its line, counting from 0, with wide characters
// counting 2 and a tab advancing to the next tab stop.
// Costs time proportional to the distance from the start of the line
// (text_column_walk); core/column_index keeps what it found for the next.
isize text_column_at(Rope r, isize at, TextColumns cols);
// The position on the line starting at `line_start` that is at `column`, or
// the nearest cluster boundary before it; the end of the line if the line is
// shorter.
isize text_at_column(Rope r, isize line_start, isize column, TextColumns cols);

// --- Character classes -----------------------------------------------------------

typedef enum CharClass {
    CHAR_EOL,   // line feed, carriage return
    CHAR_SPACE, // spaces and tabs
    CHAR_WORD,  // letters, digits, marks, underscore and other connectors
    CHAR_PUNCT  // everything else
} CharClass;

CharClass text_char_class(u32 codepoint);

// The start of the run of word characters (CHAR_WORD) that ends at `at`, as
// far as the word being typed reaches back: `at` itself if what comes before
// it is not one.
isize text_word_start(Rope r, isize at);

// What kind of thing a word motion sees at a code point: TEXT_WORD_BLANK for
// spaces and tabs, TEXT_WORD_BREAK for line breaks, otherwise a value shared
// by characters that belong to the same kind of word. With `big`, all
// non-blank characters are one kind.
enum { TEXT_WORD_BREAK = -1, TEXT_WORD_BLANK = 0 };
int text_word_kind(u32 codepoint, bool big);

// The upper- or lower-case form of a code point; the code point itself if
// it has none. One code point in, one out: the few characters whose other
// case is longer (German sharp s) are left as they are.
u32 text_to_upper(u32 codepoint);
u32 text_to_lower(u32 codepoint);

#endif
