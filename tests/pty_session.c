// Runs a scripted session of the editor in a pseudo-terminal and says what
// was on the screen: the editor as a person at a terminal meets it. The
// terminal is tests/pty_host.c's; this program types what the script says,
// interprets what the editor writes as a terminal would, and prints the
// screen as rows of text.
//
//   pty_session HOST PROGRAM SOURCE SCRIPT
//
// HOST is the built pty_host, PROGRAM the built editor, SOURCE the root of
// the source tree (for `copy`), SCRIPT the session to run. The session gets
// a directory of its own, `celix_sessions/<script's name>` under the
// directory this program is run in, emptied first, with two directories in
// it: `home`, which the host makes the editor's home, configuration, data
// and state directory, and `work`, the directory the editor runs in and,
// holding a `.celix` directory, its workspace.
// Nothing outside it is read but SOURCE and nothing outside it is written.
//
// A script is lines, each a word and its argument. In an argument `\e` is
// escape, `\r` `\n` `\t` `\\` as in C, `\xHH` a byte, `\s` a space (for one
// at an end), and these stand for paths, written with `/`:
//   {work} {home}   the session's two directories
//   {src} {bin}     SOURCE; the directory PROGRAM is in
//   {exe}           what ends a program's name here (".exe" or nothing)
//   {path} {:}      PATH as it is now; what separates its directories
// A NAME is a path in `work` unless it is absolute.
//
//   # ...                a comment
//   write NAME TEXT      makes a file holding TEXT
//   repeat NAME N TEXT   makes a file holding TEXT N times; {i} in TEXT is
//                        the count, from 1
//   copy FROM NAME       copies SOURCE/FROM
//   remove NAME          removes a file
//   run PROGRAM ARG...   runs a program in `work`, split at spaces, and
//                        waits for it; fails unless it ends with 0
//   env VAR VALUE        sets an environment variable for what is started
//   size COLUMNS ROWS    the terminal's size (80 by 24 to begin with), also
//                        while the editor runs
//   answer on|off        whether the terminal answers the editor's
//                        questions about itself as xterm does (on)
//   start ARGUMENT...    starts PROGRAM with the arguments, split at spaces
//   type TEXT            types TEXT, in one write; `\E` in it is the Escape
//                        key as a person presses it: the write ends with
//                        it and the rest follows 60 ms later (`\e` and a
//                        key in one write are that key with Alt)
//   wait TEXT            until TEXT is on the screen
//   gone TEXT            until TEXT is not on the screen
//   settle [MS]          until nothing has been written for MS (200)
//   sleep MS
//   screen [LABEL]       prints the screen
//   frames [rows]        from now on, prints for each write the editor makes
//                        when it came (from this word on) and what it did:
//                        characters shown where there were none, characters
//                        replaced or erased, cells only recoloured, and how
//                        many colours of text the screen has then; with
//                        `rows`, also the rows where characters were replaced
//   steady FROM TO       fails if a cell of rows FROM to TO no longer shows
//                        the first character a write showed in it since
//                        `frames`: text that moved after it was drawn
//   looks                prints which cells have a background or are
//                        reversed, a letter for each look
//   raw                  prints the last bytes the editor wrote
//   expect TEXT          fails unless TEXT is on the screen
//   refuse TEXT          fails if TEXT is on the screen
//   hangup, term         as pty_host has them
//   kill                 ends the editor at once, as a power cut would
//   end [TEXT]           waits for the editor to end; with TEXT, fails
//                        unless the host's report holds it ("exit 0")
//   file-is NAME TEXT    fails unless the file holds exactly TEXT
//   file-has NAME TEXT   fails unless the file holds TEXT somewhere
//   no-file NAME         fails if the file exists
//   show NAME            prints the file's first bytes
//   list                 prints every file of the session's directory
//
// `wait`, `gone` and `end` give up after 20 seconds and fail. After `wait`
// and `settle` the time since the last `type` is printed. A failure prints
// the screen and the session goes on. Ends with 0 if nothing failed, 1 if
// something did, 77 where the system has no pseudo-terminal, 2 if the
// session could not be run at all.
#include "core/grapheme.h"
#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"
#include "port/clock.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ESC_BYTE 0x1B
#define SESSION_WAIT_MS 20000
#define SESSION_NO_PTY 77
#define CELL_BYTES 31
#define LOOK_REVERSE 0x80000000u

// ---------------------------------------------------------------------------
// The terminal: a grid of cells, a cursor, and the part of xterm's language
// that the editor and the Windows pseudo-console write. What it does not
// know it notes in `unknown` and passes over.
// ---------------------------------------------------------------------------

typedef struct Cell {
    u8 text[CELL_BYTES];
    u8 len;    // 0: blank
    i32 width; // 0: the second column of the wide cell before
    u32 look;  // 0: default background, not reversed
    u32 fg;    // 0: default foreground
} Cell;

typedef struct Screen {
    Arena *arena;
    Cell *cells;
    i32 cols, rows;
    i32 x, y;
    i32 saved_x, saved_y;
    i32 top, bottom; // the scrolling region, rows inclusive
    bool wrap_next;  // the last column was written: the next cell wraps first
    bool autowrap;
    bool cursor_shown;
    u32 look;
    u32 fg;
    StrBuf pending; // the start of a sequence whose end has not come yet
    StrBuf unknown;
    StrBuf reply; // answers to the program's questions, to be typed
    bool answer;
} Screen;

static Cell *screen_cell(Screen *s, i32 x, i32 y) {
    return &s->cells[(isize)y * s->cols + x];
}

static void screen_blank(Screen *s, i32 x0, i32 y, i32 x1) {
    i32 x;
    for (x = x0; x < x1 && x < s->cols; x++) {
        Cell *c = screen_cell(s, x, y);
        c->len = 0;
        c->width = 1;
        c->look = s->look;
        c->fg = 0;
    }
}

// Makes the grid `cols` by `rows`, keeping what fits of what was drawn.
static bool screen_resize(Screen *s, i32 cols, i32 rows) {
    Cell *old = s->cells;
    i32 old_cols = s->cols, old_rows = s->rows, x, y;
    u32 look = s->look;
    Cell *cells = arena_push_zero(s->arena, (usize)cols * (usize)rows * sizeof *cells, 8);
    if (!cells) return false;
    s->cells = cells;
    s->cols = cols;
    s->rows = rows;
    s->look = 0;
    for (y = 0; y < rows; y++) {
        screen_blank(s, 0, y, cols);
        for (x = 0; old && y < old_rows && x < old_cols && x < cols; x++) {
            *screen_cell(s, x, y) = old[(isize)y * old_cols + x];
        }
    }
    s->look = look;
    s->top = 0;
    s->bottom = rows - 1;
    if (s->x >= cols) s->x = cols - 1;
    if (s->y >= rows) s->y = rows - 1;
    s->wrap_next = false;
    return true;
}

// Moves rows `from`..`bottom` up by `n` (n > 0) or rows `from`..`bottom`
// down by `-n`, blanking what is uncovered.
static void screen_scroll(Screen *s, i32 from, i32 n) {
    i32 y;
    if (n > 0) {
        for (y = from; y <= s->bottom; y++) {
            if (y + n <= s->bottom) {
                memcpy(screen_cell(s, 0, y), screen_cell(s, 0, y + n),
                       (usize)s->cols * sizeof(Cell));
            } else {
                screen_blank(s, 0, y, s->cols);
            }
        }
    } else {
        for (y = s->bottom; y >= from; y--) {
            if (y + n >= from) {
                memcpy(screen_cell(s, 0, y), screen_cell(s, 0, y + n),
                       (usize)s->cols * sizeof(Cell));
            } else {
                screen_blank(s, 0, y, s->cols);
            }
        }
    }
}

static void screen_line_feed(Screen *s) {
    if (s->y == s->bottom) {
        screen_scroll(s, s->top, 1);
    } else if (s->y < s->rows - 1) {
        s->y++;
    }
}

static void screen_put(Screen *s, Str cluster) {
    i32 width = grapheme_width(cluster, false);
    Cell *c;
    if (width <= 0) {
        // A mark that joins what is before it.
        if (s->x > 0 || s->wrap_next) {
            c = screen_cell(s, s->wrap_next ? s->x : s->x - 1, s->y);
            if (c->len + cluster.len <= CELL_BYTES) {
                memcpy(c->text + c->len, cluster.ptr, (usize)cluster.len);
                c->len = (u8)(c->len + cluster.len);
            }
        }
        return;
    }
    if (width > s->cols) return;
    if (s->autowrap && (s->wrap_next || s->x + width > s->cols)) {
        s->x = 0;
        screen_line_feed(s);
    } else if (s->x + width > s->cols) {
        s->x = s->cols - width;
    }
    s->wrap_next = false;
    c = screen_cell(s, s->x, s->y);
    c->len = (u8)(cluster.len <= CELL_BYTES ? cluster.len : 0);
    memcpy(c->text, cluster.ptr, c->len);
    c->width = width;
    c->look = s->look;
    c->fg = s->fg;
    if (width == 2) {
        c[1].len = 0;
        c[1].width = 0;
        c[1].look = s->look;
        c[1].fg = s->fg;
    }
    s->x += width;
    if (s->x >= s->cols) {
        s->x = s->cols - 1;
        s->wrap_next = true;
    }
}

typedef struct Csi {
    u8 prefix; // one of < = > ? or 0
    u8 middle; // the last intermediate byte, or 0
    u8 final;
    i32 p[32];
    bool sub[32]; // the parameter followed a colon
    i32 n;
} Csi;

static i32 csi_get(const Csi *c, i32 i, i32 otherwise) {
    return i < c->n && c->p[i] > 0 ? c->p[i] : otherwise;
}

static void screen_sgr(Screen *s, const Csi *c) {
    i32 i;
    if (c->n == 0) s->look = s->fg = 0;
    for (i = 0; i < c->n; i++) {
        i32 v = c->p[i], subs = 0;
        while (i + 1 + subs < c->n && c->sub[i + 1 + subs]) subs++;
        if (v == 0) {
            s->look = s->fg = 0;
        } else if (v == 39) {
            s->fg = 0;
        } else if (v >= 30 && v <= 37) {
            s->fg = (u32)(v - 30 + 1);
        } else if (v >= 90 && v <= 97) {
            s->fg = (u32)(v - 90 + 9);
        } else if (v == 38 && subs == 0 && i + 1 < c->n) {
            i32 used = c->p[i + 1] == 5 ? 2 : 4;
            if (i + used < c->n) {
                s->fg = used == 2 ? (u32)c->p[i + 2] + 1
                                  : 0x1000000U | ((u32)c->p[i + 2] & 255) << 16 |
                                        ((u32)c->p[i + 3] & 255) << 8 | ((u32)c->p[i + 4] & 255);
            }
            i += used;
        } else if (v == 38 && subs >= 2) {
            s->fg = c->p[i + 1] == 5
                        ? (u32)c->p[i + 2] + 1
                        : 0x1000000U | ((u32)c->p[i + subs - 2] & 255) << 16 |
                              ((u32)c->p[i + subs - 1] & 255) << 8 | ((u32)c->p[i + subs] & 255);
        } else if (v == 7) {
            s->look |= LOOK_REVERSE;
        } else if (v == 27) {
            s->look &= ~LOOK_REVERSE;
        } else if (v == 49) {
            s->look &= LOOK_REVERSE;
        } else if (v >= 40 && v <= 47) {
            s->look = (s->look & LOOK_REVERSE) | (u32)(v - 40 + 1);
        } else if (v >= 100 && v <= 107) {
            s->look = (s->look & LOOK_REVERSE) | (u32)(v - 100 + 9);
        } else if ((v == 38 || v == 48 || v == 58) && subs == 0 && i + 1 < c->n) {
            i32 used = c->p[i + 1] == 5 ? 2 : 4;
            if (v == 48 && i + used < c->n) {
                u32 color = used == 2 ? (u32)c->p[i + 2] + 1
                                      : 0x1000000U | ((u32)c->p[i + 2] & 255) << 16 |
                                            ((u32)c->p[i + 3] & 255) << 8 |
                                            ((u32)c->p[i + 4] & 255);
                s->look = (s->look & LOOK_REVERSE) | color;
            }
            i += used;
        } else if (v == 48 && subs >= 2) {
            u32 color = c->p[i + 1] == 5 ? (u32)c->p[i + 2] + 1
                                         : 0x1000000U | ((u32)c->p[i + subs - 2] & 255) << 16 |
                                               ((u32)c->p[i + subs - 1] & 255) << 8 |
                                               ((u32)c->p[i + subs] & 255);
            s->look = (s->look & LOOK_REVERSE) | color;
        }
        i += subs;
    }
}

static void screen_note(Screen *s, const char *what, Str bytes) {
    isize i;
    Status st = CX_OK;
    if (s->unknown.len > 4000) return;
    st = strbuf_appendf(&s->unknown, "%s", what);
    for (i = 0; st == CX_OK && i < bytes.len && i < 40; i++) {
        u8 b = bytes.ptr[i];
        st = b == ESC_BYTE ? strbuf_append(&s->unknown, S("\\e"))
             : b < 0x20    ? strbuf_appendf(&s->unknown, "\\x%02X", b)
                           : strbuf_append_byte(&s->unknown, b);
    }
    if (st == CX_OK) st = strbuf_append_byte(&s->unknown, '\n');
    if (st != CX_OK) s->unknown.len = 0; // out of memory: the notes are lost, the screen is not
}

static void screen_csi(Screen *s, const Csi *c, Str whole) {
    i32 n = csi_get(c, 0, 1), y, x;
    Status st = CX_OK;
    if (c->prefix == '?' && c->middle == 0 && (c->final == 'h' || c->final == 'l')) {
        bool on = c->final == 'h';
        for (x = 0; x < c->n; x++) {
            if (c->p[x] == 25) s->cursor_shown = on;
            if (c->p[x] == 7) s->autowrap = on;
            if (c->p[x] == 1049 || c->p[x] == 47 || c->p[x] == 1047) {
                u32 look = s->look;
                s->look = 0;
                for (y = 0; y < s->rows; y++) screen_blank(s, 0, y, s->cols);
                s->look = look;
                s->x = s->y = 0;
            }
        }
        return;
    }
    if (c->prefix == '?' && c->middle == '$' && c->final == 'p') {
        // Whether a mode is known: synchronised output is, and is off.
        if (s->answer) {
            st = strbuf_appendf(&s->reply, "\x1b[?%d;%d$y", c->p[0], c->p[0] == 2026 ? 2 : 0);
        }
    } else if (c->prefix == '?' && c->final == 'u') {
        // The kitty keyboard's flags: xterm says nothing.
    } else if (c->prefix != 0 || c->middle != 0) {
        if (!(c->middle == ' ' && c->final == 'q') && !(c->prefix == '>' && c->final == 'u') &&
            !(c->prefix == '<' && c->final == 'u')) {
            screen_note(s, "csi ", whole);
        }
    } else if (c->final == 'c') {
        if (s->answer) st = strbuf_append(&s->reply, S("\x1b[?62;22c"));
    } else if (c->final == 'n') {
        if (s->answer && c->p[0] == 6) {
            st = strbuf_appendf(&s->reply, "\x1b[%d;%dR", s->y + 1, s->x + 1);
        }
    } else if (c->final == 'H' || c->final == 'f') {
        s->y = csi_get(c, 0, 1) - 1;
        s->x = csi_get(c, 1, 1) - 1;
    } else if (c->final == 'A') {
        s->y -= n;
    } else if (c->final == 'B' || c->final == 'e') {
        s->y += n;
    } else if (c->final == 'C' || c->final == 'a') {
        s->x += n;
    } else if (c->final == 'D') {
        s->x -= n;
    } else if (c->final == 'G' || c->final == '`') {
        s->x = n - 1;
    } else if (c->final == 'd') {
        s->y = n - 1;
    } else if (c->final == 'E') {
        s->y += n;
        s->x = 0;
    } else if (c->final == 'J') {
        i32 mode = csi_get(c, 0, 0);
        for (y = 0; y < s->rows; y++) {
            if (mode >= 2 || (mode == 0 && y > s->y) || (mode == 1 && y < s->y)) {
                screen_blank(s, 0, y, s->cols);
            }
        }
        if (mode == 0) screen_blank(s, s->x, s->y, s->cols);
        if (mode == 1) screen_blank(s, 0, s->y, s->x + 1);
    } else if (c->final == 'K') {
        i32 mode = csi_get(c, 0, 0);
        screen_blank(s, mode == 0 ? s->x : 0, s->y, mode == 1 ? s->x + 1 : s->cols);
    } else if (c->final == 'X') {
        screen_blank(s, s->x, s->y, s->x + n);
    } else if (c->final == 'P' || c->final == '@') {
        Cell *row = screen_cell(s, 0, s->y);
        if (n > s->cols - s->x) n = s->cols - s->x;
        if (c->final == 'P') {
            memmove(row + s->x, row + s->x + n, (usize)(s->cols - s->x - n) * sizeof(Cell));
            screen_blank(s, s->cols - n, s->y, s->cols);
        } else {
            memmove(row + s->x + n, row + s->x, (usize)(s->cols - s->x - n) * sizeof(Cell));
            screen_blank(s, s->x, s->y, s->x + n);
        }
    } else if (c->final == 'L' || c->final == 'M') {
        if (s->y >= s->top && s->y <= s->bottom) screen_scroll(s, s->y, c->final == 'M' ? n : -n);
    } else if (c->final == 'S' || c->final == 'T') {
        screen_scroll(s, s->top, c->final == 'S' ? n : -n);
    } else if (c->final == 'r') {
        s->top = csi_get(c, 0, 1) - 1;
        s->bottom = csi_get(c, 1, s->rows) - 1;
        if (s->top < 0 || s->bottom >= s->rows || s->top >= s->bottom) {
            s->top = 0;
            s->bottom = s->rows - 1;
        }
        s->x = s->y = 0;
    } else if (c->final == 's') {
        s->saved_x = s->x;
        s->saved_y = s->y;
    } else if (c->final == 'u') {
        s->x = s->saved_x;
        s->y = s->saved_y;
    } else if (c->final == 'm') {
        screen_sgr(s, c);
    } else if (c->final != 'h' && c->final != 'l' && c->final != 't') {
        screen_note(s, "csi ", whole);
    }
    if (st != CX_OK) s->reply.len = 0; // out of memory: the question goes unanswered
    if (c->final != 'm') s->wrap_next = false;
    if (s->x < 0) s->x = 0;
    if (s->y < 0) s->y = 0;
    if (s->x >= s->cols) s->x = s->cols - 1;
    if (s->y >= s->rows) s->y = s->rows - 1;
}

// Acts on the first thing in `in`: a control byte, an escape sequence or a
// run of text. Returns how many bytes that was, or 0 if its end has not come
// yet.
static isize screen_step(Screen *s, Str in) {
    u8 b = in.ptr[0];
    isize i = 1, end;
    if (b == ESC_BYTE) {
        if (in.len < 2) return 0;
        b = in.ptr[1];
        if (b == '[') {
            Csi c = {0};
            bool any = false;
            i = 2;
            if (i < in.len && in.ptr[i] >= '<' && in.ptr[i] <= '?') c.prefix = in.ptr[i++];
            for (; i < in.len; i++) {
                b = in.ptr[i];
                if (b >= '0' && b <= '9') {
                    if (c.n < 32 && c.p[c.n] < 100000) c.p[c.n] = c.p[c.n] * 10 + (b - '0');
                    any = true;
                } else if (b == ';' || b == ':') {
                    if (c.n < 31) c.sub[++c.n] = b == ':';
                    any = true;
                } else if (b >= 0x20 && b <= 0x2F) {
                    c.middle = b;
                } else {
                    break;
                }
            }
            if (i >= in.len) return 0;
            if (any && c.n < 32) c.n++;
            c.final = in.ptr[i++];
            screen_csi(s, &c, (Str){in.ptr, i});
            return i;
        }
        if (b == ']' || b == 'P' || b == '_' || b == '^' || b == 'X') {
            // A string, to BEL or to ESC \: a title, a colour asked for, the
            // clipboard set.
            for (i = 2; i < in.len; i++) {
                if (in.ptr[i] == 0x07) break;
                if (in.ptr[i] == ESC_BYTE && i + 1 < in.len && in.ptr[i + 1] == '\\') break;
            }
            if (i >= in.len) return 0;
            end = in.ptr[i] == 0x07 ? i + 1 : i + 2;
            if (b == ']' && in.len > 5 && memcmp(in.ptr + 2, "11;?", 4) == 0) {
                if (s->answer &&
                    strbuf_append(&s->reply, S("\x1b]11;rgb:0000/0000/0000\x1b\\")) != CX_OK) {
                    s->reply.len = 0;
                }
            } else if (b == ']' && in.len > 4 && memcmp(in.ptr + 2, "52;", 3) == 0) {
                screen_note(s, "clipboard set by ", (Str){in.ptr, end});
            } else if (!(b == ']' && (in.ptr[2] == '0' || in.ptr[2] == '2' ||
                                      memcmp(in.ptr + 2, "11", 2) == 0))) {
                screen_note(s, "string ", (Str){in.ptr, end});
            }
            return end;
        }
        if (b == '(' || b == ')' || b == '#' || b == ' ') return in.len < 3 ? 0 : 3;
        if (b == '7') {
            s->saved_x = s->x;
            s->saved_y = s->y;
        } else if (b == '8') {
            s->x = s->saved_x;
            s->y = s->saved_y;
        } else if (b == 'M') {
            if (s->y == s->top) screen_scroll(s, s->top, -1);
            else if (s->y > 0) s->y--;
        } else if (b == 'D') {
            screen_line_feed(s);
        } else if (b == 'E') {
            s->x = 0;
            screen_line_feed(s);
        } else if (b != '=' && b != '>' && b != '\\') {
            screen_note(s, "escape ", (Str){in.ptr, 2});
        }
        s->wrap_next = false;
        return 2;
    }
    if (b < 0x20 || b == 0x7F) {
        if (b == '\r') {
            s->x = 0;
        } else if (b == '\n' || b == 0x0B || b == 0x0C) {
            screen_line_feed(s);
        } else if (b == '\b') {
            if (s->x > 0) s->x--;
        } else if (b == '\t') {
            s->x = (s->x / 8 + 1) * 8;
            if (s->x >= s->cols) s->x = s->cols - 1;
        }
        if (b != 0x07) s->wrap_next = false;
        return 1;
    }
    // Text, to the next control byte; a character cut by the end of what has
    // come waits for its rest.
    for (end = 0; end < in.len && in.ptr[end] >= 0x20 && in.ptr[end] != 0x7F; end++) {}
    if (end == in.len) {
        isize back = 0;
        while (back < 3 && back < end && (in.ptr[end - 1 - back] & 0xC0) == 0x80) back++;
        if (back < end && in.ptr[end - 1 - back] >= 0xC0) {
            u8 lead = in.ptr[end - 1 - back];
            isize want = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
            if (back < want) end -= back + 1;
        }
        if (end == 0) return 0;
    }
    for (i = 0; i < end;) {
        isize next = grapheme_next((Str){in.ptr, end}, i);
        screen_put(s, (Str){in.ptr + i, next - i});
        i = next;
    }
    return end;
}

static bool screen_feed(Screen *s, Str bytes) {
    isize at = 0;
    if (strbuf_append(&s->pending, bytes) != CX_OK) return false;
    while (at < s->pending.len) {
        isize used = screen_step(s, (Str){s->pending.ptr + at, s->pending.len - at});
        if (used == 0) break;
        at += used;
    }
    memmove(s->pending.ptr, s->pending.ptr + at, (usize)(s->pending.len - at));
    s->pending.len -= at;
    return true;
}

// Row `y` as text, without the blanks at its end, added to `out`.
static bool screen_row(Screen *s, i32 y, StrBuf *out) {
    isize start = out->len;
    i32 x;
    for (x = 0; x < s->cols; x++) {
        const Cell *c = screen_cell(s, x, y);
        if (c->width == 0) continue;
        if (strbuf_append(out, c->len ? (Str){c->text, c->len} : S(" ")) != CX_OK) return false;
    }
    while (out->len > start && out->ptr[out->len - 1] == ' ') out->len--;
    return true;
}

static bool screen_has(Screen *s, Arena *scratch, Str text) {
    ArenaMark mark = arena_mark(scratch);
    StrBuf row;
    bool found = false;
    i32 y;
    strbuf_init(&row, scratch);
    for (y = 0; y < s->rows && !found; y++) {
        strbuf_clear(&row);
        found = screen_row(s, y, &row) && str_find(strbuf_str(&row), text) >= 0;
    }
    arena_rewind(mark);
    return found;
}

static void screen_print(Screen *s, Arena *scratch, Str label) {
    ArenaMark mark = arena_mark(scratch);
    StrBuf row;
    i32 y;
    strbuf_init(&row, scratch);
    printf("--- screen %.*s (%d by %d, cursor %s at column %d row %d) ---\n", (int)label.len,
           label.ptr, s->cols, s->rows, s->cursor_shown ? "shown" : "hidden", s->x + 1, s->y + 1);
    for (y = 0; y < s->rows; y++) {
        strbuf_clear(&row);
        if (!screen_row(s, y, &row)) break;
        printf("%02d|%.*s\n", y + 1, (int)row.len, row.ptr);
    }
    printf("---\n");
    arena_rewind(mark);
}

// Each row that has a cell not looking like most: a dot for the look most
// cells have, a letter for each other, in the order met.
static void screen_print_looks(Screen *s) {
    u32 seen[26], common = 0;
    isize count[26] = {0}, best = 0;
    i32 kinds = 0, x, y, k;
    for (y = 0; y < s->rows; y++) {
        for (x = 0; x < s->cols; x++) {
            u32 look = screen_cell(s, x, y)->look;
            for (k = 0; k < kinds && seen[k] != look; k++) {}
            if (k == kinds && kinds < 26) seen[kinds++] = look;
            if (k < 26 && ++count[k] > best) {
                best = count[k];
                common = look;
            }
        }
    }
    printf("--- looks ---\n");
    for (y = 0; y < s->rows; y++) {
        char line[1024];
        bool any = false;
        for (x = 0; x < s->cols && x < (i32)sizeof line - 1; x++) {
            u32 look = screen_cell(s, x, y)->look;
            for (k = 0; k < kinds && seen[k] != look; k++) {}
            line[x] = '?';
            if (look == common) {
                line[x] = '.';
            } else if (k < 26) {
                line[x] = "abcdefghijklmnopqrstuvwxyz"[k];
            }
            any = any || look != common;
        }
        line[x] = 0;
        if (any) printf("%02d|%s\n", y + 1, line);
    }
    for (k = 0; k < kinds; k++) {
        if (seen[k] != common) {
            printf("%c: background %06x%s\n", 'a' + k, (unsigned)(seen[k] & 0xFFFFFFU),
                   seen[k] & LOOK_REVERSE ? ", reversed" : "");
        }
    }
    printf("---\n");
}

// ---------------------------------------------------------------------------
// The session
// ---------------------------------------------------------------------------

typedef struct Session {
    Arena *perm;
    Arena *scratch;
    Loop *loop;
    Screen screen;
    Process *process;
    bool running; // started and `on_exit` not yet called
    bool killed;
    i64 exit_code;
    StrBuf raw;    // what the program wrote
    StrBuf report; // what the host said on its standard error
    u64 typed_at;
    u64 output_at;
    // `frames`: each write is compared with the screen before it, and what
    // changed printed. `before` is that screen; `first` the first character
    // a write showed in each cell since `frames` (len 0: none yet).
    bool frames;
    bool frames_rows; // `frames rows`: the rows a write replaced characters in are printed
    u64 frames_ns;
    i64 writes;
    Cell *before;
    Cell *first;
    Str host, program, src, bin, home, work, root;
    int line;
    int failures;
    bool no_pty;
} Session;

typedef enum WaitFor { WAIT_SHOWN, WAIT_GONE, WAIT_QUIET, WAIT_END, WAIT_TIME } WaitFor;

static void session_fail(Session *s, const char *fmt, ...) PRINTF_LIKE(2, 3);
static void session_fail(Session *s, const char *fmt, ...) {
    va_list args;
    s->failures++;
    printf("FAIL line %d: ", s->line);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
    screen_print(&s->screen, s->scratch, S("at the failure"));
}

// Types `bytes`, in commands of a size the host's buffer takes.
static bool session_type(Session *s, Str bytes) {
    char head[32];
    isize at = 0;
    bool ok = s->running;
    while (ok && at < bytes.len) {
        isize n = bytes.len - at < 16384 ? bytes.len - at : 16384;
        int head_len = snprintf(head, sizeof head, "keys %d\n", (int)n);
        ok = process_write(s->process, (Str){(const u8 *)head, head_len}) == CX_OK &&
             process_write(s->process, (Str){bytes.ptr + at, n}) == CX_OK;
        at += n;
    }
    return ok;
}

// Starts `frames` over: what is on the screen now is the screen before the
// next write, and no cell has shown anything since.
static bool session_frames_start(Session *s) {
    usize cells = (usize)s->screen.cols * (usize)s->screen.rows;
    s->before = arena_push(s->perm, cells * sizeof(Cell), 8);
    s->first = arena_push_zero(s->perm, cells * sizeof(Cell), 8);
    if (!s->before || !s->first) return false;
    memcpy(s->before, s->screen.cells, cells * sizeof(Cell));
    s->frames = true;
    s->frames_ns = clock_now_ns();
    s->writes = 0;
    return true;
}

// A cell nothing has been written in, or a space.
static bool cell_blank(const Cell *c) {
    return c->len == 0 || (c->len == 1 && c->text[0] == ' ');
}

static bool cell_same_text(const Cell *a, const Cell *b) {
    if (cell_blank(a) || cell_blank(b)) return cell_blank(a) && cell_blank(b);
    return a->len == b->len && a->width == b->width && memcmp(a->text, b->text, a->len) == 0;
}

// After a write, with `frames` on: prints when it came, how many bytes it
// was, and what it did to the screen: cells given a character where there
// was none, cells whose character was replaced or erased (with the rows they
// are in), and cells that only changed colour. Notes each cell's first
// character.
static void session_frames_note(Session *s, i64 bytes) {
    Screen *sc = &s->screen;
    i64 shown = 0, replaced = 0, coloured = 0;
    isize i;
    i32 low = sc->rows, high = -1, colours = 0, k;
    u32 seen[16];
    for (i = 0; i < (isize)sc->cols * sc->rows; i++) {
        const Cell *was = &s->before[i], *now = &sc->cells[i];
        i32 y = (i32)(i / sc->cols);
        if (!cell_blank(now)) {
            for (k = 0; k < colours && seen[k] != now->fg; k++) {}
            if (k == colours && colours < 16) seen[colours++] = now->fg;
        }
        if (!cell_same_text(was, now)) {
            if (cell_blank(was)) {
                shown++;
            } else {
                replaced++;
                if (y < low) low = y;
                if (y > high) high = y;
            }
            if (s->first[i].len == 0 && !cell_blank(now)) s->first[i] = *now;
        } else if (was->look != now->look || was->fg != now->fg) {
            coloured++;
        }
    }
    memcpy(s->before, sc->cells, (usize)sc->cols * (usize)sc->rows * sizeof(Cell));
    printf("[write %lld at %.1f ms, %lld bytes: %lld characters shown, %lld replaced",
           (long long)++s->writes, (double)(clock_now_ns() - s->frames_ns) / 1e6, (long long)bytes,
           (long long)shown, (long long)replaced);
    if (replaced > 0) printf(" (rows %d to %d)", low + 1, high + 1);
    printf(", %lld only recoloured; %d text colours on the screen]\n", (long long)coloured,
           colours);
    if (s->frames_rows && replaced > 0) {
        ArenaMark mark = arena_mark(s->scratch);
        StrBuf row;
        i32 y;
        strbuf_init(&row, s->scratch);
        for (y = low; y <= high; y++) {
            strbuf_clear(&row);
            if (screen_row(sc, y, &row)) printf("  %02d|%.*s\n", y + 1, (int)row.len, row.ptr);
        }
        arena_rewind(mark);
    }
}

static void session_on_out(void *user, Str bytes) {
    Session *s = user;
    if (strbuf_append(&s->raw, bytes) != CX_OK || !screen_feed(&s->screen, bytes)) {
        fprintf(stderr, "pty_session: out of memory\n");
        exit(2);
    }
    if (s->frames) session_frames_note(s, bytes.len);
    if (s->screen.reply.len > 0) {
        if (!session_type(s, strbuf_str(&s->screen.reply))) s->failures++;
        strbuf_clear(&s->screen.reply);
    }
    s->output_at = loop_now_ms(s->loop);
    loop_stop(s->loop);
}

static void session_on_err(void *user, Str bytes) {
    Session *s = user;
    if (strbuf_append(&s->report, bytes) != CX_OK) s->failures++;
}

static void session_on_exit(void *user, i64 exit_code, bool killed) {
    Session *s = user;
    s->running = false;
    s->killed = killed;
    s->exit_code = exit_code;
    loop_stop(s->loop);
}

// A program `run` started, until it ends.
typedef struct SessionRun {
    Loop *loop;
    bool ended;
    i64 exit_code;
} SessionRun;

static void session_run_on_exit(void *user, i64 exit_code, bool killed) {
    SessionRun *r = user;
    r->ended = true;
    r->exit_code = killed ? -1 : exit_code;
    loop_stop(r->loop);
}

static void session_on_tick(void *user) {
    Session *s = user;
    loop_stop(s->loop);
}

// Runs the loop until what is waited for has come, the program has ended, or
// `limit_ms` has gone. True in the first case.
static bool session_wait(Session *s, WaitFor what, Str text, u64 ms, u64 limit_ms) {
    LoopTimer *tick = NULL;
    Err err = {0};
    u64 start = loop_now_ms(s->loop), now = start;
    bool met = false;
    if (loop_timer_start(s->loop, 10, 10, session_on_tick, s, &tick, &err) != CX_OK) return false;
    for (;;) {
        met = what == WAIT_SHOWN   ? screen_has(&s->screen, s->scratch, text)
              : what == WAIT_GONE  ? !screen_has(&s->screen, s->scratch, text)
              : what == WAIT_QUIET ? now - start >= ms && now - s->output_at >= ms
              : what == WAIT_END   ? !s->running
                                   : now - start >= ms;
        if (met || now - start >= limit_ms) break;
        if (!s->running && what != WAIT_TIME && what != WAIT_QUIET) break;
        if (loop_run(s->loop) != CX_OK) break;
        now = loop_now_ms(s->loop);
    }
    loop_timer_cancel(tick);
    return met;
}

// `text` with the script's escapes and names replaced, in `perm`.
static bool session_expand(Session *s, Str text, Str *out) {
    StrBuf b;
    isize i;
    Status st = CX_OK;
    Str path = {0};
    *out = (Str){0};
    strbuf_init(&b, s->perm);
    for (i = 0; st == CX_OK && i < text.len; i++) {
        Str rest = {text.ptr + i, text.len - i};
        u8 c = text.ptr[i];
        if (c == '\\' && i + 1 < text.len) {
            u8 e = text.ptr[++i];
            if (e == 'x' && i + 2 < text.len && str_hex_digit(text.ptr[i + 1]) >= 0 &&
                str_hex_digit(text.ptr[i + 2]) >= 0) {
                st = strbuf_append_byte(&b, (u8)(str_hex_digit(text.ptr[i + 1]) * 16 +
                                                 str_hex_digit(text.ptr[i + 2])));
                i += 2;
            } else {
                st = strbuf_append_byte(&b, e == 'e'   ? ESC_BYTE
                                            : e == 'r' ? '\r'
                                            : e == 'n' ? '\n'
                                            : e == 't' ? '\t'
                                            : e == 's' ? ' '
                                                       : e);
            }
        } else if (str_starts_with(rest, S("{work}"))) {
            st = strbuf_append(&b, s->work);
            i += 5;
        } else if (str_starts_with(rest, S("{home}"))) {
            st = strbuf_append(&b, s->home);
            i += 5;
        } else if (str_starts_with(rest, S("{src}"))) {
            st = strbuf_append(&b, s->src);
            i += 4;
        } else if (str_starts_with(rest, S("{bin}"))) {
            st = strbuf_append(&b, s->bin);
            i += 4;
        } else if (str_starts_with(rest, S("{exe}"))) {
            st = strbuf_append(&b, S(CX_EXE_SUFFIX));
            i += 4;
        } else if (str_starts_with(rest, S("{:}"))) {
            st = strbuf_append_byte(&b, CX_PATH_LIST_SEP);
            i += 2;
        } else if (str_starts_with(rest, S("{path}"))) {
            st = os_env_get(s->perm, S("PATH"), &path);
            if (st == CX_OK) st = strbuf_append(&b, path);
            i += 5;
        } else {
            st = strbuf_append_byte(&b, c);
        }
    }
    // A zero after it, not counted, for the numbers read out of it.
    if (st == CX_OK) st = strbuf_append_byte(&b, 0);
    if (st == CX_OK) *out = (Str){b.ptr, b.len - 1};
    return st == CX_OK;
}

// `path` in full, written with `/`, in `perm`.
static bool session_full_path(Session *s, Str path, Str *out) {
    Str full = {0};
    u8 *copy;
    isize i;
    *out = (Str){0};
    if (os_full_path(s->perm, path, &full) != CX_OK) return false;
    copy = arena_push(s->perm, (usize)full.len + 1, 1);
    if (!copy) return false;
    for (i = 0; i < full.len; i++) copy[i] = full.ptr[i] == '\\' ? '/' : full.ptr[i];
    *out = (Str){copy, full.len};
    return true;
}

// The path a script's NAME stands for.
static bool session_name(Session *s, Str name, Str *out) {
    *out = name;
    return path_is_absolute(name) || path_join(s->perm, s->work, name, out) == CX_OK;
}

static bool session_write_file(Session *s, Str name, Str bytes) {
    Str path;
    Err err = {0};
    bool ok = session_name(s, name, &path) && dir_create_all(s->scratch, path_dir(path)) == CX_OK &&
              file_write_replacing(s->scratch, path, bytes, &err) == CX_OK;
    if (!ok) session_fail(s, "cannot write %.*s: %s", (int)name.len, name.ptr, err.msg);
    return ok;
}

static bool session_read_file(Session *s, Str name, Str *out) {
    Str path;
    Err err = {0};
    *out = (Str){0};
    return session_name(s, name, &path) &&
           file_read_all(s->perm, path, MB(64), out, &err) == CX_OK;
}

static void print_escaped(Str bytes) {
    isize i;
    for (i = 0; i < bytes.len; i++) {
        u8 b = bytes.ptr[i];
        if (b == ESC_BYTE) printf("\\e");
        else if (b == '\n') printf("\\n\n");
        else if (b < 0x20 || b == 0x7F) printf("\\x%02X", b);
        else putchar(b);
    }
    printf("\n");
}

static void session_list(Session *s, Str dir, Str shown) {
    DirList list;
    Err err = {0};
    isize i;
    if (dir_read(s->perm, dir, &list, &err) != CX_OK) return;
    for (i = 0; i < list.len; i++) {
        Str child, name;
        FileStat stat = {0};
        if (path_join(s->perm, dir, list.items[i].name, &child) != CX_OK ||
            path_join(s->perm, shown, list.items[i].name, &name) != CX_OK) {
            return;
        }
        if (list.items[i].is_dir) {
            session_list(s, child, name);
        } else if (file_stat(s->perm, child, &stat) == CX_OK) {
            printf("  %.*s (%lld bytes)\n", (int)name.len, name.ptr, (long long)stat.size);
        }
    }
}

static bool session_start(Session *s, Str arguments, i32 cols, i32 rows) {
    Str args[40], word = {0}, cols_text, rows_text;
    isize n = 0, at = 0;
    ProcessOptions o = {0};
    Err err = {0};
    StrBuf numbers;
    Screen *sc = &s->screen;
    u32 look = sc->look;
    i32 y;

    if (s->running) {
        session_fail(s, "the editor is running already");
        return true;
    }
    strbuf_init(&numbers, s->perm);
    if (strbuf_appendf(&numbers, "%d %d", cols, rows) != CX_OK) return false;
    cols_text = str_next_word(strbuf_str(&numbers), &at);
    rows_text = str_next_word(strbuf_str(&numbers), &at);
    args[n++] = s->host;
    args[n++] = s->home;
    args[n++] = cols_text;
    args[n++] = rows_text;
    args[n++] = s->program;
    at = 0;
    while (n < 40 && (word = str_next_word(arguments, &at)).len > 0) {
        if (!session_expand(s, word, &args[n++])) return false;
    }
    sc->look = 0;
    for (y = 0; y < sc->rows; y++) screen_blank(sc, 0, y, sc->cols);
    sc->look = look;
    sc->x = sc->y = 0;
    strbuf_clear(&sc->pending);
    strbuf_clear(&s->report);
    strbuf_clear(&s->raw);
    o.args = args;
    o.arg_count = n;
    o.cwd = s->work;
    o.with_input = true;
    o.on_stdout = session_on_out;
    o.on_stderr = session_on_err;
    o.on_exit = session_on_exit;
    o.user = s;
    if (process_spawn(s->loop, s->scratch, &o, &s->process, &err) != CX_OK) {
        session_fail(s, "cannot start the host: %s", err.msg);
        return false;
    }
    s->running = true;
    s->typed_at = s->output_at = loop_now_ms(s->loop);
    return true;
}

// Ends what runs, and waits for that.
static void session_kill(Session *s) {
    if (!s->running) return;
    process_kill(s->process);
    if (!session_wait(s, WAIT_END, (Str){0}, 0, SESSION_WAIT_MS)) {
        fprintf(stderr, "pty_session: the host did not end\n");
        exit(2);
    }
}

// Carries out one line of the script. False when the session cannot go on.
static bool session_line(Session *s, Str line, i32 *cols, i32 *rows) {
    isize at = 0;
    Str word = str_next_word(line, &at), rest, text = {0}, name, content;
    u64 now;
    rest = (Str){line.ptr + at, line.len - at};
    if (rest.len > 0 && rest.ptr[0] == ' ') rest = (Str){rest.ptr + 1, rest.len - 1};
    if (word.len == 0 || word.ptr[0] == '#') return true;
    if (str_eq(word, S("start"))) return session_start(s, rest, *cols, *rows);
    if (str_eq(word, S("type"))) {
        // Each `\E` ends a write and is followed by a pause, as the Escape
        // key is when a person presses it: with the next key in the same
        // write the two would be that key with Alt.
        s->typed_at = loop_now_ms(s->loop);
        while (rest.len > 0) {
            isize cut = str_find(rest, S("\\E"));
            Str piece = cut < 0 ? rest : (Str){rest.ptr, cut};
            if (!session_expand(s, piece, &text)) return false;
            if (!session_type(s, text) || (cut >= 0 && !session_type(s, S("\x1b")))) {
                session_fail(s, "cannot type: nothing runs");
                return true;
            }
            if (cut < 0) break;
            rest = (Str){rest.ptr + cut + 2, rest.len - cut - 2};
            if (!session_wait(s, WAIT_TIME, (Str){0}, 60, 1000)) return false;
        }
        return true;
    }
    if (!session_expand(s, rest, &text)) return false;
    at = 0;
    name = str_next_word(text, &at);
    content = (Str){text.ptr + at, text.len - at};
    if (content.len > 0) content = (Str){content.ptr + 1, content.len - 1};

    if (str_eq(word, S("write"))) {
        session_write_file(s, name, content);
    } else if (str_eq(word, S("repeat"))) {
        StrBuf b;
        isize sub = 0, i;
        Str count = str_next_word(content, &sub), unit = {content.ptr + sub, content.len - sub};
        long times = strtol((const char *)count.ptr, NULL, 10);
        Status st = CX_OK;
        if (unit.len > 0) unit = (Str){unit.ptr + 1, unit.len - 1};
        strbuf_init(&b, s->perm);
        for (i = 1; st == CX_OK && i <= times; i++) {
            isize mark = str_find(unit, S("{i}"));
            if (mark < 0) {
                st = strbuf_append(&b, unit);
            } else {
                st = strbuf_append(&b, (Str){unit.ptr, mark});
                if (st == CX_OK) st = strbuf_appendf(&b, "%lld", (long long)i);
                if (st == CX_OK) {
                    st = strbuf_append(&b, (Str){unit.ptr + mark + 3, unit.len - mark - 3});
                }
            }
        }
        if (st != CX_OK) return false;
        session_write_file(s, name, strbuf_str(&b));
    } else if (str_eq(word, S("copy"))) {
        Str from, bytes = {0};
        Err err = {0};
        if (path_join(s->perm, s->src, name, &from) != CX_OK) return false;
        if (file_read_all(s->perm, from, MB(64), &bytes, &err) != CX_OK) {
            session_fail(s, "cannot copy: %s", err.msg);
        } else {
            session_write_file(s, content, bytes);
        }
    } else if (str_eq(word, S("run"))) {
        Str args[40];
        isize n = 0, word_at = 0;
        ProcessOptions o = {0};
        SessionRun run = {s->loop, false, 0};
        Process *p = NULL;
        Err err = {0};
        u64 start = loop_now_ms(s->loop);
        while (n < 40 && (args[n] = str_next_word(text, &word_at)).len > 0) n++;
        o.args = args;
        o.arg_count = n;
        o.cwd = s->work;
        o.on_exit = session_run_on_exit;
        o.user = &run;
        if (n == 0 || process_spawn(s->loop, s->scratch, &o, &p, &err) != CX_OK) {
            session_fail(s, "cannot run %.*s: %s", (int)text.len, text.ptr, err.msg);
            return true;
        }
        while (!run.ended && loop_now_ms(s->loop) - start < SESSION_WAIT_MS) {
            if (loop_run(s->loop) != CX_OK) break;
        }
        if (!run.ended) {
            process_kill(p);
            while (!run.ended) {
                if (loop_run(s->loop) != CX_OK) return false;
            }
        }
        if (run.exit_code != 0) {
            session_fail(s, "%.*s ended with %lld", (int)text.len, text.ptr,
                         (long long)run.exit_code);
        }
    } else if (str_eq(word, S("remove"))) {
        Str path;
        if (!session_name(s, name, &path) || file_remove(s->scratch, path) != CX_OK) {
            session_fail(s, "cannot remove %.*s", (int)name.len, name.ptr);
        }
    } else if (str_eq(word, S("env"))) {
        Err err = {0};
        if (os_env_set(s->scratch, name, content, &err) != CX_OK) {
            session_fail(s, "cannot set %.*s: %s", (int)name.len, name.ptr, err.msg);
        }
    } else if (str_eq(word, S("size"))) {
        char *end = NULL;
        long c = text.len > 0 ? strtol((const char *)text.ptr, &end, 10) : 0;
        long r = end ? strtol(end, NULL, 10) : 0;
        if (c < 1 || r < 1 || c > 1000 || r > 1000) {
            session_fail(s, "size wants columns and rows");
            return true;
        }
        *cols = (i32)c;
        *rows = (i32)r;
        if (!screen_resize(&s->screen, *cols, *rows)) return false;
        if (s->frames && !session_frames_start(s)) return false;
        if (s->running) {
            char command[48];
            int len = snprintf(command, sizeof command, "size %d %d\n", *cols, *rows);
            if (process_write(s->process, (Str){(const u8 *)command, len}) != CX_OK) {
                session_fail(s, "cannot resize");
            }
        }
    } else if (str_eq(word, S("answer"))) {
        s->screen.answer = str_eq(text, S("on"));
    } else if (str_eq(word, S("wait")) || str_eq(word, S("gone"))) {
        bool shown = str_eq(word, S("wait"));
        if (!session_wait(s, shown ? WAIT_SHOWN : WAIT_GONE, text, 0, SESSION_WAIT_MS)) {
            session_fail(s, "waited for \"%.*s\"%s in vain%s", (int)text.len, text.ptr,
                         shown ? "" : " to go", s->running ? "" : ": the editor has ended");
        } else if (shown) {
            now = loop_now_ms(s->loop);
            printf("[%llu ms to \"%.*s\"]\n", (unsigned long long)(now - s->typed_at),
                   (int)text.len, text.ptr);
        }
    } else if (str_eq(word, S("settle"))) {
        long ms = text.len > 0 ? strtol((const char *)text.ptr, NULL, 10) : 200;
        if (!session_wait(s, WAIT_QUIET, (Str){0}, (u64)ms, SESSION_WAIT_MS)) {
            session_fail(s, "the editor never stopped writing");
        } else if (s->output_at > s->typed_at) {
            printf("[%llu ms to the last write]\n",
                   (unsigned long long)(s->output_at - s->typed_at));
        }
    } else if (str_eq(word, S("sleep"))) {
        long ms = text.len > 0 ? strtol((const char *)text.ptr, NULL, 10) : 0;
        if (!session_wait(s, WAIT_TIME, (Str){0}, (u64)ms, (u64)ms + 1000)) return false;
    } else if (str_eq(word, S("screen"))) {
        screen_print(&s->screen, s->scratch, text);
    } else if (str_eq(word, S("frames"))) {
        if (!session_frames_start(s)) return false;
        s->frames_rows = str_eq(text, S("rows"));
    } else if (str_eq(word, S("steady"))) {
        char *end = NULL;
        long from = text.len > 0 ? strtol((const char *)text.ptr, &end, 10) : 0;
        long to = end ? strtol(end, NULL, 10) : 0;
        i64 moved = 0;
        i32 x, y, at_x = 0, at_y = 0;
        if (!s->frames || from < 1 || to < from || to > s->screen.rows) {
            session_fail(s, "steady wants `frames` before it, and rows from and to");
            return true;
        }
        for (y = (i32)from - 1; y < (i32)to; y++) {
            for (x = 0; x < s->screen.cols; x++) {
                isize i = (isize)y * s->screen.cols + x;
                if (s->first[i].len == 0 || cell_same_text(&s->first[i], &s->screen.cells[i])) {
                    continue;
                }
                if (moved == 0) {
                    at_x = x;
                    at_y = y;
                }
                moved++;
            }
        }
        if (moved > 0) {
            Cell was = s->first[(isize)at_y * s->screen.cols + at_x];
            session_fail(s,
                         "%lld cells of rows %ld to %ld no longer show the character first "
                         "drawn there; the first at column %d row %d, '%.*s' at first",
                         (long long)moved, from, to, at_x + 1, at_y + 1, (int)was.len, was.text);
        }
    } else if (str_eq(word, S("looks"))) {
        screen_print_looks(&s->screen);
    } else if (str_eq(word, S("raw"))) {
        Str raw = strbuf_str(&s->raw);
        if (raw.len > 3000) raw = (Str){raw.ptr + raw.len - 3000, 3000};
        printf("--- raw ---\n");
        print_escaped(raw);
        printf("---\n");
    } else if (str_eq(word, S("expect")) || str_eq(word, S("refuse"))) {
        bool want = str_eq(word, S("expect"));
        if (screen_has(&s->screen, s->scratch, text) != want) {
            session_fail(s, "\"%.*s\" is %s the screen", (int)text.len, text.ptr,
                         want ? "not on" : "on");
        }
    } else if (str_eq(word, S("hangup")) || str_eq(word, S("term"))) {
        if (!s->running || process_write(s->process, word) != CX_OK ||
            process_write(s->process, S("\n")) != CX_OK) {
            session_fail(s, "nothing runs");
        }
    } else if (str_eq(word, S("kill"))) {
        session_kill(s);
    } else if (str_eq(word, S("end"))) {
        Str report;
        if (!session_wait(s, WAIT_END, (Str){0}, 0, SESSION_WAIT_MS)) {
            session_fail(s, "the editor did not end");
            session_kill(s);
        }
        report = str_trim(strbuf_str(&s->report));
        printf("[ended: %.*s]\n", (int)report.len, report.ptr);
        if (s->exit_code == SESSION_NO_PTY) s->no_pty = true;
        if (text.len > 0 && str_find(report, text) < 0) {
            session_fail(s, "the host did not say \"%.*s\"", (int)text.len, text.ptr);
        }
    } else if (str_eq(word, S("file-is")) || str_eq(word, S("file-has"))) {
        Str bytes;
        if (!session_read_file(s, name, &bytes)) {
            session_fail(s, "cannot read %.*s", (int)name.len, name.ptr);
        } else if (str_eq(word, S("file-is")) ? !str_eq(bytes, content)
                                              : str_find(bytes, content) < 0) {
            session_fail(s, "%.*s is not as wanted; it holds:", (int)name.len, name.ptr);
            print_escaped(bytes.len > 2000 ? (Str){bytes.ptr, 2000} : bytes);
        }
    } else if (str_eq(word, S("no-file"))) {
        Str path;
        if (session_name(s, name, &path) && file_exists(s->scratch, path)) {
            session_fail(s, "%.*s exists", (int)name.len, name.ptr);
        }
    } else if (str_eq(word, S("show"))) {
        Str bytes;
        if (!session_read_file(s, name, &bytes)) {
            printf("[%.*s: cannot be read]\n", (int)name.len, name.ptr);
        } else {
            i64 size = bytes.len;
            printf("--- %.*s (%lld bytes) ---\n", (int)name.len, name.ptr,
                   (long long)size);
            print_escaped(bytes.len > 3000 ? (Str){bytes.ptr, 3000} : bytes);
            printf("---\n");
        }
    } else if (str_eq(word, S("list"))) {
        printf("--- files ---\n");
        session_list(s, s->root, (Str){0});
        printf("---\n");
    } else {
        session_fail(s, "unknown word \"%.*s\"", (int)word.len, word.ptr);
    }
    fflush(stdout);
    return true;
}

int main(int argc, char **argv) {
    static Arena perm, scratch;
    static Session s;
    Err err = {0};
    Str script = {0}, script_path, name, root, line, marker;
    StrSplit lines;
    i32 cols = 80, rows = 24;
    bool ok = true;

    if (argc != 5) {
        fprintf(stderr, "usage: pty_session HOST PROGRAM SOURCE SCRIPT\n");
        return 2;
    }
    if (arena_init(&perm, MB(1024)) != CX_OK || arena_init(&scratch, MB(64)) != CX_OK ||
        loop_create(&perm, &s.loop, &err) != CX_OK) {
        fprintf(stderr, "pty_session: cannot set up: %s\n", err.msg);
        return 2;
    }
    s.perm = &perm;
    s.scratch = &scratch;
    s.screen.arena = &perm;
    s.screen.answer = true;
    s.screen.autowrap = true;
    s.screen.cursor_shown = true;
    strbuf_init(&s.screen.pending, &perm);
    strbuf_init(&s.screen.unknown, &perm);
    strbuf_init(&s.screen.reply, &perm);
    strbuf_init(&s.raw, &perm);
    strbuf_init(&s.report, &perm);
    script_path = str_from_cstr(argv[4]);
    name = path_base(script_path);
    if (str_ends_with(name, S(".session"))) name.len -= 8;
    ok = session_full_path(&s, str_from_cstr(argv[1]), &s.host) &&
         session_full_path(&s, str_from_cstr(argv[2]), &s.program) &&
         session_full_path(&s, str_from_cstr(argv[3]), &s.src) &&
         path_join(&perm, S("celix_sessions"), name, &root) == CX_OK &&
         session_full_path(&s, root, &s.root) &&
         path_join(&perm, s.root, S("home"), &s.home) == CX_OK &&
         path_join(&perm, s.root, S("work"), &s.work) == CX_OK &&
         session_full_path(&s, s.home, &s.home) && session_full_path(&s, s.work, &s.work);
    s.bin = path_dir(s.program);
    if (!ok || file_read_all(&perm, script_path, MB(16), &script, &err) != CX_OK) {
        fprintf(stderr, "pty_session: cannot read the script: %s\n", err.msg);
        return 2;
    }
    if (dir_exists(&scratch, s.root) && dir_remove_all(&scratch, s.root, &err) != CX_OK) {
        fprintf(stderr, "pty_session: cannot empty the session's directory: %s\n", err.msg);
        return 2;
    }
    // The editor is to take `work` for its workspace, and git, when the
    // editor runs it, is not to find the repository the build directory is
    // in: without the first the file picker would list, and open, the
    // source tree itself.
    if (path_join(&perm, s.work, S(".celix"), &marker) != CX_OK ||
        dir_create_all(&scratch, s.home) != CX_OK || dir_create_all(&scratch, marker) != CX_OK ||
        os_env_set(&scratch, S("GIT_CEILING_DIRECTORIES"), s.root, &err) != CX_OK ||
        !screen_resize(&s.screen, cols, rows)) {
        fprintf(stderr, "pty_session: cannot make the session's directory\n");
        return 2;
    }

    lines = str_split(script, S("\n"));
    while (ok && !s.no_pty && str_split_next(&lines, &line)) {
        s.line++;
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') line.len--;
        ok = session_line(&s, line, &cols, &rows);
    }
    session_kill(&s);
    if (s.screen.unknown.len > 0) {
        printf("--- not understood ---\n%.*s---\n", (int)s.screen.unknown.len,
               s.screen.unknown.ptr);
    }
    loop_destroy(s.loop);
    if (s.no_pty) {
        printf("skipped: %.*s", (int)s.report.len, s.report.ptr);
        return SESSION_NO_PTY;
    }
    if (!ok) {
        fprintf(stderr, "pty_session: line %d could not be carried out\n", s.line);
        return 2;
    }
    return s.failures > 0 ? 1 : 0;
}
