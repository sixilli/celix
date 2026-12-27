# Getting started

This page teaches the editor's way of working. It assumes celix is built
and on your `PATH`. Tools it can use, such as a C compiler or a language
server, are in [INSTALL.md](INSTALL.md).

## Open a file

```
celix notes.txt
```

celix opens the file, or an empty buffer by that name if it does not exist
yet. You can name several files; the first is shown. Other forms:

```
celix +40 main.c             # start on line 40
celix main.c:40:5            # start on line 40, column 5
celix --vsplit a.c b.c       # each file in a window of its own, side by side
celix --hsplit a.c b.c       # the same, one above the other
cmd | celix                  # text from a pipe becomes an unsaved buffer
celix --help                 # every option
```

With `--vsplit` or `--hsplit` every file named gets a window, in the order
given, and the first has the focus. Text from a pipe counts as the first.
Without either, the files are open as buffers and one window shows the
first; `space b b` picks another, and `space w` has the keys for windows.

To leave: type `:q` and press `enter`. If a buffer has changes you have not
saved, `:q` does not quit. It names the buffers and asks: "Save all and
quit" or "Quit without saving". `:wq` saves and quits. `:q!` quits and
throws the changes away without asking.

## Modes

celix has modes. What a key does depends on the mode. The status line at
the bottom says which one you are in.

| Mode | Status line | What it is for |
|---|---|---|
| Normal | `NOR` | Moving, selecting, and commands. Where you start. |
| Insert | `INS` | Typing text. |
| Select | `SEL` | Moving that grows the selection instead of replacing it. |

- `i` goes into insert mode before the selection, `a` after it. `o` opens
  a new line below and goes into insert mode.
- `esc` goes back. In insert mode it returns to normal mode. In normal
  and select mode it shrinks each selection to a single character, the one
  the cursor is on (`;` does the same), and from select mode it also
  returns to normal mode. With a count or a register typed, or a popup
  shown, it only drops that.
- `v` turns select mode on and off; turned off, the selection stays.

Try it. Open a scratch buffer with `celix`, press `i`, type a line, press
`esc`. You are back in normal mode with the text still there.

## Select first, then act

Most editors say what to do and then what to do it to: "delete word". celix
reverses that. You select, and then you act on what is selected.

In normal mode there is always a selection. With nothing chosen it is one
character, the one under the cursor.

- `w` selects the next word, and the space after it. `d` deletes the
  selection.
- So `w` `d` deletes a word. You see what will go before it goes.
- `x` selects the whole line. `x` again adds the next line. `d` deletes them.
  (`j` would not add the line: it moves the selection down.)
- `c` deletes the selection and goes into insert mode, to replace it.
- `y` copies the selection and `p` pastes after it.
- `u` undoes. `U` redoes.

Moving keys (`h` `j` `k` `l`, and the arrows) move the one-character
selection. Word keys (`w` `b` `e`) select the stretch of text they cross.

In select mode (`v`) the same keys extend the selection. So `v` then `l` `l`
`l` selects four characters, and `d` deletes them.

### More than one selection

You can have any number of selections. Every command applies to all of them
at once. This is the reason to work this way.

- `C` copies the selection onto the next line down. Press it three times
  for four cursors in a column, then `i` and type.
- `s` asks for a pattern and selects every match inside the current
  selections. Select a few lines with `x` `x` `x`, press `s`, type
  `count`, press `enter`: every `count` in them is selected. Then `c`, type
  a new name, `esc`.
- `S` splits the selection at every match of a pattern.
- `A-s` splits the selection into one per line.
- `A-k` keeps only the selections that match a pattern. `A-K` removes them.
- `,` keeps only the main selection. `;` shrinks each selection to a cursor.
- `(` and `)` change which selection is the main one.

If two selections come to overlap they merge: `s` finds `a` and `b` in `a bc`,
and `x` then makes both into one selection of the whole line. `esc` in
normal mode shrinks each selection but keeps them all; use `,` to get back
to one.

## Finding your way

| Keys | Does |
|---|---|
| `g g`, `g e` | Start and end of the file |
| `40 G` | Go to line 40 (a number, then `G`). `G` alone goes to the last line |
| `g h`, `g l` | Start and end of the line |
| `f` then a character | Select from here through that character, on the line |
| `/` then a pattern | Search forward. `n` and `N` for the next and previous match |
| `g w` | Put a two-letter label on every word on screen; type its two letters to go there |
| `m m` | Jump to the matching bracket |
| `C-o`, `C-i` | Back and forward through where you have been |
| `space f f` | Pick a file of the project by typing a few letters of its name |
| `space b b` | Pick an open buffer |

Patterns are regular expressions. Case does not matter unless the pattern
has a capital letter in it.

## The space menu

Press `space`: a box in the corner lists what can come next. The same box
appears after `g`, `m`, `z`, `[`, `]`, `C-w`, and any key of your own that
begins a sequence. It shows at once; `which-key-delay` in
[SETTINGS.md](SETTINGS.md) makes it wait, and `which-key = false` turns it
off.

The space menu is arranged in groups, each one key deeper:

| Keys | Group |
|---|---|
| `space f` | Files |
| `space s` | Search: symbols, text in the project, the jump list |
| `space c` | Code: comment, rename, format, code actions; `space c C` is calls |
| `space b` | Buffers |
| `space g` | Git: changed files, next change, who changed this line |
| `space d` | Diagnostics, the problems a language server reports |
| `space w` | Windows (splits) |
| `space e` | File explorer |
| `space m` | Marks |

`space space` opens the command palette: every command, with the keys it is
bound to, to pick from by typing. If you do not know where something is,
start there.

The whole list of default keys is in [KEYS.md](KEYS.md).

## Pickers

A picker is a list you narrow by typing. `space f f`, `space b b`,
`space s g` and the palette are pickers.

- Type some letters of the name. They must appear in order, but need not be
  together: `mnc` finds `src/app/main.c`.
- Several words match in any order.
- `down`, `up`, `C-n` and `C-p` move. `enter` chooses. `esc` leaves.
- `C-v` and `C-s` open the choice in a window beside or below.
- `C-space` marks an item. `enter` then opens all the marked ones.

Search in the project (`space /`) needs [ripgrep](INSTALL.md#ripgrep).

## Files you had open before

`space f r` lists the last 50 files you opened, newest first, in a picker.
The list is kept between sessions. It is written when the editor ends, so a
crash loses what that session added.

## The file explorer

`space e e` shows the current directory as a tree in a panel on the left,
and moves you into it. Nothing is read from the disk until you first show
it.

| Keys | Does |
|---|---|
| `j` `k` | Next and previous entry |
| `enter`, `l` | Open a file, or open a directory |
| `h` | Close a directory |
| `a` | Make a file or directory (a name ending in `/` is a directory) |
| `r` | Rename |
| `d` | Delete |
| `A-h` | Show or hide hidden entries |
| `R` | Read the tree again |
| `esc` | Back to the text |

`space e f` moves you into the panel again, and `space e r` opens the
directories down to the file you are editing and chooses it. A key the
explorer does not use leaves it and does what it always does. The tree
follows changes other programs make in the directories that are open;
where it has not, `R` reads it again. Its width is `panel-width`.

Making, renaming and deleting ask before they act. `d` on an entry puts a
question in a box in the middle of the screen:

```
Delete the directory src and the 3 entries in it?
 Delete    Cancel
```

`y` does it; `n` or `esc` leaves everything as it is. `tab` moves between
the answers and `enter` takes the one marked. For a directory the question says how many entries go with it
("more than 10000" past that many), and everything in it is deleted. The
directory you are working in, and any directory above it, is refused.
There is no trash: what is deleted is gone. A large directory is deleted in
the background. The panel's top row says "Deleting ..." while that goes on,
you can keep working, and the message line says when it is done or what
could not be deleted.

A file you have open that is deleted, or whose directory is, stays open
with its text, and `:w` writes it again, asking first if its directory has
to be made. One that is renamed stays open under its new name.

The same three actions are typed commands, which take a path from the
explorer's root: `:explorer-new`, `:explorer-rename` and
`:explorer-delete`. With `!` after the name they act without asking.

## Marks

A mark is a one-letter name for a place, so you can come back to it.

```
space m m a      set mark a here
space m g a      go to mark a
space m l        list the marks, in a picker
```

A mark follows the text when you edit above it. Going to one is a jump, so
`C-o` takes you back. Marks belong to the editor, not to a window, and go
when their buffer closes.

## Commands you type

`:` opens the command line at the bottom. Press `tab` to complete a name.

```
:write                  save (`:w`)
:write other.txt        save under another name
:open src/main.c        open a file (`:o`)
:set scrolloff 8        change a setting until you quit
:toggle soft-wrap       flip a true-or-false setting
:theme paper            change the theme until the configuration is reloaded
:reload                 read the file from disk again
```

### Replacing text with `:s`

`:s` replaces matches of a pattern, as in Vim:

```
:s/old/new/             the first "old" on each line the selections touch
:s/old/new/g            every "old" on those lines
:%s/old/new/g           every "old" in the file
:5,10s/old/new/         lines 5 to 10; "." is the cursor's line, "$" the last
:'<,'>s/old/new/        the lines of the selections, as Vim writes it
:s#/usr#/opt#g          any punctuation can stand in for "/"
```

The pattern is the editor's own, the same as for `/` and `s`: Perl-style,
not Vim's (`(a|b)+`, `\d`, `\bword\b`, no `\v` or `\<`). Case does not
matter unless the pattern has a capital, as with `/`; the flag `i` ignores
case and `I` respects it. An empty pattern, `:s//new/`, uses the last
search, and the pattern of a `:s` becomes the last search, for `n`.

In the replacement, `&` or `\0` is what matched and `\1` to `\9` its
groups; `\n` is a line break; `\&`, `\\` and `\/` are those characters.
`:%s/(\w+) (\w+)/\2 \1/` swaps two words; `:%s/^/# /` puts `# ` before every
line. A `:s` is one change: `u` undoes all of it. The message line says
"7 substitutions on 3 lines". There is no `c` flag that asks before each
change: select the matches with `%` then `s`, look, and type the
replacement with `c`.

Every action has a name you can bind to a key. See
[CONFIGURATION.md](CONFIGURATION.md).

## Saving and your files

- `:w` writes the file. If another program changed the file since celix
  read it, celix asks before writing over it. `:w!` writes without asking.
  It asks too before making a directory for the file, when the one it
  belongs in is not there; `:w!` makes it.
- If another program changes a file while you have it open and you have no
  unsaved changes in it, celix reloads it. If you do have changes, celix
  asks whether to reload or to keep yours.
- `:reload` reads the file again. If the buffer has unsaved changes it asks
  first; `:reload!` does not.
- Auto-save is off. `auto-save-focus-lost = true` writes every changed
  buffer when the terminal loses focus, and `auto-save-delay = 2000` writes a
  buffer two seconds after its last change. Both leave alone what `:w`
  would refuse.
- Undo is a tree, not a line. `A-u` and `A-U` step through the states of the
  text in the order they happened, so an undone change is not lost when you
  type something new.

### Undo that outlives the session

A file's undo history is kept on disk, in a log of its own in celix's state
directory, and comes back when you open the file again: `u` undoes what you
did yesterday. The log is added to about once a second while you edit, and
never on the path of a key. It is used only while the file is as celix left
it; if another program changed the file since, the history starts again and
the old log is put aside. A buffer that never had a file has no log, and
`undo-file = false` turns the logs off. Only one running celix writes a
file's log; a second one that opens the same file says so and keeps that
buffer's history in memory.

### If the editor ends without you

The same log is what saves your work when a session ends without saving:
the terminal was closed, the machine lost power, celix crashed. Open the
file again and celix asks:

```
notes.txt: 3 edits from a session that ended without saving.
 Replay them    Put them aside    Cancel
```

**Replay them** makes the edits again, and leaves the buffer changed and
not saved, for you to look at, undo, or save. **Put them aside** starts
the history again from the file as it is. **Cancel** leaves the file as
saved, with the edits still there as the next steps of redo (`U`). At most
about the last second of typing is missing.

When celix is asked to end from outside (the terminal closes, `SIGTERM`)
it also writes each unsaved buffer next to its file, as
`notes.txt.celix-recovery`, and the question names that file. Your own
file is never written for you. The details, case by case, are in
[TROUBLESHOOTING.md](TROUBLESHOOTING.md#the-editor-ended-and-i-lost-changes).

## Where the keys differ from Helix

celix uses Helix's editing model and, to start with, Helix's keys. Someone
who knows Helix finds the same keys for moving, selecting and editing. The
goal is the same features, not the same keys, and the keys that are used
now and then have moved into groups. The differences you will meet:

| Keys | Does here | In Helix |
|---|---|---|
| `K` | Show hover information | `space k` |
| `A-k` | Keep selections matching a pattern | `K` |
| `space space` | Command palette (`space ?` also works) | `space ?` |
| `space f f`, `f d`, `f o`, `f c` | Find file; in this directory; under the selection; open the configuration | `space f`, `space F`, `g f`, `:config-open` |
| `space s s`, `s S`, `s g`, `s d`, `s j`, `s r` | File symbols; project symbols; search project; search directory; jump list; registers | `space s`, `S`, `/`, `.`, `j`, none |
| `space c c`, `c b`, `c l` | Toggle comment; block; line | `space c`, `space C`, `A-c` |
| `space c a`, `c r`, `c f`, `c h` | Code actions; rename; format; select references | `space a`, `space r`, `=`, `space h` |
| `space b b`, `b n`, `b p`, `b a` | Buffers; next; previous; last used | `space b`, `g n`, `g p`, `g a` |
| `space b w`, `b d`, `b o` | Save; close the buffer; close the others | `:w`, `:bc`, `:bco` |
| `space g g`, `g n`, `g p` | Changed files; next and previous change | `space g`, `] g`, `[ g` |
| `space g r`, `g b` | Put the change under the cursor back to `HEAD`; who changed the line last | `:reset-diff-change`, none |
| `space d d`, `d D`, `d n`, `d p` | File diagnostics; all; next; previous | `space d`, `D`, `] d`, `[ d` |

The Helix keys for `space /`, `=`, `g f`, `g n`, `g p`, `g a`, `] g`, `[ g`,
`] d` and `[ d` still work. The system clipboard keys (`space y`, `Y`, `p`,
`P`, `R`) are the same.

Beyond the keys:

- `esc` in select mode drops the selection as well as leaving the mode;
  `v` leaves it keeping the selection, as `esc` does in Helix.
- `Z` keeps you in the `z` view keys until you press something else.
- `] e` and `[ e` go to the next and previous entry of a list, such as an
  argument; `] x` and `[ x` the next and previous markup element.
- celix is configured with one TOML file, and extended with plugins in
  Lua, in files of their own: see [PLUGINS.md](PLUGINS.md).
- Configuration, themes and language files are not compatible with
  Helix's. Themes written for Helix are close to working; see
  [CONFIGURATION.md](CONFIGURATION.md#themes).

## Colour and language support

celix colours code with tree-sitter grammars. Only C comes with celix. For
another language, install its grammar:

```
celix --grammar install rust
```

or `:grammar-install rust` in the editor. It needs git and a C compiler;
[INSTALL.md](INSTALL.md) says how to get them. Opening a file whose language
has no grammar tells you the command once.

Two colour options on top of the grammar. `rainbow-brackets = true` colours
brackets by how deeply they are nested. And when a language server offers
semantic tokens, celix draws them over the grammar's colours; there is
nothing to turn on.

Diagnostics, go to definition and the like come from a language server, a
separate program per language. They are optional too; see
[INSTALL.md](INSTALL.md#language-servers). With one running, `space c C i`
lists the places that call the function under the cursor and `space c C o`
the ones it calls.

To teach celix a language it does not know, see
[LANGUAGES.md](LANGUAGES.md).

## Next

- [CONFIGURATION.md](CONFIGURATION.md): the configuration file.
- [KEYS.md](KEYS.md): every default key.
- [SETTINGS.md](SETTINGS.md): every setting.
- [TROUBLESHOOTING.md](TROUBLESHOOTING.md): when something is wrong.
