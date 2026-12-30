// The shell keys and commands, with tests/child.c standing in for the shell:
// its "shell" mode takes the command line as sh -c would, and runs the mode
// the line names (upper, crlf, has, fail, hang, lines).
#include "editor/shell.h"

#include "editor/config.h"

#include "editor_fixture.h"

// An editor holding `text`, with an event loop, whose `shell` setting is the
// stand-in. False, with the failure recorded, if it cannot be had.
static bool start_shell(Fixture *f, const char *text) {
    char toml[1024];
    if (!start_with(f, text) || !fixture_attach_loop(f, NULL, NULL)) return false;
    snprintf(toml, sizeof toml, "[editor]\nshell = ['%s', 'shell']\n", TEST_CHILD_PATH);
    CHECK(load_config(f, toml) && f->ed.config.total == 0);
    return true;
}

// Presses `key`, types `line` on the command line it opens, enters it, and
// lets the commands run to their end.
static void shell_key(Fixture *f, const char *key, const char *line) {
    press(f, key);
    type(f, line);
    press(f, "enter");
    CHECK(loop_run(f->loop) == CX_OK && !shell_running(&f->ed));
}

// `|` replaces each selection with what it was turned into, in one undo
// step, and selects that. A word stays a word, a line stays a line, and
// the output's line breaks become the document's.
static void test_shell_pipe(void) {
    static Fixture f; // too big for the stack
    if (!start_shell(&f, "one two\nthree\n")) return;
    press(&f, "% A-/");
    type(&f, "\\w+");
    press(&f, "enter");
    shell_key(&f, "|", "upper");
    CHECK(text_is(&f, "ONE TWO\nTHREE\n") && sel_is(&f, "0-3* 4-7 8-13"));
    press(&f, "u");
    CHECK(text_is(&f, "one two\nthree\n"));
    shell_key(&f, "|", "crlf X");
    CHECK(text_is(&f, "X X\nX\n"));
    press(&f, "g g x");
    shell_key(&f, "|", "crlf A B");
    CHECK(text_is(&f, "A\nB\nX\n") && sel_is(&f, "0-4"));
    fixture_end(&f);
}

// `!` and `A-!` run the command once, without input, and put its output
// before or after every selection, selected.
static void test_shell_insert_append(void) {
    static Fixture f;
    if (!start_shell(&f, "a b\n")) return;
    press(&f, "% A-/");
    type(&f, "\\w");
    press(&f, "enter");
    shell_key(&f, "!", "crlf <");
    CHECK(text_is(&f, "<a <b\n") && sel_is(&f, "0-1* 3-4"));
    press(&f, "% A-/");
    type(&f, "\\w");
    press(&f, "enter");
    shell_key(&f, "A-!", "crlf >");
    CHECK(text_is(&f, "<a> <b>\n") && sel_is(&f, "2-3* 6-7"));
    fixture_end(&f);
}

// `$` keeps the selections the command ends with 0 for, the primary among
// them if it is.
static void test_shell_keep(void) {
    static Fixture f;
    if (!start_shell(&f, "one two three\n")) return;
    press(&f, "% A-/");
    type(&f, "\\w+");
    press(&f, "enter");
    shell_key(&f, "$", "has t");
    CHECK(text_is(&f, "one two three\n") && sel_is(&f, "4-7* 8-13"));
    shell_key(&f, "$", "has z");
    CHECK(sel_is(&f, "4-7* 8-13") && message_text(&f, "No selection kept"));
    fixture_end(&f);
}

// A command that fails changes nothing and says why, in the first line of
// what it wrote to its standard error; so does one that cannot be started.
static void test_shell_failure(void) {
    static Fixture f;
    Err err = {0};
    if (!start_shell(&f, "text\n")) return;
    press(&f, "x");
    shell_key(&f, "A-|", "fail oops");
    CHECK(text_is(&f, "text\n") && f.ed.message_is_error);
    CHECK(message_text(&f, "ended with 1: oops") && !message_text(&f, "second"));
    CHECK(config_set(&f.ed, S("shell"), S("celix_no_such_shell_zqx -c"), &err) == CX_OK);
    shell_key(&f, "|", "upper");
    CHECK(text_is(&f, "text\n") && message_text(&f, "celix_no_such_shell_zqx"));
    fixture_end(&f);
}

// The typed commands do what their keys do, with the line as the argument;
// :sh shows the output, in the message line if it is one short line.
static void test_shell_typed(void) {
    static Fixture f;
    if (!start_shell(&f, "abc\n")) return;
    press(&f, "w");
    command(&f, "pipe upper");
    CHECK(loop_run(f.loop) == CX_OK && text_is(&f, "ABC\n"));
    command(&f, "insert-output crlf 1");
    CHECK(loop_run(f.loop) == CX_OK && text_is(&f, "1ABC\n"));
    command(&f, "append-output crlf 2");
    CHECK(loop_run(f.loop) == CX_OK && text_is(&f, "12ABC\n")); // after the "1" selected
    command(&f, "pipe-to fail no");
    CHECK(loop_run(f.loop) == CX_OK && message_text(&f, "no"));
    command(&f, "sh crlf hello");
    CHECK(loop_run(f.loop) == CX_OK && message_text(&f, "hello") && !f.ed.message_is_error);
    CHECK(!f.ed.popup.shown);
    command(&f, "run-shell-command crlf one two");
    CHECK(loop_run(f.loop) == CX_OK && f.ed.popup.shown);
    fixture_end(&f);
}

// The editor goes on while a command runs. Its result is dropped if the
// text changes meanwhile; escape stops it; so does running too long.
static void test_shell_waiting(void) {
    static Fixture f;
    if (!start_shell(&f, "abc\n")) return;
    press(&f, "x |");
    type(&f, "upper");
    press(&f, "enter");
    CHECK(shell_running(&f.ed));
    press(&f, "i");
    type(&f, "z");
    press(&f, "esc");
    CHECK(loop_run(f.loop) == CX_OK && text_is(&f, "zabc\n"));
    CHECK(message_text(&f, "text changed"));

    press(&f, "x |");
    type(&f, "hang");
    press(&f, "enter");
    press(&f, "esc");
    CHECK(!shell_running(&f.ed) && message_text(&f, "cancelled"));
    CHECK(loop_run(f.loop) == CX_OK && process_live_count(f.loop) == 0 && text_is(&f, "zabc\n"));
    // Escape does what it always does once nothing is running.
    CHECK(sel_is(&f, "0-5"));
    press(&f, "esc");
    CHECK(sel_is(&f, "4-5"));

    f.ed.shell.timeout_ms = 1000;
    shell_key(&f, "x |", "hang");
    CHECK(text_is(&f, "zabc\n") && message_text(&f, "more than 1 seconds"));
    CHECK(process_live_count(f.loop) == 0);
    fixture_end(&f);
}

// Output past SHELL_OUTPUT_MAX stops the command.
static void test_shell_output_cap(void) {
    static Fixture f;
    if (!start_shell(&f, "abc\n")) return;
    shell_key(&f, "!", "lines 1000000");
    CHECK(text_is(&f, "abc\n") && message_text(&f, "more than 16 MB"));
    fixture_end(&f);
}

// The setting: a list of words in the file or on :set, shown as a list.
static void test_shell_setting(void) {
    static Fixture f;
    Str value;
    Err err = {0};
    if (!fixture_start(&f)) return;
    CHECK(config_get(&f.ed, &f.check, S("shell"), &value, &err) == CX_OK);
#ifdef _WIN32
    CHECK(str_eq(value, S("[\"cmd\", \"/C\"]")));
#else
    CHECK(str_eq(value, S("[\"sh\", \"-c\"]")));
#endif
    CHECK(config_set(&f.ed, S("shell"), S("[\"my shell\", -x]"), &err) == CX_OK);
    CHECK(config_get(&f.ed, &f.check, S("shell"), &value, &err) == CX_OK);
    CHECK(str_eq(value, S("[\"my shell\", \"-x\"]")));
    CHECK(config_set(&f.ed, S("shell"), S("[]"), &err) == CX_ERR_INVALID_ARG);
    CHECK(config_set(&f.ed, S("shell"), S("\"open"), &err) == CX_ERR_INVALID_ARG);
    CHECK(load_config(&f, "[editor]\nshell = ['bash', '-c']\n") && f.ed.config.total == 0);
    CHECK(f.ed.shell.word_count == 2 && str_eq(f.ed.shell.words[0], S("bash")));
    CHECK(load_config(&f, "[editor]\nshell = 'bash'\n") && f.ed.config.total == 1);
    CHECK(load_config(&f, "[editor]\nshell = ['bash', '']\n") && f.ed.config.total == 1);
    // Without an event loop there is nothing to run on.
    command(&f, "sh echo");
    CHECK(message_text(&f, "not available"));
    fixture_end(&f);
}

void test_shell(void) {
    test_shell_setting();
    test_shell_pipe();
    test_shell_insert_append();
    test_shell_keep();
    test_shell_failure();
    test_shell_typed();
    test_shell_waiting();
    test_shell_output_cap();
}
