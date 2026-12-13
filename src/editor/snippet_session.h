// Snippet session: the tab stops of a snippet just put in (core/snippet.h),
// for the cursor to be moved through while it is filled in.
//
// A session is for the window being edited, in insert mode. Its stops are
// spans parked in the document, so that every edit carries them along; the
// stop the cursor is at grows with what is typed at it. Moving to a stop
// selects each of its places, at each place the snippet was put in: a
// placeholder's text is selected, and what is typed or pasted next over the
// whole of that selection replaces it (snippet_session_replace). A number
// written twice in the snippet (a mirror) is a place of its own, filled in
// alongside the first; it starts empty, not as a copy of the first.
//
// The session ends on reaching the last stop ($0, or the end of the
// snippet), on leaving insert mode, the window or the buffer, and when the
// primary cursor leaves the text the snippet put in. While it is on, keys go
// to its keymap ([keys.snippet]) after the menu's and before insert mode's.
#ifndef CELIX_EDITOR_SNIPPET_SESSION_H
#define CELIX_EDITOR_SNIPPET_SESSION_H

#include "base/base.h"
#include "core/snippet.h"
#include "editor/document.h"
#include "mem/arena.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;

typedef struct SnippetSession {
    bool active;
    i32 window; // the id of the window it is for
    i32 buffer; // the id of the buffer that window showed
    Arena arena; // `spans` and `stop_of`; reserved when first needed
    // For each place the snippet was put in, a span for each place of a tab
    // stop, in the snippet's order, then one for the whole of it. Parked in
    // the buffer's document while the session is on.
    DocumentSpans spans;
    isize *stop_of;  // for each span, which stop it is a place of; -1 for a whole
    isize per;       // spans for each place it was put in
    isize primary;   // which of those places the primary cursor was at
    isize stops;     // how many stops there are to visit, the last included
    isize current;   // the stop the cursor is at
    i32 key_state;   // the position in the snippet keymap
} SnippetSession;

// `snippet` has been put in the document being edited at each of `at`
// (`count` of them, ascending, its places not overlapping), with the primary
// cursor at the one numbered `primary`: puts the cursors at its first stop,
// and, if it has more than the last, starts a session to move through them,
// in place of any before.
MUST_CHECK Status snippet_session_begin(Editor *ed, const Snippet *snippet, const isize *at,
                                        isize count, isize primary);
// Ends the session, if there is one.
void snippet_session_end(Editor *ed);
void snippet_session_destroy(SnippetSession *s);

// After anything that may have moved the cursor or changed the mode, the
// window or the buffer: ends the session if it is no longer wanted.
void snippet_session_follow(Editor *ed);

// Before text typed or pasted in insert mode: if the selection is still the
// one a move to a stop made, and selects some placeholder's text, that text
// is taken out, for what is typed to take its place.
MUST_CHECK Status snippet_session_replace(Editor *ed);

// Commands.
MUST_CHECK Status snippet_session_next(const CommandContext *cc);
MUST_CHECK Status snippet_session_previous(const CommandContext *cc);

#endif
