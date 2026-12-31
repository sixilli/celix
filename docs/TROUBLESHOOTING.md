# Troubleshooting

Start with two things: the message line (the last line of the screen) and
`celix --health`. Most problems are explained by one of them.

## `celix --health`

```
celix --health
```

It does not start the editor. It prints:

- the optional tools it found (ripgrep, git, the clipboard), with their
  paths, or `MISSING`;
- the configuration file's path, the theme in use and every problem in the
  file, by line;
- the runtime directories searched, the grammars that load, the ones that
  are missing, and the C compiler that would build a grammar;
- each language's server and whether it was found;
- bindings a terminal without the kitty keyboard protocol cannot send.

Include its output when you report a problem.

## The log

celix writes warnings and errors to a log file, one line each, with the
time:

```
2026-12-11T14:05:59.123Z WARN  ended by SIGTERM; 2 recovery files written
```

| System | Log file |
|---|---|
| Windows | `%LOCALAPPDATA%\celix\log\celix.log` |
| Linux and macOS | `~/.local/state/celix/celix.log`, or `$XDG_STATE_HOME/celix/celix.log` if that is set to a full path |

In the editor, `:log-open` opens it. `celix --log FILE` writes to another
file for one run. The log grows: celix does not trim it, so delete it when
it gets large.

It records little by default. For more:

```
celix -v file.c      # what is done
celix -vv file.c     # details, for debugging
```

`:messages` lists the last 64 messages that went through the message line,
which is where something said once and gone can be read again. A message
too wide for the line keeps its start and its end and says `(:messages)`;
choosing it in the list shows it whole.

If the log itself cannot be written, the message line says "The log is
off" and why, and logging stops for that run.

## Colours are wrong or missing

celix chooses how many colours to use from the environment:

- Windows Terminal, and any terminal whose `TERM` names kitty, Alacritty,
  foot, WezTerm, Ghostty, Rio or Contour, gets 24-bit colour.
- Any terminal that sets `COLORTERM` to `truecolor` or `24bit` does too, and
  so does a `TERM` with `direct` in it.
- `TERM` of `linux`, `vt100` or `ansi` gets 16 colours; `dumb` gets none.
- Anything else gets 256 colours, with the nearest colour used for each
  one the theme asks for.

If your terminal can draw 24-bit colour and celix does not know, set it in
the shell that starts celix (this matters over `ssh` and inside other
programs that start a shell):

```
export COLORTERM=truecolor
```

or in `config.toml`:

```toml
[editor]
true-color = true
```

If colours look wrong against your terminal's background, try the
`terminal` theme, which uses only the terminal's own palette:
`:theme terminal`, or `theme = "terminal"` in `config.toml`. The default
theme, `one-dark`, is dark whatever the terminal is; light themes include
`paper`, `catppuccin-latte`, `gruvbox-light`, `solarized-light`, and `sepia`.

No colour on the code, but colour in the interface: the language has no
grammar. See "A language has no colour" below.

Curly underlines on errors show only in terminals known to draw them; the
others draw a plain underline.

Symbols drawn the wrong width, or a gutter mark that sits in the wrong
column: your terminal draws East Asian "ambiguous" characters two columns
wide. Set `ambiguous-width = "wide"` under `[editor]`.

## A key does nothing, or does something else

First find out whether the key reaches celix at all. `key_probe` (below)
shows what your terminal sends. If it shows nothing for the key, the
terminal or the system keeps it.

Common causes:

- **The terminal or the system takes the key.** Terminal programs, tab
  managers and window managers take keys such as `C-w`, `C-t`, `A-` letters
  and the function keys. Rebind the key in celix (see
  [CONFIGURATION.md](CONFIGURATION.md#key-bindings)), or change the
  terminal's own binding.
- **A terminal cannot tell two keys apart.** Without the kitty keyboard
  protocol, `C-i` is `tab`, `C-m` is `enter`, `C-[` is `esc`, and Shift with
  a symbol arrives as the shifted symbol. A binding of `C-i` will never be
  seen as itself. `celix --health` lists bindings of yours that suffer from
  this. celix asks the terminal whether it has the protocol after the first
  frame and uses it when it does. `key_probe` shows whether yours has it.
- **Alt keys.** Some terminals send Alt as a leading `esc`. celix waits
  `escape-delay` milliseconds (25 by default) after a lone `esc` to see if
  more follows. Over a slow `ssh` link, raise it (`escape-delay = 100`).
  If `esc` feels slow, lower it.
- **A multiplexer in the way.** `tmux` and `screen` change what keys reach
  the program and what the terminal is said to be. Check that `TERM` and
  `COLORTERM` inside them are right.
- **The mouse.** With `mouse = true` (the default) celix takes the mouse, so
  your terminal's own text selection needs `Shift` held. `mouse = false`
  gives the mouse back.
- **The file explorer has the focus.** In its panel `d`, `r`, `a` and the
  rest mean something else. `esc` goes back to the text.
- **You rebound it.** A key of your own in `config.toml` wins over the
  default. `:config-problems` lists what went wrong when the file was read.

To see exactly what a terminal sends for a key, run `key_probe`, which is
built with celix and is in the build directory. It prints the bytes for
every key and how celix reads them. It is a debugging tool: run it by hand,
in the terminal in question.

## A language has no colour

Only C comes with celix. For another language, opening a file says so once:

```
No grammar for rust is installed: :grammar-install rust
```

Install it, from the editor or from a shell:

```
:grammar-install rust
celix --grammar install rust
```

It needs git, to fetch the grammar, and a C compiler, to build it. If the
install fails, `celix --health` tells you which is missing; the `compiler`
line shows what will be used. [INSTALL.md](INSTALL.md) says how to get each.
On Windows, the Visual Studio compiler works only when celix is started
from its own command prompt; Zig or GCC work from any terminal.

Installed grammars go in `runtime/grammars` in your configuration directory;
`celix --health` lists them. Nothing is fetched until you ask.

A language server that offers semantic tokens paints them over the
grammar's colours, so a name can change colour a moment after the file
opens, or after an edit. That is the server, not the grammar; set
`semantic-tokens = false` under `[editor]` (or `:set semantic-tokens false`)
to keep the tree-sitter colours alone.

If the grammar is installed and the colours are still missing or odd,
`:tree-sitter-scopes` shows the highlight scopes under the cursor, and
`celix --health` names anything in the language's queries celix could not
use.

## A language server does not start

A language server is a separate program. celix starts one when a file of
its language is shown, and only if the program is installed.

1. Run `celix --health`. Under "language servers", the language's line says
   `not installed` or shows the path found. If it says `not installed`,
   install the server ([INSTALL.md](INSTALL.md#language-servers)) and make
   sure it is on the `PATH` of the shell you start celix from. Open a new
   terminal after installing.
2. A server needs a file with a name. A new buffer that has not been saved
   gets none.
3. If the status line says it is starting for a long time, the server is
   slow to answer, usually indexing a large project. A server has 20 seconds
   to answer; raise `language-server-timeout` under `[editor]` if it is
   not enough.
4. If it could not start, the message line says why, with the last line the
   server wrote. celix does not try again on its own. Fix the cause and run
   `:lsp-restart`.
5. A server that stops after it was ready is started again after half a
   second, then two, then eight. After three crashes in a row it is left
   alone until `:lsp-restart`.
6. `:lsp-log` shows the last of what the server logged. This is usually
   where the reason is.

To use another program or other arguments, see
[CONFIGURATION.md](CONFIGURATION.md#language-servers). On Windows, servers
installed with npm are `.cmd` files; celix runs them through the command
interpreter and refuses arguments holding `" % & | < > ^`.

## The editor ended and I lost changes

It depends on how it ended. In every case below, a file that was on disk
also has its undo history in a log (unless `undo-file` is off), written
to the disk about once a second while you edit. When a session ends
without closing that log and you open the file again, celix asks:

```
notes.txt: 3 edits from a session that ended without saving.
 Replay them    Put them aside    Cancel
```

- **Replay them** puts the text back where that session had it: its edits
  applied again, and what it had undone, undone (the count is of both). If
  it had undone its way onto another branch of the history, the replay
  ends on that branch. The buffer is then modified and not saved: look,
  undo back through the steps with `u` if they are not what you want, and
  save when they are. `:revision N` is the command behind it: it goes to
  one state of the history by its number.
- **Put them aside** starts the undo history again from the file as it is.
  The old log is kept beside the others, with `.aside` after its name.
  `:undo-log-aside` does the same at any time.
- **Cancel** leaves the file as saved. The edits are still the next steps
  of redo (`U`, `:later`).

You are asked once. At most the last second of typing is missing from the
log. A session you ended yourself with `:q!` is not asked about; what it
did not save can still be redone. A buffer that never had a file has no
log.

A log written by a celix from before logs recorded where the history
stood is replayed to its newest edit, as it always was. The other way
round, an older celix does not read a log this one has written to in the
new way: it says the file's history was put aside, renames the log with
`.aside` after its name (in the `undo` directory of the state directory)
and starts a new one. Nothing is lost, but nothing reads that file by
itself either.

Only one celix at a time writes a file's log. If you open a file that
another running celix has open, the message line says so, and the second
one keeps that buffer's undo history in memory only.

**A request to end** (the terminal was closed, or `SIGTERM`, `SIGHUP` or
`SIGINT` was sent to celix; on Windows, Ctrl-Break or closing the console
window) or a failed internal check: celix writes every buffer with unsaved changes to a
recovery file and then ends. The file is next to the original:

```
notes.txt                    your file, as it was last saved
notes.txt.celix-recovery     your unsaved text
```

A buffer with no file goes in the log's directory, as
`scratch-<process id>-<buffer id>.celix-recovery`. The log says how many
were written.

Your file is never touched. celix does not restore the recovery file for
you either. The next time you open the file, the question above names the
recovery file too ("The text as that session left it is in ..."); if there
are no edits to replay, the message line says "Unsaved changes from an
earlier session are in ...". The recovery file is the text at the very end;
replaying gets there by undo steps, up to the last second. Open the recovery
file (`:open notes.txt.celix-recovery`) if you want it, take what you want,
and delete it yourself.

**A crash** (a segmentation fault, an unhandled exception): celix puts the
terminal back, ends the programs it started, and adds a line to the log. It
writes **no** recovery files, because the crash may have happened in the
middle of an edit and it is not safe to read the text then. The undo log has
what was typed up to about a second before, and you are asked about it as
above. Please report the crash with the last lines of the log.

**Killed outright** (`kill -9`, power loss): nothing can be written then,
but the undo log is already on the disk, and you are asked as above. Programs
celix started may keep running. Windows log-off and shutdown end it as a
crash does.

If the terminal is left in a strange state after a crash, `reset` (Linux and
macOS) or closing the tab puts it right.

## A file changed on disk

celix watches the directories of the open files and also looks when the
terminal gets the focus back and when you switch buffer.

- **No unsaved changes in the buffer:** the file is reloaded, as one undo
  step, and the message line says so. Set `auto-reload = false` to be asked
  instead.
- **Unsaved changes in the buffer:** celix never overwrites them. When it
  is the buffer you are in, it asks: "Reload from disk" or "Keep mine, write
  over it". Otherwise it says so in the message line, and the buffer shows
  `[!]` in the status line and the buffer line until you save or reload.
  `:reload!` takes the disk's version; undo brings yours back. `:w!` writes
  yours over it.
- **`:w` asks first** when another program wrote the file after you opened
  it. The question says "has changed on disk since it was last read or
  written", and its one answer is "Write over it". Say no with `esc`, then
  use `:reload!` to take theirs. `:w!` writes over it without asking.
- **The file is gone** (`[gone]`): it was deleted or moved. `:w` writes it
  again.
- `:w` asks the same way about a file that is read-only, with "Write
  anyway". If the message says it wrote the file "in place", the directory
  would not take a new file, so the file's own bytes were rewritten;
  nothing is wrong with the text.
- **Auto-save** (`auto-save-focus-lost`, `auto-save-delay`) holds back what
  `:w` would ask about, and says so once for the buffer.
- **The file explorer** does not watch the disk. If a file made by another
  program is missing from it, press `R` in the panel.

A file that is not UTF-8 is converted and written back in its own encoding;
the status line names it. A save the encoding cannot hold fails and says
which line, and changes nothing.

## Slow or stuck

- Very large files load in the background: the status line says
  `loading N%`, and such a file takes no edits until it has all arrived.
- Large files are coloured after they are parsed (`parsing...`).
- celix logs a line when its main loop has not turned for five seconds, and
  another when it does again. Look in the log for it and report it with the
  line before.
- `:redraw` draws the whole screen again, if it is garbled.
- `celix --startup-time` prints where start-up time goes.

## Reporting a problem

Give: the version (`celix --version`), the system and terminal, the output
of `celix --health`, the last lines of the log (`:log-open`), and what you
did. If you can repeat the problem, run it again with `celix -vv` first so
the log holds the details.
