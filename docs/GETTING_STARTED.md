# Getting started

Quick reference for editing with `celix`. For installation and optional tools (`rg`, language servers, C compiler) see [INSTALL.md](INSTALL.md); for every default binding see [KEYS.md](KEYS.md).

## Launch and quit

```sh
celix file.c                 # open file (or unsaved buffer if new)
celix +40 file.c             # start on line 40 (or file.c:40:5)
celix --vsplit a.c b.c       # open in side-by-side splits (--hsplit stacks)
cmd | celix                  # pipe stdin into a buffer
celix --health               # check tools, config, grammars, and LSP servers
```

Quit with `:q` (prompts if unsaved), save with `:w`, save and quit with `:wq`, force quit with `:q!`.

## Modes

| Mode | Status | Purpose |
|---|---|---|
| Normal | `NOR` | Move, select, and run commands (default) |
| Insert | `INS` | Type text (`i` before, `a` after, `o` new line below) |
| Select | `SEL` | Motions extend the selection instead of replacing it (`v` toggles) |

- `esc` leaves insert/select mode and collapses selections to 1-char cursors (or cancels a count/popup).
- `;` collapses selections to cursors without leaving the mode; `v` exits select mode while keeping the selection.

## Select first, then act

Every command operates on all current selections (at least 1 char in `NOR`). Select first (`w` then `d` deletes a word), then act.

| Keys | Action |
|---|---|
| `h j k l` | Move cursor left / down / up / right |
| `w` / `b` / `e` | Select next word / previous word / word end |
| `x` | Select full line (repeat to extend downward) |
| `f<c>` / `t<c>` | Select through / up to `<c>` on current line |
| `m i <o>` / `m a <o>` | Select inside / around text object (`w`, `(`, `{`, `f` fn, `c` class, `a` arg, `t` comment) |
| `m s<c>` / `m d` / `m r<a><b>` | Surround: add `<c>`, delete pair, replace `<a>` with `<b>` |
| `d` / `A-d` | Delete selection (yanking / without yanking) |
| `c` / `A-c` | Change selection (delete + enter `INS`, with/without yank) |
| `y` / `p` / `P` | Yank / paste after / paste before |
| `"<reg>` | Pick register for next yank/paste (`+` system clipboard, `_` discard) |
| `u` / `U` | Undo / redo (`A-u` / `A-U` step the undo tree chronologically) |

## Multiple selections

Overlapping selections merge automatically. Every edit runs at every cursor at once.

| Keys | Action |
|---|---|
| `C` | Copy selection onto the next line down |
| `A-/` | Select every regex match inside current selections |
| `S` | Split selections on regex matches |
| `A-s` | Split selection into one per line |
| `A-k` / `A-K` | Keep / remove selections matching regex |
| `,` | Keep only the primary selection |
| `;` | Collapse each selection to a 1-char cursor |
| `(` / `)` | Rotate which selection is primary |

## Navigation

| Keys | Action |
|---|---|
| `g g` / `g e` | Start / end of file (`<n>G` goes to line `<n>`) |
| `g h` / `g l` | Start / end of line |
| `/` / `?` then `n` / `N` | Search forward / backward (smart-case PCRE2 regex); next / prev match |
| `s` | Flash jump: dim screen, type to highlight matches, press label to jump |
| `g w` | Jump to any visible word via 2-letter labels |
| `m m` | Jump to matching bracket |
| `C-o` / `C-i` | Jump list back / forward |
| `g d` / `g r` / `K` | LSP go to definition / references / hover info |
| `] f` / `[ f` | Next / previous function (`] e`/`[ e` list entry, `] x`/`[ x` markup) |
| `] d` / `[ d` | Next / previous diagnostic |
| `] g` / `[ g` | Next / previous git change |
| `Z` | Sticky view mode (keeps `z` scroll keys active until another key) |

## Space menu

Pressing `space`, `g`, `m`, `z`, `[`, `]`, or `C-w` opens a live which-key hint box (`which-key-delay` / `which-key` in [SETTINGS.md](SETTINGS.md)).

| Keys | Action |
|---|---|
| `space space` | Command palette (all commands and bindings; `space ?` also works) |
| `space /` | Live project search with match preview (needs [ripgrep](INSTALL.md#ripgrep)) |
| `space '` | Reopen last picker |
| `space f` | **Files:** `f` find file, `d` current dir, `r` recent 50, `o` under cursor, `c` open `config.toml` |
| `space b` | **Buffers:** `b` switch, `n`/`p`/`a` next/prev/alternate, `w` save, `d` close, `o` close others |
| `space s` | **Search:** `s`/`S` file/project symbols, `g`/`d` project/dir grep, `j` jump list, `r` registers |
| `space c` | **Code:** `c`/`b`/`l` comment (toggle/block/line), `a` actions, `r` rename, `f` format, `h` refs, `C i`/`C o` calls |
| `space d` | **Diagnostics:** `d` file, `D` workspace, `n`/`p` next/prev |
| `space g` | **Git:** `g` changed files, `n`/`p` next/prev hunk, `r` reset hunk to `HEAD`, `b` line blame |
| `space w` | **Windows:** split (`v`/`s`), focus (`h`/`j`/`k`/`l`), close (`q`), only (`o`) |
| `space e` | **Explorer:** `e` toggle tree, `f` focus tree, `r` reveal current file |
| `space m` | **Marks:** `m <c>` set mark, `g <c>` jump to mark, `l` list marks (jumps push to `C-o`) |
| `space y`/`Y`/`p`/`P`/`R` | System clipboard yank, yank main, paste after/before, replace |

## Pickers and file explorer

- **Pickers** (`space f f`, `space b b`, `space /`, `space space`): narrow by space-separated fuzzy terms (`mnc` -> `src/app/main.c`) or glob patterns in file pickers (`*.go`, `src/*.c`). Move with `C-n`/`C-p` or arrows, `enter` opens, `C-v`/`C-s` opens in vsplit/hsplit, `C-space` multi-marks items to open together, `C-t` toggles preview, `esc` cancels.
- **File explorer** (`space e e`, width via `panel-width`): `j`/`k` move, `enter`/`l` open file or dir, `h` collapse dir, `a` create file (trailing `/` for dir), `r` rename, `d` permanent delete (asks first; large dirs delete in background), `A-h` toggle hidden files, `R` refresh, `esc` return to buffer. Scriptable via `:explorer-new`, `:explorer-rename`, `:explorer-delete` (add `!` to skip prompt).

## Command line and substitution

Press `:` to run commands (`tab` completes names):

```text
:w / :w! / :w path      save / force-save (creates dirs) / save as
:o path                 open file
:reload / :reload!      re-read file from disk (auto-reloads clean buffers)
:set opt val            change setting for this session (:toggle bool-opt)
:theme name             switch theme for this session
:sh cmd                 run shell command (| pipes selections, ! inserts output)
```

Substitute with `:s` using PCRE2 regex (smart-case by default; flags `g` all on line, `i`/`I` case):

```text
:s/old/new/g            replace all on lines touched by selections (one undo step)
:%s/(\w+) (\w+)/\2 \1/  whole file; & or \0 is full match, \1-\9 capture groups
:5,10s#/usr#/opt#g      line range ('.' cursor, '$' end) with custom delimiter
```

## Undo, recovery, and languages

- **Persistent undo & recovery:** File undo history is logged to disk (~1 s interval; disable with `undo-file = false`) and reloaded on reopen. After a crash or `SIGTERM`, reopening prompts to **Replay**, **Put aside**, or **Cancel** (with `.celix-recovery` snapshots on signal exit; details in [TROUBLESHOOTING.md](TROUBLESHOOTING.md#the-editor-ended-and-i-lost-changes)). Auto-save is optional (`auto-save-focus-lost`, `auto-save-delay`).
- **Syntax & LSP:** Install additional tree-sitter grammars with `celix --grammar install <lang>` (or `:grammar-install <lang>`). Optional `rainbow-brackets = true`; LSP semantic tokens apply automatically when a server is installed (disable with `semantic-tokens = false`; [INSTALL.md](INSTALL.md#language-servers), [LANGUAGES.md](LANGUAGES.md)).
- **Next:** [CONFIGURATION.md](CONFIGURATION.md) (config & keybinds) · [KEYS.md](KEYS.md) (all keys) · [SETTINGS.md](SETTINGS.md) (all settings) · [PLUGINS.md](PLUGINS.md) (Lua plugins)
