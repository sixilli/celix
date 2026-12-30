// Search: everything the editor does with a regular expression.
//
// Searching for the next or previous match, and the four ways of reshaping
// the selection by pattern: select the matches inside it, split it at the
// matches, and keep or drop the ranges that contain one; and replacing the
// matches in some lines, Vim's `:s`.
//
// Each of these is typed on the command line, and shows what it would do
// while it is being typed. That works by remembering the selection and the
// view from when the line was opened and applying the pattern to that
// starting point afresh after every key; leaving the line without accepting
// puts both back.
//
// Over a text of more than a megabyte, with an event loop, a search typed
// (`/`, `?`) is shown a little after the key and not by the time it returns:
// it runs on a worker, and what was shown stays until its answer is there.
// Accepting the line never waits: the match is selected when
// search_prompt_accept returns, searched for on the main thread if the
// worker's answer has not come.
//
// The pattern syntax and its fixed options are described in core/regex.h.
// Letter case is "smart": ignored unless the pattern contains a capital.
#ifndef CELIX_EDITOR_SEARCH_H
#define CELIX_EDITOR_SEARCH_H

#include "base/base.h"
#include "editor/editor.h"

// Call when a command line of a kind other than PROMPT_COMMAND opens, with
// `ed->prompt_kind` already set: remembers where things stand.
MUST_CHECK Status search_prompt_begin(Editor *ed);
// Call after anything that may have changed the line: shows what accepting
// it now would do. A pattern that is not valid yet shows the starting point.
MUST_CHECK Status search_prompt_preview(Editor *ed);
// Applies the line for good. A faulty pattern, or one that matches nothing,
// is reported in the message line and leaves the starting point in place.
MUST_CHECK Status search_prompt_accept(Editor *ed);
// Back to the starting point.
MUST_CHECK Status search_prompt_cancel(Editor *ed);
// Abandons the search a worker is making for the line, if any: its answer
// will change nothing. The editor's end calls this, then waits until
// `ed->search_background.running` is 0, since a worker reads the text.
void search_background_stop(Editor *ed);

// Moves to the next (or previous) match of the last pattern searched for,
// `count` times, going round the ends of the document. When `extend`, each
// match is added to the selection instead of replacing the primary range.
MUST_CHECK Status search_next(Editor *ed, bool forward, bool extend, isize count);

// Makes `pattern` the last pattern searched for, which is what `n` and
// `N` go by. It must not be the search register's own text: writing may
// move that.
MUST_CHECK Status search_remember(Editor *ed, Str pattern);

// The last pattern searched for (the contents of the '/' register), or an
// empty string if nothing has been searched for yet.
Str search_last_pattern(const Editor *ed);

// Formats a regex `pattern` (such as `search_last_pattern`) as plain,
// single-line text in `a` (up to the first line break): strips zero-width
// anchors (`\b`, `\B`, `\A`, `\z`, `\Z`, `\G`), unescapes escaped characters
// (`\.` -> `.`, `\\` -> `\`, `\t` -> ` `), and turns unescaped `|` into
// `alt_sep` (or stops before `|` when `alt_sep` is 0).
MUST_CHECK Status search_plain_pattern(Arena *a, Str pattern, u8 alt_sep, Str *out);

// Makes the selected text the pattern to search for: every range's text,
// as alternatives. With `whole_words`, an end of a range that lies on a
// word boundary must also match on one.
MUST_CHECK Status search_use_selection(Editor *ed, bool whole_words);

// Runs a substitute command line, ":s/old/new/g" (core/substitute.h), on the
// document being edited: in each of its lines, the first match of the
// pattern (with "g" every one) is replaced, as one change and one undo step.
// Without a range, the lines are those the selections touch. Within those
// lines a match may run across line breaks. An empty match is not made just
// where the one before it ended. The pattern becomes the last one searched
// for. The message line says how many substitutions on how many lines, or,
// as an error, what was wrong with the line or that nothing matched; neither
// of those is a failure of the command.
MUST_CHECK Status search_substitute(Editor *ed, Str line);

// The last pattern searched for, compiled, for drawing its matches: NULL if
// nothing has been searched for, the pattern is not valid or longer than
// any search takes, the `search-highlight` setting is off, or the matches
// have been dismissed (`search_hidden`) since the last search command. It is compiled again only when the pattern has changed,
// and stays valid until then or search_shown_destroy.
MUST_CHECK Status search_shown_pattern(Editor *ed, Regex **out);
void search_shown_destroy(Editor *ed);

#endif
