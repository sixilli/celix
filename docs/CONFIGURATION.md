# Configuration

celix needs no configuration. Everything here is optional, and a mistake in
it never stops the editor from starting: celix tells you about the mistake
and uses the default for that one thing.

There are two files you can write:

- `config.toml`: settings, key bindings and a theme.
- `languages.toml`: which files are which language, where a grammar comes
  from, and which language server to run.

Both are [TOML](https://toml.io).

## Where the files are

The configuration directory depends on the system:

| System | Directory |
|---|---|
| Windows | `%APPDATA%\celix` |
| Linux and macOS | `~/.config/celix`, or `$XDG_CONFIG_HOME/celix` if that is set to a full path |

`config.toml` goes in that directory. Your own `languages.toml` goes in its
`runtime` folder, so `runtime/languages.toml`. Themes go in `themes/`.

```
celix/
  config.toml
  themes/mine.toml
  runtime/languages.toml
  runtime/queries/...
  plugins/hello.lua
```

Plugins are Lua files in `plugins/`; [PLUGINS.md](PLUGINS.md) says how
to write and use them.

In the editor, `space f c` or `:config-open` opens `config.toml`. If the
file does not exist yet you get a new buffer by that name, and saving
writes it. The message line says if the directory is missing; saving then
asks before making it (`:w!` makes it without asking). `:config-reload`
applies your changes without restarting.

`celix --health` shows the path it looked at, and what is wrong with the
file, by line. `celix --config FILE` reads another file in place of
`config.toml`; themes and the runtime folder are still looked for in the
usual directory.

To check a file before you open the editor:

```
celix --health
```

Under `configuration` it prints `ok` or the problems. A problem looks like
this:

```
configuration
  file     /home/you/.config/celix/config.toml
  theme    terminal
  line 2    scrolloff must be between 0 and 1000
  line 3    line-number must be one of these, in quotes: absolute relative both
  line 4    [editor] has no setting called 'nonsense'
  line 8    there is no command called 'no_such_command'
```

Inside the editor the same list is `:config-problems`, and `enter` on a line
opens the file there.

`celix --health` also lists keys of yours that a terminal without the kitty
keyboard protocol cannot send, such as `C-i`:

```
  [keys.normal] C-i: a terminal without the kitty keyboard protocol cannot tell it from tab
```

One kind of mistake is worse than the rest. If the file is not valid TOML
at all (a repeated key, a missing quote), celix cannot trust any of it: it
reports the one error, with its line, and applies nothing:

```
  (line 2) duplicate key
```

## Settings

Settings go under `[editor]`:

```toml
[editor]
scrolloff = 8
line-number = "relative"
rulers = [80, 100]
cursorline = true
mouse = false
```

[SETTINGS.md](SETTINGS.md) lists every setting with its values and default.
The same names work for the session with `:set`, and `:toggle` flips a
true-or-false one:

```
:set scrolloff 8
:toggle soft-wrap
```

`:get name` shows the current value.

`shell` is the program that runs shell commands (`|`, `!`, `:sh`). It
defaults to `sh -c`, or `cmd /C` on Windows:

```toml
[editor]
shell = ["bash", "-c"]
```

Some settings that are off by default:

```toml
[editor]
rainbow-brackets = true        # brackets coloured by depth (theme names rainbow.1 and up)
auto-save-focus-lost = true    # write changed buffers when the terminal loses focus
auto-save-delay = 2000         # write a buffer 2000 ms after its last change; 0 is off
panel-width = 40               # columns of the file explorer's panel
```

The status line, the gutter and the cursor shape are settings too:

```toml
[editor]
gutters = ["diagnostics", "line-numbers", "spacer"]   # no diff column, no signs
statusline-left = ["mode", "file-name", "file-modification-indicator"]
statusline-right = ["diagnostics", "position"]
cursor-shape-insert = "bar"
```

`gutters` lists the columns left of the text, in the order they are drawn.
A column left out is not drawn, and one named twice is drawn twice.

| Column | Shows |
|---|---|
| `"diagnostics"` | A mark on each line with a diagnostic, for the worst one on it. |
| `"signs"` | A one-column sign that something attached to the line: a plugin's marker, for example. |
| `"diff"` | A mark on each line that differs from the last commit. |
| `"line-numbers"` | The line's number, or its distance from the cursor's line, as `line-number` says. |
| `"spacer"` | One blank column. |

`line-number` says what that column counts:

| Value | Shows |
|---|---|
| `"absolute"` | Each line's own number, from 1 at the top. The default. |
| `"relative"` | The cursor's line its own number, in `ui.linenr.selected`; every other line how many lines it is above or below it, so that `5 j` or `5 k` gets there. |
| `"both"` | Two columns: each line's own number, then its distance from the cursor's line (0 on that line). |

The distances count lines, not screen rows: with `soft-wrap` a line's
continuation rows have no number and do not count. With several selections
they count from the main one. With `"relative"`, insert mode and the
windows you are not editing show each line's own number, as Helix does;
`"both"` is the same everywhere. The column is as wide as the number of the
last line needs (three digits at least), the same for every value but
`"both"`, which takes twice that and a blank, so changing mode or window
never moves the text. `:set line-number relative` changes it for the
session; it applies to every window.

`"signs"` and `"diff"` take room only while there is something to show: the
signs column appears when the document holds its first sign and goes with
its last, and the diff column is there for a file that git has a committed
version of. So the default, `["diagnostics", "signs", "diff", "line-numbers",
"spacer"]`, costs nothing where neither applies. Nothing that comes with
celix makes signs yet; the column is there for plugins. A list without
`"signs"` hides them.

### Settings for one project

A project can have its own file, `.celix/config.toml`, at the top of the
project (the directory with `.git` in it, or where you made a `.celix`
directory). It is off by default, because a file in a project you only
downloaded should not change your editor. Turn it on in your own
`config.toml`:

```toml
[editor]
workspace-config = true
```

The project's file is then laid over yours. It cannot set `shell` or bind
a command line (`":..."`) or a macro (`"@..."`). `:config-open-workspace`
opens it.

## Themes

celix has three themes. `one-dark` is the default, with fixed colours and a
dark background. `terminal` uses only your terminal's own sixteen colours
and background, so it follows your terminal's palette. `paper` is light.

At the top of `config.toml`, before any `[table]`:

```toml
theme = "paper"
```

`:theme terminal` tries one for the session. `:theme` alone says which is
in use.

### Your own theme

A theme is a file `themes/<name>.toml` in your configuration directory.
It names the styles it changes and builds on another theme:

```toml
# themes/mine.toml
inherits = "paper"            # a built-in theme or another file; one-dark if left out
keyword = "plum"
"keyword.conditional" = { fg = "plum", modifiers = ["bold"] }
"diagnostic.error" = { underline = { style = "curl", color = "red" } }

[palette]
plum = "#9a3577"
```

Then `theme = "mine"` in `config.toml`.

- A style is a colour (`keyword = "plum"`, the text colour) or a table
  with `fg`, `bg`, `modifiers` and `underline`.
- A colour is one of the sixteen names (`red`, `light-red`, `gray`, `white`
  and so on), `default` for the terminal's own, a number from 0 to 255, a
  `"#rrggbb"` value, or a name from `[palette]`.
- Modifiers: `bold`, `dim`, `italic`, `underlined`, `reversed`,
  `crossed_out`.
- A style you give replaces the built-in one completely. `comment = {
  modifiers = ["italic"] }` is italic in the text's own colour, not italic
  and gray.
- A name with a dot in it needs quotes: `"function.builtin"`.
- Code is styled by the names a highlight query uses (`keyword`, `string`,
  `comment`, `function.builtin`...). A name falls back to the longest
  leading part the theme has: `function.method.call`, else
  `function.method`, else `function`. Names beginning `ui.` style the
  editor itself (`ui.selection`, `ui.statusline`, `ui.cursor`...).
- Mistakes in a theme are reported by file and line, as for the rest of
  the configuration. A misspelt name for code (`kyword = "red"`) is not,
  because any name might be one a query uses.

The two small themes in celix's `runtime/themes/` (`sepia` and
`sepia-quiet`) are examples to copy.

### A few changes to a theme

To change a style or two without a file, put a `[theme]` table in
`config.toml`. It names its base itself, since TOML cannot hold both
`theme = "x"` and a `[theme]` table:

```toml
[theme]
inherits = "terminal"
keyword = "magenta"
"function.builtin" = { fg = "accent", modifiers = ["bold"] }
"ui.selection" = { bg = "#3a3d41" }

[theme.palette]
accent = "#ffb454"
```

`:theme name` replaces the theme whole, including these changes, until the
configuration is reloaded.

Themes written for Helix are close to working here: the format is the same
in most respects. An interface name (`ui.` something) that celix has no
style for is reported as unknown, with its line.

To keep your terminal's own background under the default theme:

```toml
[theme]
"ui.background" = { bg = "default" }
```

## Key bindings

Every action is a named command, and keys only look commands up. The
default keys are in [KEYS.md](KEYS.md), with each command's name. In the
editor, `space space` lists the commands and the keys they have.

Bindings go under `[keys.<keymap>]`, laid over the defaults one key at a
time. You never restate the rest.

```toml
[keys.normal]
C-s = ":write"                          # a typed command
X = "extend_line_below"                 # a command, by name
A-j = ["extend_line_below", "yank"]     # several, in order
g = { q = ":quit" }                     # g, then q
Z = "no_op"                             # unbind a default key
A-x = "@j j d"                          # a macro: keys pressed as if you typed them

[keys.insert]
j = { k = "normal_mode" }               # j then k leaves insert mode
```

Keys are written like this: `a`, `A` (shift-a), `C-x` (Ctrl), `A-x` (Alt),
`S-tab` (Shift), `W-x` (Super), and the names `space`, `minus`, `enter`,
`tab`, `esc`, `backspace`, `del`, `insert`, `up`, `down`, `left`, `right`,
`home`, `end`, `pageup`, `pagedown`. A sequence is its keys in order, separated by spaces.

A few rules:

- A key either runs something or leads to more keys, never both. A new
  binding takes the place of any it makes unreachable. Replacing a default
  is the point and is not reported; replacing a binding of your own is.
- A macro (`"@..."`) can only be the last step of a list.
- Some keys cannot be told apart in a terminal without the kitty keyboard
  protocol: `C-i` is `tab`, `C-m` is `enter`, `C-[` is `esc`, and shifted
  symbols arrive as the symbol. `celix --health` lists any binding of yours
  that cannot work in such a terminal.

### Naming a group

The hint box shows the name of the group a key leads to. Give one with the
entry `"+name"`:

```toml
[keys.normal]
space = { "+name" = "Leader", x = ":write", w = { "+name" = "Window", v = "vsplit" } }
```

This adds `space x` and `space w v` to the space menu. Everything else
under `space` stays as it was.

### Describing a binding

The hint box shows what each key does in the words of its command. To give
a binding words of your own, write it as a table with two entries: `"+run"`,
which is what the key runs (a name or a list, as any binding), and
`"+desc"`, the description:

```toml
[keys.normal]
space = { x = { "+run" = ":write", "+desc" = "Save this file" } }
```

Such a table holds nothing else. The description belongs to the binding:
bind the key again and it is gone.

### Keymaps

The name after `keys.` is the keymap the keys belong to:

| Keymap | Used when |
|---|---|
| `normal`, `select`, `insert` | In that mode |
| `prompt` | Typing a command line (`:`) or a search |
| `picker` | A picker is open |
| `popup` | A hover popup is shown |
| `menu` | The completion or code action menu is shown |
| `snippet` | A snippet's tab stops are active |
| `shell` | A shell command is running |
| `dialog` | A yes-or-no question is shown |
| `explorer` | The file explorer panel has the focus |

A named keymap holds the keys that apply only while that part of the
editor is active, and each is rebound the same way:

```toml
[keys.picker]
C-j = "picker_next"
C-k = "picker_previous"
```

### Changing keys while the editor runs

```
:bind normal space z a -> :write ; close_buffer
:bind normal space z +name -> Mine
:bind normal space z a +desc -> Save and close
:unbind normal space z a
```

`:bind` takes a mode, keys, then `->` and the steps, separated by a `;`
standing on its own. A step is a command name, a typed command that starts
with `:`, or a macro that starts with `@`. Naming a group (`+name`) works
once something is bound under it, and describing a binding (`+desc`) once
the keys are bound. A binding lasts until the configuration
is reloaded. To keep it, put it in `config.toml`.

## Languages

`languages.toml` is a list of languages. celix comes with one, and yours is
read after it. It can add languages and change the ones celix has. Each
language is a table named for the language (small letters, digits, `-` and
`_`).

```toml
# runtime/languages.toml in your configuration directory
[justfile]
file-names = ["justfile", "Justfile"]
file-types = ["just"]
comment-token = "#"
source = "https://github.com/IndianBoy42/tree-sitter-just"
rev = "bb0c898a80644de438e6efe5d88d30bf092935cd"
```

- `file-types`: extensions, without the dot. `file-names`: whole file names.
  `shebangs`: interpreters named on a first line (`#!/usr/bin/env python3`).
  A file is matched by whole name first, then extension, then interpreter.
- `source` and `rev`: the git repository of the grammar and the exact commit
  to build. `celix --grammar install justfile` then fetches and builds it.
  This is how a grammar gets colour. See the list of what each key means at
  the top of celix's own `runtime/languages.toml`, which is the full
  reference.
- `comment-token`, `block-comment-tokens`: what `space c c` writes.
- `indent = { tab-width = 4, unit = "    " }`: used when a file's own
  indentation cannot be told.
- `format-on-save`, `insert-final-newline`, `trim-trailing-whitespace`,
  `auto-pairs`: the same as the settings of those names, for this language
  only. The language's word wins.

**Naming a language again changes only what you give.** Each key you
write replaces that key of celix's entry, and every other key keeps
celix's value. To change only Python's server:

```toml
[python]
language-server = ["pylsp"]
```

- A table (`indent`, `block-comment-tokens`, `queries`, `[name.config]`)
  changes key by key in the same way: `indent = { unit = "\t" }` keeps
  celix's `tab-width`, and a `[python.config]` table adds to the settings
  celix gives, or replaces the keys it names.
- To take a value away, give an empty list: `language-servers = []` leaves
  the language with no server, `shebangs = []` with no interpreters,
  `auto-pairs = []` with no pairs. A string is replaced, not taken away;
  `source = ""` leaves the language with nowhere to get a grammar from.
- A mistake in any key of the table changes nothing in that language: the
  problem is reported (`celix --health` lists them) and celix's entry stays
  as it is.
- A language celix does not know is new, and has only what you give it.

The entries in celix's own list are in `runtime/languages.toml`, beside the
executable.

Adding a language that celix does not know, grammar and queries, has its
own page: [LANGUAGES.md](LANGUAGES.md).

### Language servers

A language server gives diagnostics, go to definition, rename and more. celix
starts the one a language names the first time a file of that language is
shown, if the program is installed. `celix --health` lists each language's
server and whether it was found. [INSTALL.md](INSTALL.md#language-servers)
says how to install the usual ones.

```toml
[python]
language-server = ["pylsp"]            # the program, then its arguments
```

For several servers on one language, up to four:

```toml
language-servers = [["typescript-language-server", "--stdio"], ["eslint-lsp", "--stdio"]]
```

Every one is told of the file. A question goes to the first that can
answer, and diagnostics from all are shown together.

Settings for the server go in a table named for the language, with `.config`:

```toml
[python.config]
pylsp = { plugins = { pycodestyle = { maxLineLength = 100 } } }
```

They are sent as its initialisation options, and given to it when it asks
for its settings.

Other keys:

- `timeout = 60`: seconds the server is given to answer, for this language
  (the setting `language-server-timeout` is the default for all).
- `language-id = "shellscript"`: what the server is told the language is
  called, when it is not the language's name here.
- `format-on-save = true`: have the server format before a save.

`:lsp-restart` starts the server again, `:lsp-stop` stops it, and
`:lsp-log` shows what it wrote.

### Where grammars and queries go

celix looks for grammars, queries and `languages.toml` in three places, in
this order, each file on its own:

1. the directory in the `CELIX_RUNTIME` environment variable;
2. `runtime` in your configuration directory;
3. `runtime` beside the executable.

So you can replace one query file and nothing else:
`runtime/queries/<language>/highlights.scm` in your configuration directory
wins over the one celix comes with. Grammars you install go into the
second directory, under `grammars/`.

## Editorconfig

`.editorconfig` files are read for each file you open (`indent_style`,
`indent_size`, `tab_width`, `charset`, `insert_final_newline`,
`trim_trailing_whitespace`, `end_of_line`). They win over your settings and
over `languages.toml`. `editorconfig = false` turns this off.

## What is not here

- celix is not compatible with Helix's configuration, only close to it.
- Plugins are not configured here: they are Lua files in a `plugins`
  directory beside `config.toml` (see [PLUGINS.md](PLUGINS.md)), and
  `config.toml` never names one.
- `config.toml` takes `[editor]`, `[keys.*]`, `theme` and `[theme]`.
  Anything else at its top level is reported as not something celix can be
  configured with.
