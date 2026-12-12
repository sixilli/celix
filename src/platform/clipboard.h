// Clipboard: the system's copy-and-paste buffer, as UTF-8 text.
//
// How it is reached differs by system, and follows what Helix and Neovim
// do on each:
//   Windows   the clipboard API;
//   macOS     the pbcopy and pbpaste programs;
//   elsewhere a helper program: wl-copy / wl-paste under Wayland, or xclip
//             or xsel under X11, whichever is installed; under WSL, after
//             those, the Windows clipboard through win32yank.exe or
//             powershell.exe (found on the PATH; PowerShell starts slowly,
//             so it is given longer than CLIPBOARD_TIMEOUT_MS).
//
// These calls block: on Windows for microseconds; where a helper program is
// run, for as long as it takes to start one (milliseconds). A helper that
// does not answer is given up on after CLIPBOARD_TIMEOUT_MS.
//
// Text goes in and comes out as it is: line endings are not converted (what
// comes from Windows may have CRLF; a paste converts them to the document's).
#ifndef CELIX_PLATFORM_CLIPBOARD_H
#define CELIX_PLATFORM_CLIPBOARD_H

#include "base/base.h"
#include "mem/arena.h"

typedef enum ClipboardKind {
    CLIPBOARD_SYSTEM, // what Ctrl-C and Ctrl-V use everywhere else
    CLIPBOARD_PRIMARY // X11 and Wayland only: the last text selected with the mouse
} ClipboardKind;

#define CLIPBOARD_TIMEOUT_MS 2000

// Both of these fail with CX_ERR_UNSUPPORTED if this system has no such
// clipboard or no way of reaching it (no helper program installed, no
// display); `err` then says what to install. Other failures are
// CX_ERR_BUSY (held by another program, or the helper did not answer) and
// CX_ERR_IO.
//
// `scratch` is used for working memory, which is given back.
//
// Empty text asks for the clipboard to be emptied. Whether it then is
// empty is up to the system: one that mirrors another machine's clipboard
// (X11 under WSL, for one) may go on offering what it had.
MUST_CHECK Status clipboard_set(Arena *scratch, ClipboardKind kind, Str text, Err *err);
// The text is allocated in `a`, where some working memory is left behind
// too: pass an arena that is reset soon. An empty clipboard, or one holding
// something that is not text, gives an empty string.
MUST_CHECK Status clipboard_get(Arena *a, ClipboardKind kind, Str *out, Err *err);

// One line for `celix --health`: how the system clipboard is reached here,
// or why it cannot be. Written into `buf`, NUL-terminated.
void clipboard_describe(Arena *scratch, char *buf, isize cap);

#endif
