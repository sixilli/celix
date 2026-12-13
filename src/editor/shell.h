// Shell: a command line run through the user's shell, for the shell keys
// (`|`, `A-|`, `!`, `A-!`, `$`) and their typed commands.
//
// The line goes to the program the `shell` setting names, after its other
// words: `sh -c LINE` by default, `cmd /C LINE` on Windows. Every child runs
// at once in the background and the editor goes on taking keys; while any
// runs, keys go first to the `shell` keymap ([keys.shell], shell_cancel on
// escape and C-c), and any other key does what it always does. When all have
// ended, the result is applied as one undo step, unless:
//   - the text changed, or another buffer was brought up, meanwhile;
//   - a command failed: it ended with other than 0 (but for `$`, where that
//     is its answer) or was killed; the first line it wrote to its standard
//     error is shown;
//   - it ran longer than SHELL_TIMEOUT_MS, or wrote more than
//     SHELL_OUTPUT_MAX bytes in all; the children are then killed;
// and then it is dropped, and the message line says why.
//
// Output gets the document's line breaks. A single line break that ends it
// is dropped when the text it goes beside does not end in one (the
// selection piped, or the one it goes before or after), so that a word
// piped through a command that ends its output with a line break stays a
// word.
#ifndef CELIX_EDITOR_SHELL_H
#define CELIX_EDITOR_SHELL_H

#include "base/base.h"
#include "core/selection.h"
#include "core/strbuf.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "platform/process.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;

// What is done with the command's output.
typedef enum ShellAction {
    SHELL_REPLACE, // each selection is piped through it and replaced by its output
    SHELL_IGNORE,  // each selection is piped to it; the output is not used
    SHELL_INSERT,  // run once, without input; its output goes before each selection
    SHELL_APPEND,  // the same, after each selection
    SHELL_KEEP,    // each selection is piped to it; those it ends with 0 for are kept
    SHELL_SHOW     // run once, without input; its output is shown
} ShellAction;

// The most words the `shell` setting may have.
#define SHELL_WORDS_MAX 8
// How long the commands may run, all together, before they are stopped.
#define SHELL_TIMEOUT_MS 30000
// The most output the commands may write between them.
#define SHELL_OUTPUT_MAX MB(16)
// How much of a command's standard error is kept, for its first line.
#define SHELL_ERROR_MAX 240

// One child: a command run for one selection, or the one run for all.
typedef struct ShellRun {
    Editor *ed;
    Process *process; // NULL once it has ended
    StrBuf out;
    u8 error[SHELL_ERROR_MAX];
    isize error_len;
    i64 exit_code;
} ShellRun;

typedef struct Shell {
    // The `shell` setting: the program and the words that go before the
    // line, in the configuration arena or static.
    Str words[SHELL_WORDS_MAX];
    isize word_count;
    u64 timeout_ms; // SHELL_TIMEOUT_MS; shorter in tests

    // The commands running, and what they were started for. All in `arena`,
    // reserved by the first run and reset by each.
    Arena arena;
    ShellRun *runs;
    isize run_count;
    isize running; // how many have not ended
    ShellAction action;
    Range *ranges; // the selection as it was, for all but SHELL_SHOW
    isize range_count;
    isize primary;
    i32 buffer_id; // the buffer and its `changes` then
    u64 changes;
    isize output; // bytes written so far, by all of them
    LoopTimer *timer;
    i32 key_state; // the position in the shell keymap
} Shell;

// Runs `line` through the shell for `action` (see above). What stops it
// from starting (no event loop, nothing typed, a command still running, a
// shell that cannot be started) is said in the message line and is not a
// failure.
MUST_CHECK Status shell_run(Editor *ed, ShellAction action, Str line);

// True while commands run.
bool shell_running(const Editor *ed);

// Command: kills the commands running and drops their result.
MUST_CHECK Status shell_cancel(const CommandContext *cc);

// Kills the commands running, if any, so that they make no further call,
// and gives back the memory: for the editor going away.
void shell_destroy(Editor *ed);

#endif
