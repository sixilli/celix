# celix

A modal, selection-first terminal text editor in C, in the spirit of Helix:
multiple selections, tree-sitter, LSP, and sensible defaults out of the box.
Configured with one TOML file, extended with Lua plugins.

Status: feature-complete pre-release (`v0.1` candidate). `celix` edits
with multiple selections, persistent undo and crash recovery, tree-sitter
syntax highlighting and text objects (with 18 languages bundled in release
archives), LSP diagnostics/completions/hover/rename/formatting, live
project search and glob-aware file picking, git diff/blame, TOML
configuration with themes, and a Lua 5.4 plugin runtime with seven proof
plugins in `examples/`. See [ROADMAP.md](ROADMAP.md) for the full list.

This file records project-level decisions. Code-level rules live in
[AGENTS.md](AGENTS.md). Planned features are in [ROADMAP.md](ROADMAP.md).

## Goals

1. **Fast, and measurably so.** Startup time and input latency are tracked
   numbers (see [Performance](#performance)), on every platform, with Windows
   treated as a first-class target.
2. **Modular inside, extensible outside.** The code is split into strict
   layers. Lua plugins add commands, keys, marks on the text, status line
   parts and windows of their own through an API; they do not write to the
   screen, and they do not replace the editor's own interface parts.
3. **Robust.** Every runtime failure is a status code that somebody handles.
   An error in a command, plugin or language server never costs the user
   their buffer.
4. **Predictable code.** Everything has one obvious home, nothing is
   duplicated, and the rules are enforced by the build.

## Non-goals

- Matching Neovim's extensibility. Neovim is the measure, and the test is
  that a handful of the plugins in the LazyVim distribution can be written
  for celix; but there is no remote UI protocol, no Vimscript, no embedded
  terminal for now, and no plugin running off the main thread.
- Compatibility with Helix or Neovim configuration or plugins.
- A GUI.

## Decisions

### Language and build

- C11. CMake with presets, Ninja generator.
- Compilers: MSVC on Windows, GCC and Clang elsewhere. MinGW GCC also builds.
- Everything is linked statically, including the C runtime on Windows, so
  startup does not pay for locating and loading DLLs.
- Diagnostics are as strict as each compiler allows, and warnings are
  errors. Three layers, all expected to stay clean:
  - the normal build: a long warning list for GCC, Clang and MSVC, including
    conversion, sign, shadowing, format and prototype checks;
  - the `analyze` presets: GCC `-fanalyzer` and MSVC `/analyze`;
  - the `tidy` preset: clang-tidy, configured by `.clang-tidy`.
- Formatting is defined by `.clang-format`.

### Dependencies

Hard dependencies, vendored and built from source:

| Need | Library | Notes |
|---|---|---|
| Event loop, processes, pipes, TTY | libuv | |
| Configuration file | tomlc17 | Parses from memory, and gives the line of every value, which is what makes precise error messages possible |
| Plugins | Lua 5.4.9 (PUC), vendored | Its memory comes from an arena through `mem/heap`, under a cap (`plugin-memory-limit`). The interpreter is created only if a `plugins/` directory exists beside the configuration file, and after the first frame |
| Syntax tree, text objects, indentation | tree-sitter | Grammars are loaded on first use of a language |
| JSON for LSP and DAP | yyjson | Parses into a per-message arena |
| Regex | PCRE2 | With its JIT. Wrapped by `core/regex`, the only file that includes it |
| Grapheme segmentation, display width | utf8proc | |

Soft dependencies, found on `PATH` at run time:

| Tool | Feature that needs it |
|---|---|
| ripgrep (`rg`) | Global search |
| git | Fetching grammars; later, the diff gutter |
| A C compiler | Building grammars |
| A clipboard tool (Linux) | The system clipboard |

A feature whose tool is missing says so in the message line, with what to
install, and does nothing else; nothing fails for want of one. Each
feature looks for its tool when it is used. `celix --health` looks for all
of them and prints what it found. How to install each, system by system,
is in [docs/INSTALL.md](docs/INSTALL.md), which is the page for someone
setting celix up rather than working on it.

Written in-house, because no C library fits or the code is the heart of the
editor: text buffer (rope), terminal renderer and input parser, fuzzy
matcher, containers, gitignore-aware file walking.

Development-only: Tracy (profiler), fetched only by the `profile` presets.

Dependencies may use the C heap. Our own code does not (see Memory).

### Platforms

Cross-platform support is a requirement, not a later port.

- Windows, Linux and macOS are equal targets, on x86-64 and ARM64. 64-bit
  only: the memory design relies on a large address space.
- All operating-system differences live in `platform/`. libuv covers most of
  them; where behaviour still differs (process trees, path identity, atomic
  rename, console input) the difference is handled once, there, and follows
  what Helix and Neovim do unless there is a reason not to.
- Development happens on Windows. The Linux build is built and tested, with
  and without sanitizers, through WSL (`tools/linux_check.sh`) after each
  piece of work that touches portable or POSIX code. macOS can only be
  compile-checked from here, so anything specific to it (`pbcopy`, its
  terminal) is unverified until it runs on a Mac. Continuous integration
  comes later.
- Terminals: Windows Terminal is the primary target during development. A
  terminal emulator library (candidate: libghostty-vt, test-only, to be
  evaluated) is planned as an automated check that the bytes we emit produce
  the screen we intended. Tests against real pseudo-terminals come later.
- Character width: celix uses Unicode tables for width and offers an
  ambiguous-width setting. Terminals that disagree with the tables can still
  misrender some emoji; the documentation will recommend terminals and fonts
  known to behave. Bidirectional text is not supported.

### Grammars

Grammars are distributed the way Helix does it:

- Each grammar is a shared library, loaded the first time a file of that
  language is opened. None are linked into the binary, so the executable
  stays small and startup does not pay for languages that are not used.
- Release packages ship prebuilt grammars for all 18 built-in languages
  for each platform (alongside their upstream licences under
  `licenses/grammars/`), so users need no C compiler out of the box.
- Installing one is never automatic. Opening a file whose language has no
  grammar says so once, with the command that gets it; nothing is fetched
  until that command is given. A grammar is code the editor runs, and
  fetching code is not something to do as a side effect of opening a file.

**The list of languages** is a file, `languages.toml`, in a runtime
directory. For each language it gives the name, the file types, and
where the grammar comes from: a git repository and an exact commit.

```toml
[rust]
file-types = ["rs"]
source = "https://github.com/tree-sitter/tree-sitter-rust"
rev = "77a3747266f4d621d0757825e6b11edcbf991ca5"
```

celix comes with a list of eighteen: bash, c, cpp, css, go, html, java,
javascript, json, lua, markdown, markdown_inline (only ever inside
Markdown), python, rust, toml, typescript, tsx, zig. A
`languages.toml` in your own runtime directory is read after it and can
add languages or change these.

**Installing a grammar:**

| | |
|---|---|
| `:grammar-install rust` | in the editor: fetch and build, in the background; the file is coloured when it is done |
| `:grammar-install` | the same, for the language of the file on screen |
| `celix --grammar install rust python` | from a shell |
| `celix --grammar install` | every language in the list |
| `celix --grammar fetch`, `celix --grammar build` | the two steps apart |

Fetching needs git. Building needs a C compiler: the one `CC` names, or
the first found of `cl` (Windows, and only from its own command prompt),
`cc`, `gcc`, `clang`, `zig`. [docs/INSTALL.md](docs/INSTALL.md) says how to
get one on each system; `celix --health` shows which will be used. What is installed goes into the first
runtime directory (below), under `grammars/`, with the source under
`grammars/sources/`. The query files of the grammar's repository go under
`queries/`, but not one that celix already has in another runtime
directory: for the languages on its list it comes with highlight queries
(below), and those are the ones written for the commit that is built.

**The runtime directories.** Grammars and the query files that go with
them live in one:

```
runtime/languages.toml
runtime/grammars/<language>.dll      (.so on Linux and macOS)
runtime/queries/<language>/highlights.scm
runtime/queries/<language>/textobjects.scm
runtime/queries/<language>/indents.scm
runtime/queries/<language>/locals.scm
```

Three places are searched, in this order, each file on its own, so that a
user can replace one query file and nothing else:

1. the directory named by the `CELIX_RUNTIME` environment variable;
2. `runtime` in the user's celix directory, beside `config.toml`;
3. `runtime` beside the executable, which is where the build puts it.

`celix --health` lists the directories, the grammars that load from them,
those that are missing, and anything wrong with a `languages.toml`.

The build itself makes one grammar, C, from the source vendored under
`third_party/grammars/`, so that C works with nothing installed and the
tests have a grammar to use.

**Where the queries come from.** The highlight queries are
nvim-treesitter's, vendored under `third_party/nvim-treesitter/` (Apache
2.0) and copied into the runtime directory by the build; the text-object
queries are written here (`runtime/queries/`). None is from Helix (see
Licensing). Three things follow from using nvim-treesitter's:

- **A query and its grammar go together.** Each query is written for one
  commit of its grammar, so the `source` and `rev` of every language in
  `languages.toml` are the ones nvim-treesitter pins at the commit the
  queries were taken from (`third_party/README.md` records it). Update
  the two together.
- **The names are Neovim's**: `@keyword.return`, `@variable.member`,
  `@function.method.call`, and those are the names a theme styles (see
  Themes). `@none` draws ordinary text over what a larger node was given;
  `@spell`, `@nospell` and `@conceal` mean nothing here.
- **A query file may add to others**, named in comment lines at its top:
  `; inherits: ecma,jsx`. Those are directories of queries, not
  necessarily languages; a name in brackets counts only in the file of
  the language being loaded.

**Adding a language of your own**: give it a section in your own
`languages.toml` with `file-types`, and run `celix --grammar install
<name>`. `docs/LANGUAGES.md` walks through it. The grammar comes from
`source` and `rev` if the section gives them, from `path` (a full path to
a grammar on this machine, built where it is) if it gives that, and
otherwise from nvim-treesitter's list at the commit celix pins, queries
included. `queries = { source, rev, path }` names a repository of queries
kept apart from the grammar.

**Known limits:**

- **Verified on Windows and Linux** (all 18 languages): fetched, built,
  loaded with nothing left out of their queries, and tested for highlights,
  text objects, indents, locals and Markdown layers (`CELIX_TEST_GRAMMARS=1`,
  see `tests/syntax/test_grammars.c`). macOS builds and packages in CI.
- **Nested languages are layers**: the code in a Markdown fence, the
  script in an HTML page and the like are parsed with their own grammar,
  where the language's `injections.scm` (vendored from nvim-treesitter)
  says, up to four deep, and coloured over the text around them. A
  language whose grammar is not installed keeps the colours around it.
  Patterns that use `#offset!`, `#gsub!`, `injection.self` or
  `injection.parent` are left out. Text objects, pairs and the
  syntax-aware selections use the document's own tree only. The layers
  are looked for again over the whole tree after every change: 2000
  layers cost about 9 ms a key (`bench/micro.c`).
- **Text objects exist for nine languages** (`m a f` and the like: C, Go,
  Java, JavaScript, Lua, Python, Rust, TypeScript, Zig): the grammars'
  repositories do not have such queries, so each is written here.
- **A grammar with a part written in C++** needs a C++ compiler (`$CXX`,
  then `cl`, `c++`, `g++`, `clang++`, `zig`); without one its install
  ends with a message. None of the eighteen has such a part. A grammar
  that needs `tree-sitter generate` is refused.
- **A query file in your runtime directory is kept** when a grammar is
  built again, if you put it there or changed it, and it is used ahead of
  the one celix comes with.
- **One install at a time in the editor**; from a shell, one after
  another. Each commit of a grammar is kept beside the others
  (`grammars/<name>@<commit>`), and the one in use is a copy under the
  plain name, so going back to a commit built before compiles nothing.
  Queries are those of the last install.
- **A language is loaded on a worker** the first time one of its files
  is opened in a running editor: the file is drawn plain at once and
  gains colour when the language is ready. A file named on the command
  line waits for its language before the first frame.
- **Rainbow brackets** (`rainbow-brackets`, off by default) colour
  brackets by depth in the tree, with the theme's `rainbow.1` and up, or
  its keyword, string, function, type, constant and number colours when
  it has none. Depth starts again in a nested language.
- **Languages are told apart** by a whole file name, then the extension
  (exact case first, then any case), then the interpreter named on a
  `#!` first line: `file-names`, `file-types` and `shebangs` in
  `languages.toml`.
- **Markdown's grammar is two that work together**: one for its blocks,
  and `markdown_inline` for what is inside a line (emphasis, links, code
  spans), which is a layer; install both.
- **Nothing checks what was fetched** beyond git's own check that it is
  the commit asked for.

### Architecture

The source tree is a stack of packages. A package may include only itself
and the packages below it; the build fails otherwise.

```
app/        main, command line, wiring
plugin/     the Lua boundary: the interpreter, plugin entries, the API
editor/     editor state and services: documents, views, commands, health
term/       the terminal: turns grids into escape sequences
lsp/        language servers: the protocol, its JSON, its positions
syntax/     syntax trees (tree-sitter): languages, parsing, highlighting
platform/   the only code that talks to the operating system
core/       pure logic: strings, paths, later rope, selections, transactions
prof/       profiling hooks
mem/        allocators
port/       interfaces the low layers need the OS to provide
base/       types, status codes, assertions
```

- **Pure core, I/O at the edges.** `core/` takes bytes and structs in and
  returns structs out. It never reads a file, a clock or the environment.
  Parsers take a buffer and a length; state machines take events and return
  actions that a higher layer carries out. This makes the core testable
  without mocks and suitable for fuzzing.
- **Ports.** When a low layer needs the OS (the arena needs virtual memory,
  the profiler needs a clock) it declares the function it needs in `port/`
  and `platform/` implements it.
- **State and drawing are separate.** The editor produces a grid of cells;
  the terminal layer turns the grid into bytes. The editor can therefore run
  headless, which is how it will be tested and benchmarked.
- **Fat structs.** State lives in a few large, plainly visible structs
  rather than many small objects linked by pointers.

Ideas taken from Helix, reimplemented from their concepts:

- Selections as ranges with an anchor and a head; every edit applies to all
  selections.
- Edits as transactions: change sets of retain / delete / insert operations
  that can be composed, inverted for undo, and used to map positions.
- A keymap trie, and commands as functions over a context struct.
- Positions are byte offsets (not character indices), which matches
  tree-sitter, PCRE2 and LSP's UTF-8 position encoding.

### Memory

- Arenas are the default allocator: a large virtual reservation, committed on
  demand, released all at once or rewound to a mark.
- Standard lifetimes: a permanent arena for the session, a scratch arena
  rewound after every command and frame, and purpose-specific arenas (per
  document, per LSP message, undo history).
- Where lifetimes are irregular (rope nodes, libuv handles) the code uses
  pools and free lists built on arenas.
- Our code never calls `malloc`, `free` or their relatives. The build checks.

Threads and shared text:

- An arena belongs to one thread. Each background job gets its own.
- The rope is the deliberate exception to "arenas everywhere". Its nodes are
  immutable and shared between versions of the text, reference-counted
  atomically, and allocated from a thread-safe pool. Taking a snapshot of a
  document is retaining its root, so a parser, a save or a language-server
  sync can read a consistent version on another thread while editing
  continues. One case changes a node: an edit inside a single leaf whose
  whole path from the root is held by the document alone (typing within
  an undo step, with no snapshot out) is made in that leaf. A node any
  snapshot can reach is never changed.
- Editor state is touched only by the main thread. Background jobs receive
  snapshots and plain data, and hand results back to the main thread.
- There is one lock. The undo log is flushed to the drive by a job, so
  that a slow disk does not freeze typing, and that job's record holds a
  mutex for as long as the flush takes. It is how the main thread waits
  for a flush in flight before it renames or replaces the log (Windows
  refuses both while the file is open); it guards that record's file
  handle and result, and nothing else.

Marks that code puts on the text (`core/decoration`): a range with a style,
a sign in the `signs` gutter column, text after the line's end, or text
drawn over it, grouped by owner so that one owner clears its own at once.
They move through every edit, undo and redo. A lookup for a frame costs by
what is on screen, and an edit maps only the marks between its first and
last place; the rest are shifted as one. Diagnostics, semantic tokens and
inlay hints keep their own stores. Status line segments set by code
(`editor/segments`) and commands registered while the editor runs
(`command_register`) are the other parts built for plugins to stand on.

Undo history:

- History is kept in memory up to a configurable limit (`undo-memory-limit`,
  1 GB per document by default). When a new step does not fit, older
  revisions spill to an append-only log on disk (`undo-file`), which also
  provides persistent undo and crash recovery; if no log is enabled, the
  in-memory tree is trimmed and the message line notes that older undo
  steps were discarded. The edit itself always succeeds.

### Errors

- A function that can fail returns a `Status` and passes results through
  out-parameters. The compiler warns when a `Status` is ignored.
- Human-readable context travels in an `Err` struct, filled in once at the
  point of failure.
- Assertions are for programmer mistakes only, never for conditions that can
  happen at run time.

Details and the allowed exceptions are in AGENTS.md.

### Ending badly

- **A crash** (a fatal signal, an unhandled exception) puts the terminal
  back, ends the child processes, and adds one line to the log. It writes
  no recovery files: the handler may have interrupted an edit, and
  walking the text from there is not sound.
- **A request to end** (SIGTERM, SIGHUP, SIGINT; console close, Ctrl-Break
  on Windows) and **a failed assertion on the main thread** write each
  unsaved buffer to `<file>.celix-recovery` beside its file (a buffer
  with no file goes to the log's directory). The file itself is never
  written. Opening a file that has a recovery file says so; nothing is
  restored or deleted for the user.
- **A watchdog thread** logs when the main loop has not turned for five
  seconds, and when it turns again.
- **Known limits:** Windows log-off and shutdown go the way of a crash.
  A child outlives an editor killed outright with SIGKILL.

### Key bindings

Rebinding keys is a core part of how people use a modal editor, so it is a
first-class feature and not a layer added on top.

- Every user-visible action is a named command. Keys never do anything
  themselves; they are looked up in a keymap that names a command.
- The default keymap is data in the same form as the user's, compiled in.
  There are no hard-coded keys in the C code, so anything that has a default
  binding can be rebound or unbound, in every mode and minor mode.
- A binding in `config.toml` can map a key or a key sequence to: a command;
  a typed command with arguments (`:write`, `:set ...`); a list of commands
  run in order; a nested table of further keys (a custom minor mode); a
  macro of raw keys, written `"@j j d"` (pressed as if typed; in a list it
  can only be last); or a command registered by a plugin. It can also unbind
  a default. `:config-problems` lists what was reported, and `enter` on
  one opens the file at that line.
- A key either runs something or leads to further keys, never both, so a
  new binding takes the place of the ones it makes unreachable. Replacing
  what the defaults bind that way is the point of rebinding and is not
  reported. Replacing a binding of your own is: two of your bindings cannot
  both stand, and the report says which was lost.
- A table of keys can name its group for the which-key hints with the
  entry `"+name"`:
  `space = { "+name" = "Leader", w = { "+name" = "Window", v = "vsplit" } }`.
- `:bind <mode> <keys> -> <steps>` binds keys for the session, and
  `:unbind <mode> <keys>` removes a binding (and everything below it):
  `:bind normal space x -> :write ; buffer_close`. The steps are what a
  binding in the file may be, separated by a `;` standing on its own; an
  `@keys` step takes the rest of the line, so it comes last. Both last
  until the configuration is reloaded. `:bind normal space x +name -> Mine`
  names the group the keys lead to. Keys written as pasted text
  (`paste:`) are refused in a binding: nothing can press them.
- User bindings are merged over the defaults per mode, key by key, so
  changing one key does not mean restating the rest.
- One documented key notation (`C-x`, `A-left`, `S-tab`, `space`, ...) is
  used in the config, in which-key hints, in documentation and in error
  messages.
- Problems are reported precisely and never silently: an unknown command, a
  malformed key, a sequence shadowed by a shorter binding, or a key the
  current terminal cannot distinguish (some modifier combinations need the
  kitty keyboard protocol). `celix --health` lists the last kind.
- Which-key hints, the command palette and the generated keymap reference
  all read the live keymap, so they always show the user's bindings.
- Bindings can be changed at run time and reloaded without restarting.

### Editing model

Selection first, as in Helix and Kakoune: select something, then act on it.

- There may be any number of selections. Every command applies to all of
  them, and selections that come to overlap merge.
- Outside insert mode a selection always covers at least one character. The
  cursor is not a separate thing: it is the character at the moving end of
  the selection.
- Plain movement moves a one-character selection. In select mode the same
  keys extend the selection instead, turning it round if the cursor crosses
  the fixed end.
- Word movements select what they cross, and repeating one walks on word by
  word. Words do not reach across lines: a movement stops at the end of the
  line and the next one starts beyond the line break.
- In insert mode each selection is a bar between two characters.
- Escape always steps back towards a bare cursor: out of insert or select
  mode, and from normal mode it drops the selection.
- Undo steps: each command outside insert mode is one step; everything done
  during one stay in insert mode is one step.

### Search and patterns

- Patterns are PCRE2 regular expressions, always compiled the same way:
  UTF-8 with Unicode classes and case folding, `^` and `$` at every line
  whatever its line ending, `.` not crossing lines. `core/regex.h` is the
  full statement.
- Case is "smart": ignored unless the pattern contains a capital letter.
  `search-smart-case = false` under `[editor]` makes case always count.
- A match is never empty. Nothing in an editor wants the empty match of
  `x*` at every position, and ruling it out removes a class of loops that
  do not advance.
- A search may not hang the editor. Each one has an allowance of work that
  grows with the size of the text; a pattern that backtracks without end
  ("catastrophic") is abandoned and reported, in well under a second.
- Search (`/`, `?`) and the commands that reshape the selection by pattern
  (`s`, `S`, `A-k`, `A-K`) show their effect while the pattern is typed, and
  Escape puts the selection and the view back.
- `n` and `N` go round the ends of the document and say so; with
  `search-wrap-around = false` they stop at the last match and say "No
  more matches". In select mode each match is added to the selection
  rather than moved to.
- Select, split, keep and remove apply the pattern to each selection on its
  own, so `^` and `$` there mean the ends of the selection.
- Matching runs over the rope's chunks, with no copy of the document.
  **Known cost:** a pattern that uses `\G` or a `(*VERB)` cannot be matched
  that way and first copies the document out of the rope (about 0.05 ns
  per byte, plus the memory). Backward search walks matches from the top
  of the document.

### Registers

A register is a named place for text, named by one character. `"` followed
by a name chooses the register for the next command: `"ay` yanks into `a`,
`"ap` pastes from it. In insert mode `C-r` and a name inserts one; on the
command line and in a picker it inserts the register's first value, up to
its first line break. While a name is awaited the registers that hold
something are listed, as `:reg` lists them.

- A register holds a list: one value per selection when it was written.
  Pasting gives each selection its own value, repeating the last if there
  are more selections than values.
- With no register chosen, commands use `"`. `d` and `c` yank what they
  remove, as in Helix; `A-d` and `A-c` do not.
- Names with a meaning:

  | Name | |
  |---|---|
  | `"` | The default |
  | `_` | Keeps nothing: `"_d` deletes without yanking |
  | `/` | The last search pattern; writing it sets what `n` looks for |
  | `+` | The system clipboard |
  | `*` | The primary selection (X11 and Wayland) |
  | `%` | Read-only: the document's file name |
  | `#` | Read-only: 1, 2, 3... one per selection |
  | `.` | Read-only: the selected text |
  | `:` | Read-only: the last command line run |
  | `@` | Where a macro is recorded when no register is chosen |

- The clipboard holds one piece of text, so several values are joined with
  line breaks on the way out. If the clipboard still holds that same text
  when it is read back, the values come back separately.
- How the clipboard is reached is in `platform/clipboard.h`: the Windows
  API, `pbcopy`/`pbpaste`, or `wl-clipboard`, `xclip` or `xsel`. These are
  soft dependencies like ripgrep: `celix --health` says which is in use,
  and with none, `+` and `*` behave as ordinary registers.
- A helper program that hangs is given two seconds and then killed; the
  editor never waits longer on the clipboard.
- Text put into a document, from a register, the clipboard or the
  terminal's paste, takes the document's line ending. Text going out to
  the clipboard is as it was yanked.

### Default keys

The goal is to do everything Helix does, not to put it on the same keys.
Today the default keymap follows Helix: someone who knows Helix finds the
same key doing the same job in normal, select and insert mode, in the `g`,
`m`, `z`, space and bracket prefixes, and on the command line (`:w`, `:q`,
`:wq`). That will change where a clearer arrangement is worth it:

- **Decided (2026-12-09): logical grouping is worth an extra keystroke**,
  above all for actions used now and then. The `space` menu is to become
  groups of related commands, each a key deeper (files, search, code,
  buffers, windows, version control), as LazyVim arranges its leader
  key, so that the which-key box reads as a short list of groups and
  each group as a short list of actions. Keys pressed all day (motions,
  editing, `g d`) stay one or two keys.
- The regrouping is not done yet; it is in ROADMAP.md under "Helix keymap
  parity".

- The layout comes from Helix's published keymap documentation. It is a
  description of which key does what, written out afresh as our own table
  of bindings to our own commands; nothing is taken from Helix's source.
- A key whose feature does not exist here yet (only `space G`, debugging,
  today) is still in the table, bound to a placeholder that says "... is
  not implemented yet". The whole layout can be read in one place
  (`src/editor/command.c`).
- `Z` stays in the view keys: each key under `z` then runs without the
  prefix, until a key that is not one of them, which leaves and is pressed
  as usual. Any prefix can be made to stay the same way from the
  configuration: `Y = ["sticky_prefix", "@g"]`.
- `g m` goes to the buffer, other than this one, edited most recently.
- `] e` and `[ e` go to the next and previous entry of a list (an
  argument, an element, a field; `m a e`, `m i e`), `] x` and `[ x` to the
  next and previous markup element (HTML, JSX; `m a x`, `m i x`).
- The `space` menu is laid out in groups, so its keys differ from Helix's:

  | Keys | Does | In Helix |
  |---|---|---|
  | `K` | Show hover info | `space k` |
  | `A-k` | Keep selections matching a pattern | `K` |
  | `space space` | Command palette | `space ?` (also kept) |
  | `space f f`, `f d`, `f o`, `f c` | Find file; in this directory; file under selection; open the configuration | `space f`, `space F`, `g f`, `:config-open` |
  | `space s s`, `s S`, `s g`, `s d`, `s j`, `s r` | File symbols; project symbols; search project; search directory; jump list; registers | `space s`, `S`, `/`, `.`, `j`, none |
  | `space c c`, `c b`, `c l` | Toggle comment; block; line | `space c`, `C`, `A-c` |
  | `space c a`, `c r`, `c f`, `c h` | Code actions; rename; format; select references | `space a`, `r`, `=`, `h` |
  | `space b b`, `b n`, `b p`, `b a` | Buffers; next; previous; last used | `space b`, `g n`, `g p`, `g a` |
  | `space b w`, `b d`, `b o` | Save; close the buffer; close the others | `:w`, `:bc`, `:bco` |
  | `space g g`, `g n`, `g p` | Changed files; next and previous change | `space g`, `] g`, `[ g` |
  | `space g r`, `g b` | Put the change under the cursor back to `HEAD`; who changed the line last | `:reset-diff-change`, none |
  | `space d d`, `d D`, `d n`, `d p` | File diagnostics; all; next; previous | `space d`, `D`, `] d`, `[ d` |

  `space /`, `=`, `g f`, `g n`, `g p`, `g a`, `] g`, `[ g`, `] d` and `[ d`
  keep their Helix meaning as well; the clipboard keys (`space y Y p P R`)
  and `space '` are unchanged.
- Behaviour behind a key is ours and can differ in detail. Known
  differences are listed in ROADMAP.md under "Helix keymap parity".

### Shell commands

- `|` pipes each selection through a command line and puts what it writes
  in its place (`:pipe`); `A-|` pipes and ignores the output (`:pipe-to`);
  `!` and `A-!` run the command once and put its output before or after
  each selection (`:insert-output`, `:append-output`); `$` keeps the
  selections for which the command ends with 0. `:sh` (`:run-shell-command`)
  shows the output, in the message line if it is one line that fits and in
  a popup if not.
- The line is given to the `shell` setting's words, `sh -c` by default and
  `cmd /C` on Windows, as one argument. This is the one place a program is
  run from a shell string: the line is the user's own.
- Commands run on the event loop and the editor goes on; `esc` or `C-c` in
  normal mode stops them (`[keys.shell]` rebinds). The result is one undo
  step. It is dropped, and said to be, if the text changed meanwhile, a
  command ended with other than 0 (the first line of its error output is
  shown), it ran for more than 30 seconds, or it wrote more than 16 MB.
- One line break at the end of the output is dropped unless the selection
  ends in one, so a word piped through `tr` stays a word. Line endings
  become the document's.

### Going to a word on screen

- `g w` draws a two-letter label over each word in the window, nearest the
  cursor first; typing a label selects that word (in select mode, extends
  the selection to it) and records a jump. Any other key, or `esc`,
  cancels.
- `jump-label-alphabet` under `[editor]` sets the letters used (2 to 32
  printable ASCII characters); the theme name is `ui.virtual.jump-label`.

### Jumps

- Commands that move far record where they left from: a search, going to
  a line or to either end of the file, and changing buffer. `C-s` records
  the current place by hand.
- `C-o` goes back through the record and `C-i` (or `tab`, the same key in
  most terminals) forward again, across buffers, restoring the whole
  selection. Going back from the newest place records it first, so that
  forward returns to it.
- Recording while part of the way back discards what lay ahead, as a
  browser does. Thirty places are kept. Closing a buffer drops its jumps.
- A jump follows its text: every edit, undo, redo, language-server edit
  and reload carries the recorded places along. A place whose text has
  been deleted is left where the text was.

### Macros and repeat

Both are built on one thing: a run of keys that is kept and then pressed
again, exactly as if typed.

- `Q` starts recording and `Q` again stops. The keys go to register `@`,
  or the one chosen with `"`, as text in key notation (`A ! esc j`). A
  macro can therefore be pasted, edited and yanked back, or written by
  hand. `q` replays it, with a count to do so several times.
- `.` repeats the last insertion: the command that entered insert mode
  (`c`, `o`, `A`...) and everything typed until leaving it.
- Replayed keys go through the keymaps in force at the time, so a macro
  means what its keys mean now.
- Each replayed command is its own undo step, as if typed.
- A macro may use `.`, and may replay another macro, up to eight deep.
  Past that the whole replay stops with a message, which is how a macro
  that replays itself ends.
- Text pasted from the terminal while recording, or during an insertion
  that `.` repeats, is kept and pasted again on replay. In a register
  each paste is one word, `paste:` and the text, with blanks, control characters and
  `%` written `%XX`: `g g i paste:ab%20c esc`.

### Indentation

```toml
[editor]
indent = 0   # the default: one level is a tab; 1 to 16 makes it that many spaces
```

- `tab` in insert mode and `>` add one level; `<` removes one.
- A new line (`enter`, `o`, `O`) starts with the indentation of the line it
  was opened from, and one level more after an opening bracket.
- `backspace` in indentation made of spaces goes back to the previous
  stop.
- A file's own indentation is detected when it is read and used for that
  buffer in place of `indent`; `:indent-style tabs` or `:indent-style 4`
  sets it for the buffer by hand.
- `S-tab` in insert mode removes one level.

### Auto-pairs

```toml
[editor]
auto-pairs = true   # the default
```

- Typing `(`, `[`, `{`, a quote or a backtick in insert mode also inserts
  its closer, when what follows is the end of the text, blank, or a
  closing bracket. A quote straight after a word character stays single.
- Typing a closer that is already the next character moves over it;
  `backspace` between an empty pair removes both.
- Pasted text is never paired.

### What is drawn over the text

```toml
[editor]
cursorline = false    # the default; true draws the cursor's line in ui.cursorline
rulers = [80, 100]    # columns drawn in ui.virtual.ruler; none by default, at most 8
true-color = false    # the default; true sends 24-bit colour whatever the terminal says
cursor-shape-normal = "block"   # or "underline", "bar"
cursor-shape-insert = "bar"
cursor-shape-select = "block"
search-highlight = true   # the default: every match of the last search is drawn
whitespace = "none"       # or "all", or "trailing": blanks drawn as marks
indent-guides = false     # the default; true draws a line at each indent level
mouse = true              # the default; false leaves the mouse to the terminal
escape-delay = 25         # milliseconds a lone ESC waits for the rest of a sequence
file-picker-show-hidden = false   # the default; true lists hidden files too
soft-wrap = false         # the default; true continues long lines on the next row
picker-preview = true     # the default; false shows pickers without the file beside the list
format-on-save = false    # the default; true has the language server format before a save
language-server-timeout = 20   # seconds a language server is given to answer
shell = ["sh", "-c"]      # what runs a shell command line; ["cmd", "/C"] on Windows
jump-label-alphabet = "abcdefghijklmnopqrstuvwxyz"   # the letters `g w` labels words with
search-smart-case = true  # the default; false makes case always count in a search
search-wrap-around = true # the default; false stops `n` and `N` at the last match
inlay-hints = false       # the default; true draws the language server's inlay hints
auto-reload = true        # the default; false only reports a file changed on disk
insert-final-newline = false      # true has a save end the file with a line break
trim-trailing-whitespace = false  # true has a save take blanks off the ends of lines
editorconfig = true       # the default; false ignores .editorconfig files
```

- The bracket that pairs with the one under the cursor is drawn in
  `ui.cursor.match`, and every match of the last search on screen in
  `ui.search.match`.
- A control character is drawn as its control picture, any other character
  with no width of its own as a dotted circle, and bytes that are not
  UTF-8 as U+FFFD, in `ui.virtual.control`. Each takes one column.
- A line that runs off the view is marked `<` in the gutter or `>` at the
  right edge, in `ui.virtual.overflow`.
- While a command waits for a character (`r`, `f`, `"`), the cursor is an
  underline.
- Colour depth comes from `COLORTERM` and `TERM`: terminals known to draw
  24-bit colour get it by name, `linux`, `vt100` and `ansi` get 16
  colours, `dumb` none, and anything else 256. Where a background would be
  lost at 16 colours or none, reverse video is used instead.
- `:nohlsearch` (`:noh`), or `esc` in normal mode, hides the search matches
  until the next search command.
- `whitespace` draws a space as `·`, a tab as `→` and, with `"all"`, a line
  break as `⏎`, in `ui.virtual.whitespace`. Indent guides are drawn in
  `ui.virtual.indent-guide`, and continue through blank lines inside a
  block.
- The mouse: the wheel scrolls three lines, a click places the cursor, a
  drag selects, and a click on a name in the buffer line shows that
  buffer. A click in another window makes it the one edited; the wheel
  scrolls the window under the pointer. `:set mouse` takes effect at once.
- A document has a line ending, that of its file's first line break (a
  new one has the system's), and every line break a command writes is
  that one. The status line says `CRLF` when it is. `:line-ending lf` or
  `crlf` changes it, rewriting the line breaks there are as one undo step.
- Windows: `C-w v` and `C-w s` (`:vsplit`, `:hsplit`) split the window,
  beside or below; the new one shows the same buffer with a selection of
  its own. `C-w w` goes round them, `C-w h j k l` or the arrows go to the
  one on that side, `C-w q` closes one and `C-w o` all the others.
  `space w` is the same prefix. `:q` closes a window and quits only in
  the last; `:qa` always quits. Closing a buffer closes the other windows
  showing it. Windows share their row or column equally. `C-w H J K L`
  swap the window with the one on that side. `:vsplit path`, `:hsplit
  path`, `C-w f` and `C-w F` (the file under the cursor) open a file in a
  new window; in a picker `C-v` and `C-s` open the choice in one;
  `--vsplit` and `--hsplit` give each file named its own.
- With `soft-wrap`, a line too long for its window goes on in the rows
  below, broken after a space where one is near, each later row starting
  with the line's indentation and `↪`. `j` and `k` still move by line;
  `g j` and `g k` move by row. Scrolling counts rows, and nothing scrolls
  sideways. A line longer than 32 KB also starts a row at every 32 KB from
  its start (at the character that holds that byte), wherever that falls,
  so the row before each of those is cut short, perhaps inside a word: it
  is what lets a place far into a minified or generated line be shown
  without reading the line from its start. Shorter lines never break that
  way.
- The file picker shows files as they are found.
- `celix +N file` and `celix file:line:column` start there (the second
  only when no file has the whole name); `--` ends the options. An
  argument that cannot be opened does not stop the others: the first
  failure is the message of the first frame. Text piped in
  (`cmd | celix`, or `-` among the files) becomes an unsaved buffer, and
  keys are read from the terminal.
- After the first frame the terminal is asked whether it has synchronised
  output and the kitty keyboard protocol; each is used once it says so.
- `C-z` suspends celix where the system has job control (not on Windows).
- With no clipboard program, `+` and `*` are yanked through the terminal
  (OSC 52), which works over ssh; nothing can be pasted that way.
- `:messages` lists the last 64 messages. A message does not replace a
  more serious one still on the line.
- The status line shows the path relative to the current directory, or
  from `~`, and cuts it from the left when the row is short.

### Scrolling and line numbers

```toml
[editor]
scrolloff = 5             # the default: lines kept between the cursor and the top and bottom rows
line-number = "absolute"  # the default; or "relative", or "both"
```

- `scrolloff`: the view scrolls before the cursor reaches its top or
  bottom row, keeping this many lines of text beyond it. `0` scrolls only
  when the cursor would leave the screen. At the first and last lines of
  the text there is nothing more to show, and the cursor goes to the edge.
  A number larger than half the screen keeps the cursor's line in the
  middle. `g t` and `g b` go to the highest and lowest lines the cursor
  may be on without scrolling; `z j` and `z k` take the cursor along once
  it is that near an edge.
- `line-number`: `"absolute"` numbers each line from the top of the file;
  `"relative"` gives the cursor's line its own number and every other
  line its distance from it (in the focused window outside insert mode;
  elsewhere the numbers are absolute, in a column of the same width, so
  nothing moves); `"both"` shows two columns, the line's number and its
  distance, in every window and mode. With several selections the
  distance is from the primary one.

### Buffer line

```toml
[editor]
bufferline = "multiple"   # the default: shown while more than one buffer is open; or "always", or "never"
```

The top row lists the open buffers in the order they were opened, the one
being edited in a style of its own, each followed by `[+]` while it has
unsaved changes. The text starts a row lower while it is shown. A file is
named by its base name; files with the same base name get as much of their
directories as tells them apart (`src/a.c`, `tests/a.c`). When the names do
not all fit, the row scrolls so that the current one is whole, and a `<` or
`>` marks an edge where names are cut off. Its look is `ui.bufferline` (the
row) and `ui.bufferline.active` (the current name); whichever a theme does
not set is the status line's (`ui.statusline`, `ui.statusline.mode`).
It is not shown on a screen of three rows or fewer.

### Which-key hints

While a key sequence is half typed (`g`, `space`, `m`, `[`, `]`, `z`, and
any of your own), a box in the bottom right corner lists the keys that can
follow and what each does, in a few words: the description of the command
it runs, the steps of a binding of several, or the name of the group a key
leads to ("+Window" for `space w`; "+3 keys" for a prefix of your own).
Keys that run the same command share a line (`h, C-h, left`). Its title is
the keys typed so far and the name of their group. A list taller than the
screen goes on in further columns. It goes when the sequence ends or is
abandoned.

The command palette (`space space`, or `space ?`) lists the same descriptions with their
keys, to choose from by typing. It leaves out what a list is no use for:
commands a single key of the mode runs, and commands that belong to
another mode or keymap (typing, the command line, a picker, a menu).

```toml
[editor]
which-key = true          # the default; false never shows it
which-key-delay = 0       # milliseconds to wait first (up to 10000); the default is at once
```

With a delay, the box appears only if the sequence is left half typed that
long, so that a key sequence typed straight through never shows it.

The box is an interface part of its own (`src/editor/info_box.h`): lines
of a key and what it does, in a frame, against a corner. Plugins will be
able to show their own. Its look is `ui.popup.info` (the box) and
`ui.popup.info.key` (the keys), as in Helix themes.

**Known limits:**

- **Keys bound to a feature not written yet are left out**, so a prefix's
  list can look shorter than Helix's.
- **A prefix of your own says how many keys follow it** unless its table
  names it with `"+name"` (or `:bind ... +name -> Name`).
- **A list too long for the screen even in columns** shows as many as fit
  and how many more there are.
- **Commands waiting for a character** (`f`, `t`, `r`, `m a`) show no
  box: any character will do there.

### Pickers

A picker is a list to choose from by typing a few letters. It is the first
of the ready-made interface parts that features, and later plugins, are
built from: the opener supplies lines of text and says what choosing one
does; the typing, matching, scrolling, drawing and keys come with it.

- Matching is fuzzy: the letters typed must appear in order, not together.
  Better matches come first: letters side by side, at the start of a word
  or a path component, with little before and after. Words separated by
  spaces must all match, in any order. Case is smart, as in search.
- The picker's keys are a keymap of their own, `[keys.picker]` in the
  configuration: arrows, `C-n`/`C-p` and `tab`/`S-tab` to move, `enter` to
  choose, `esc` to leave. Anything else typed goes into the query.
- `space b b` picks a buffer: the one shown before this one first.
- `space f f` picks a file of the project; `space f d` one below the current
  directory. Files open in a buffer come first. Hidden files are left out
  unless `file-picker-show-hidden` is set or `A-h` is pressed in the
  picker (`.git` never shows), and so is whatever `.gitignore` and
  `.ignore` files say, by git's rules for them: those below, and inside a
  repository those above up to its top, `.git/info/exclude` and the
  user's `git/ignore`. Links to directories are not followed. A path too
  long for the list is cut at its start.
- In a picker `C-l` clears what was typed; in the buffer picker `C-x`
  closes the buffer selected, unless it has unsaved changes.
- **The project** is the nearest directory, going up from the current
  one, that holds `.git`, `.hg`, `.jj`, `.svn` or a `.celix` directory
  put there to say so; with none of those, the current directory.
- **The files are listed on another thread.** The picker opens at once,
  says "(listing)", and fills when the walk is done; what is typed
  meanwhile is applied when it does. Leaving the picker ends the walk.
- **Keeping typing fast, without a delay.** There is no debounce timer: a
  timer would hold back every key press by its length, including the usual
  case where matching takes far less than a millisecond. Instead:
  - The list is matched against the query when it is next needed (drawn,
    moved in, chosen from), not when a key arrives. Keys that arrive
    together, from fast typing or a paste, cost one pass, and `enter`
    straight after typing still chooses the best match for all of it.
  - When the query has only had more typed on its end, only the items that
    matched before are looked at again.
  - A pass over fewer than 10,000 items is matched at once. A longer one
    is matched on a worker thread, with keys read meanwhile; the list on
    screen is the last complete one, and dots after the count
    ("120/200000...") say that it is not yet the one for what has been
    typed. Typing more cancels the work under way and starts on the new
    query. `enter` and the movement keys do not wait: they finish the
    matching on the spot, so that they act on the right list.
- **Columns:** the buffer, diagnostics and symbol pickers show their
  items in named columns under a heading row. A plain word may match any
  column that takes words; `%name` sends the words after it to the column
  whose name starts with `name` (`%sev err %mes unused`).
- **Marks:** `C-space` marks the selected item and `A-a` marks or unmarks
  every match; `enter` then opens every marked item. Only pickers whose
  items are places can mark.
- **Known limits:**
  - The file list has no fixed limit: it stops when its 1 GB of
    reserved memory is full (the picker then says there are more). Before
    the editor has its event loop, and in tests, the walk is on the main
    thread and stops at 50,000. Git's `core.excludesFile` is honoured
    when its path is absolute.
  - Items may arrive while the picker is open (global search does this);
    only the new ones are looked at, and the item selected stays
    selected.
  - Pressing `enter` or a movement key while a worker is matching holds
    things up for one pass on the main thread (about 25 ms for one letter
    that all of 200,000 files have), and so does reopening the last
    picker with its query.
  - A list of more than 20,000 matches is not sorted through: its best
    2,000 come first, in order, and the rest follow in no particular
    order. Typing another letter gives a shorter list that is.
  - A file chosen from a project whose top is not the current directory
    is opened by its full path, and that is the name it is shown by.
  - Git's other ignore sources (the global ignore file,
    `.git/info/exclude`) are not read.
  - Items longer than 512 bytes match but all rank last, and a word of the
    query longer than 64 bytes matches nothing. A query has at most eight
    words; more are ignored.
  - The preview beside the list (a picker at least 72 columns wide; the
    `picker-preview` setting, `C-t` to toggle) shows files of up to 1 MB;
    a larger one, a binary file or a directory gets a note.

### Syntax

A document in a language the editor knows has a syntax tree, made by
tree-sitter, and is coloured from it.

- **The tree reads the rope directly.** No copy of the text is made for
  parsing, however large the file.
- **Edits are incremental.** Every change to a document, undo and redo
  included, is described to the tree as it is made; parsing again then
  only looks at what the change touched. The work is done once per frame,
  however many changes went by. Tests check that a tree kept up to date
  this way colours the text exactly as one parsed from nothing.
- **Colour is not part of startup.** The first frame is drawn as plain
  text, but laid out as the coloured one will be: when a file is named,
  the list of languages is read before it (about 0.3 ms), so the file's
  tab width and unit of indentation are its language's from the start,
  and nothing moves when colour comes. Loading the grammar (about 28 ms
  for C) and parsing happen straight after, and the second frame has
  colour. `tests/sessions/first_frame.session` fails if a cell's
  character changes between the two. For this
  repository's largest source file that is about 13 ms later.
- **Large files are parsed on another thread**, on a snapshot of the
  text. Edits made meanwhile are remembered and the tree is told of them
  when it arrives, so nothing is parsed twice and nothing is lost.
- **Only the screen is asked about.** Each frame runs the highlight query
  over the lines on screen, not the document.
- **Scopes.** A query labels text with dotted names ("function.builtin").
  The theme styles whichever of them it names; a finer name falls back
  to the longest leading part the theme has (see "Themes"), worked out
  when a query or a theme is loaded.
  Where labels overlap, the innermost wins, and for the same piece of text
  the pattern written last in the query; a pattern that sets itself a
  priority (`(#set! priority 105)`, where the rest have 100) wins or
  gives way whatever its place.
- **Query conditions** understood: `#eq?`, `#any-of?`, `#contains?`,
  `#match?`, `#lua-match?`, `#has-parent?`, `#has-ancestor?` and their
  `not-` forms. A pattern with any other draws nothing, and `--health`
  names it.
- **Failure leaves plain text.** A missing grammar is not an error. A
  grammar or query that will not load is reported once, in the message
  line and by `--health`, with the file and line.
- **Selecting by the tree.** A syntax tree's nodes are stretches of text
  one inside another: a name inside a call inside a statement inside a
  function. These keys move the selection from one to another:

  | Key | |
  |---|---|
  | `A-o`, `A-up` | out: the node around the selection |
  | `A-i`, `A-down` | in: back to what `A-o` grew from, else the first node inside it |
  | `A-n`, `A-right` | the node after it |
  | `A-p`, `A-left` | the node before it |
  | `A-a` | it and every node beside it, as separate selections |
  | `A-I` | every node directly inside it, as separate selections |
  | `A-e`, `A-b` | the cursor to the end, or the start, of the node around it |

  Every selection takes the step, a count takes several, and a selection
  that faces backward stays that way. Stepping across goes by named
  nodes, so punctuation and keywords are passed over; where a node has
  nothing beside it, the node above is asked. In a file with no tree the
  keys say so.

- **The `m` keys** select by what the text is, and put pairs round it.

  | Keys | |
  |---|---|
  | `m i` then `w`, `W`, `p` | select the word, the big word (anything between blanks), the paragraph |
  | `m i` then a bracket or quote | select what is between that pair: `(` `[` `{` `<` `"` `'` `` ` ``, by either half |
  | `m i m` | the same, for whichever of `( [ {` is nearest |
  | `m a` then any of those | around: the word and its blank, the paragraph and the empty lines after, the pair with its brackets |
  | `m s` then a character | put that pair round each selection; a character that is no bracket goes on both sides |
  | `m d` then a bracket, quote or `m` | take that pair off from around each selection |
  | `m r` then the pair, then the new one | change one pair for another |
  | `m m` | go to the matching bracket |

  These need no syntax tree and work in any file. `m a` on a selection
  that is already a whole pair steps out to the next pair. `m s` leaves
  the pair it added selected, so `m d` straight after takes it off again.

- **Text objects from the tree** are what a language's `textobjects.scm`
  says a function, a type, a parameter or a comment is.

  | Keys | |
  |---|---|
  | `m a` then `f` `t` `a` `c` `T` | select around the function, type, parameter, comment or test the selection is in |
  | `m i` then the same | select inside it: a function's body, a type's braces, a parameter without its comma, one comment of a run |
  | `] f` `] t` `] a` `] c` `] T` | select the next one |
  | `[ f` `[ t` `[ a` `[ c` `[ T` | select the one before |

  The smallest one around the selection is taken; every selection gets
  its own; `]` and `[` take a count, are jumps (`C-o` goes back), and in
  select mode reach to the object and keep what is selected.
  The query for C is written for this project
  (`runtime/queries/c/textobjects.scm`); the queries written here are
  kept there, apart from vendored ones.

**Known limits:**

- **A large file is plain until it has been parsed.** A first parse of
  256 KB or more runs in the background (see Background work), at about
  10 MB a second; the file can be read and edited meanwhile, and colour
  arrives when the parse does. The status line says "parsing..."
  meanwhile.
- **Small files and edits are parsed on the main thread**, within 50 ms
  a frame. A re-parse that overruns that is carried on in the background
  from the tree there is; until it returns the document is plain.
- **A background parse holds a snapshot of the text**, so a very large
  file is in memory once more while it is edited during its parse; and
  the tree itself is several times the size of the text.
- **Text objects for nine languages**, and of the kinds above only. C
  has no tests, so `T` finds nothing in it. A language with no
  `textobjects.scm` says so.
- **Inside a function or a type includes its braces.**
- **Around the last parameter takes no comma**: the one before it is
  left behind when it is deleted.
- **Brackets and quotes are found from the syntax tree** when it is up
  to date (`m m`, the pair objects, `m s`, `m r`, `m d`, and the bracket
  highlight): a bracket in a string or a comment is never the partner of
  one outside it, and inside a string or a comment its own are paired.
  Without a tree, at an error node, or right after an edit inside a macro,
  they are counted as characters, and quotes then pair up along one line
  only.
- **`] f` selects the function**, with the cursor at the end reached
  first. Whether Helix selects it or only moves to it has not been
  checked.
- **Conditions in a text-object query** (`#eq?` and the like) are not
  looked at.
- **The tree keys wait for a parse** if the document has changed since
  the last frame, on the main thread, for up to the frame's 50 ms; in a
  file still being parsed in the background they say so and do nothing.
- **Locals** (`locals.scm`, nvim-treesitter's): a name is looked up in
  the scopes around it. A parameter's uses are coloured as the parameter;
  with no language server able to answer, `g d` goes to the definition
  and `space c h` selects every place naming the symbol. Only part of the
  tree around the place asked about is read (1 MB for the commands, 16 KB
  for colour); a name whose scope does not fit in it is left unknown, not
  guessed. A C function called from another function is not found (the
  query makes the function a scope that holds its own name).
- **Lines of over 256 KB** are coloured for their first 256 KB.
- **Documents of 2 GB or more** have no tree: tree-sitter counts in 32
  bits.
- **File type is decided** from `languages.toml`: a file name, an
  extension, or the interpreter of a `#!` line, in that order. A language
  may also give `language-id` (what its server is told it is called) and
  `indent = { tab-width, unit }`, used when the file's own indentation
  cannot be told.
- A query the grammar will not take whole loses the patterns at fault and
  keeps the rest; `--health` names what was left out, and any condition
  (`#name?`) celix does not know, whose patterns then draw nothing.
  The pattern of `#lua-match?` is a Lua pattern and is read as one, but
  for `%b` and `%f`, which make their patterns draw nothing too.
  `.h` is taken to be C.
- **macOS is compile-checked only**, as elsewhere: loading a grammar there
  has not been run.

### Background work

Anything slow happens off the main thread, and its result comes back to
the main thread through the event loop. There are two kinds, both in
`platform/` and both built on libuv:

- **Jobs** (`platform/job.h`): a function run on a worker thread, and a
  second function called on the main thread when it is done. A job is
  given what it needs as plain data (a rope snapshot, an arena of its
  own) and touches nothing the main thread may touch meanwhile. It can
  be cancelled; the worker is expected to look now and then and stop.
  The worker threads are libuv's pool of four, started by the first job.
- **Child processes** (`platform/process.h`): a program started with an
  argument list, never through a shell, whose output is delivered in
  pieces as it is printed and whose exit is reported after all of it.

Rules that keep this safe (see also AGENTS.md, Threads):

- The editor's state is read and written by the main thread only. The
  one thing shared with workers is the flag that says a job is cancelled.
- Whoever starts background work must be able to lose interest in it: a
  document can close while it is being parsed, a picker while it is
  being filled. The work is told to stop and its result is thrown away.
- Killing a child process ends the programs it started as well.
- Shutting down kills child processes, cancels jobs, and waits for the
  jobs to stop before freeing what they use.
- The editor has no event loop before its first frame, nor when run for
  `--health`; features that need one say so rather than block.

What uses it today: parsing large files (Syntax, above), reading files
of 8 MB and over (the status line says `loading N%`; such a file takes no
edits or saves until it has all arrived), listing files for the file
picker, matching long picker lists, and global search (below).

**Known limits:**

- **A program cannot be given input.** Its standard input is closed.
  Language servers will need that; it is to be done with them, where it
  can be tested against one.
- **Finding a program on Windows** looks for `name.exe` on `PATH`; it
  does not go through `PATHEXT`, so a tool installed as a `.cmd` or
  `.bat` shim is not found. Many language servers are installed that
  way; this too belongs with them, because starting such a shim safely
  means quoting for `cmd.exe`, which is easy to get wrong.
- **A program that cuts itself loose is not ended with its parent.**
  Killing a program ends everything it started (a job object on
  Windows, a process group elsewhere), but a daemon that leaves its
  group on purpose is beyond reach. On Windows a program the child
  starts in its very first instant can also escape.
- **No watchdog**: a main loop that stalls is not detected.

### Global search

`space /` asks for a pattern and looks for it in every file of the
project, showing the lines that match in a picker; `space s d` looks below
the current directory only.

- The line may begin with `-F`, for a pattern taken literally, and with
  `-g GLOB` (up to four) to keep to files matching it; `--` ends these.
- Buffers with unsaved changes are searched as they are on disk, and the
  picker says how many there are.

- The looking is done by **ripgrep**, run as a child process. Without
  it the key says that ripgrep is needed and does nothing else.
- Results are shown as they are found, and can be narrowed by typing
  like any picker's items. Choosing one opens the file with the cursor
  on the match. It is a jump, so `C-o` goes back; and the pattern
  becomes the one `n` and `N` go by.
- Leaving the picker ends the search. So does starting another.
- Hidden files, ignored files and binary files are left out, by
  ripgrep's own rules. Letter case is smart, as everywhere.

**Known limits:**

- **Two regular-expression engines.** ripgrep reads the pattern with
  its own engine, and turns to PCRE2, which is what the editor uses,
  only for a pattern its own cannot read (look-around,
  back-references). Ordinary patterns mean the same in both. A ripgrep
  built without PCRE2 refuses those patterns, in its own words.
- **It stops at 50,000 matching lines**, saying there are more.
- **One item per matching line**, with the cursor put on the line's
  first match. Lines are shown without their indentation and cut at 300
  bytes.
- **It starts from the current directory**, as Helix's does, not from
  the top of the project; and there is no way to give it a directory or
  a file type.
- **Unsaved changes are not searched**: ripgrep reads the files on disk.
- **A path of 4 KB or more is passed over.**

### Language servers

A language server is a separate program that knows a language and a
project: where things are defined, and what is wrong with the code.
celix starts one for a file's language when the file is shown, if
`languages.toml` names one and it is installed:

```toml
[c]
language-server = ["clangd"]                              # the program, then its arguments
[typescript]
language-server = ["typescript-language-server", "--stdio"]
```

Every language in the shipped list names the server most used for it.
`celix --health` says which are installed (on PATH, or at the path
given) and which are not; [docs/INSTALL.md](docs/INSTALL.md) says how
to get them.

- **What it gives today**: diagnostics, and going to the places a server
  knows of (definition, declaration, type, implementations, uses).
  - What the server says is wrong is marked in the gutter (`●`, in the
    colour of the worst on that line), underlined in the text, counted in
    the status line (`E2 W1`), and, when the cursor is on one and nothing
    else is being said, written in the message line.
  - `] d` / `[ d` select the next / previous one, going round the ends;
    `[ D` / `] D` the first / last; `space d d` lists them all in a picker.
  - `g d` goes to where the thing under the cursor is defined: straight
    there if the server names one place, through a picker if several.
    `C-o` comes back. `g D` goes to its declaration, `g y` to the
    definition of its type, `g i` to what implements it, and `g r` to
    where it is used, each in the same way. The picker shows each place
    as `path:line:column`, with the line's text for files that are open.
  - An answer is acted on only if nothing has happened since the
    question: one that comes after the text changed, another buffer was
    shown, typing began, or another such question was asked is dropped.
  - `:lsp-restart` starts the file's server again (or tries again to
    start one that could not be); `:lsp-stop` stops it.
  - `K` asks what is under the cursor and shows the answer in a
    popup at the cursor (`C-d`/`C-u` scroll it, any other key puts it
    away; `[keys.popup]` rebinds). `:format` asks the server to format
    the document and applies its edits as one undo step.
  - `space s s` lists the symbols of the file in a picker, and `space s S`
    those of the project, asked again as you type; `space c r` renames the
    thing under the cursor everywhere, in files that are not open too
    (they are opened, changed and left for you to save). A server's edits
    are made all or none: one that would create, rename or delete a file
    is refused, as is one for a text older than the one on screen.
  - `space c a` asks what the server offers to do with the selection (a
    fix for a diagnostic there, a refactoring) and lists it in a menu at
    the cursor; `enter` does the one selected, any key not the menu's
    puts it away. Actions the server marks as disabled are left out.
  - `space c h` selects every place in the file where the thing under the
    cursor is named. `space d D` lists what is wrong in every open file,
    as `space d d` does for this one. `=` has the server format each
    selection (at most eight at once), all or none.
  - In insert mode, completions are offered in a menu at the cursor as
    you type (from the second character of a word, or one of the server's
    trigger characters) and on `C-x`; `tab`/`C-n` and `S-tab`/`C-p` move,
    `enter` accepts, `C-c` closes (`[keys.menu]` rebinds), and what the
    server says of the selected item is shown beside the menu. Accepting
    is part of the typing's undo step, and is done at every cursor.
    A snippet is put in with its first tab stop selected: typing
    replaces a placeholder, `tab` and `S-tab` go to the next and the
    previous stop (`[keys.snippet]` rebinds), and the last stop, `esc`
    or moving out of the snippet ends it.
  - The signature of the call being typed is shown above the cursor, the
    parameter being written marked (`ui.popup.active`), after the
    server's trigger characters and on `A-s`. It stays up beside the
    completion menu and what is said of the item selected there.
  - With `format-on-save = true` (under `[editor]`, or for one language
    in `languages.toml`) a save asks the server to format first, waits at
    most a second, and otherwise saves as it is and says so.
  - A server is given 20 seconds to answer: `language-server-timeout`
    under `[editor]`, or `timeout` for one language, changes that.
  - What a server says it is doing is in the status line ("clangd:
    indexing 42%"); `:lsp-log` shows the last 64 KB it logged or wrote
    to its error stream.
  - A `[<language>.config]` table in `languages.toml` is given to the
    server as its initialisation options and when it asks for settings.
- **When**: a server starts the first time a file of its language is
  shown, once the first frame is up, never at startup; one per language
  and workspace (the nearest directory up with `.git`, `.hg`, `.jj`,
  `.svn` or `.celix`). While it starts the status line says so; if it
  cannot start, the message line says why, with the last line it wrote
  to its error stream, and it is not tried again until `:lsp-restart`.
  One that dies after it was ready is started again after half a
  second, then two, then eight; after three crashes in a row it is left
  until `:lsp-restart`. A server none of whose files is open any more is
  stopped. On quitting, servers are asked to shut down and given half a
  second.
- **Keeping it in step**: each change is sent before the next frame is
  drawn, as a list of the places changed (or the whole text, if the
  server asks for that or a single step changed more than 256 places).
  Between its reports, what it said moves with the text it was about.
  Places are counted in bytes where the server can (LSP 3.17's UTF-8
  encoding), and in UTF-16 units, as the protocol requires by default,
  where it cannot.
- **Saving** tells it the file was saved; saving under another name
  closes the old name in it and opens the new.
- **The protocol** (JSON-RPC over the server's standard input and
  output) is in `src/lsp/`, read and written with yyjson, and seen
  nowhere else; `src/editor/language_servers.c` is what the editor does
  with it. Everything happens on the main thread, in the event loop's
  callbacks.

**Inlay hints.** With `inlay-hints = true` (`:toggle inlay-hints`), what
the server says of the text is drawn among it in `ui.virtual.inlay-hint`
(`.type` and `.parameter` laid over it): the name of the parameter an
argument is for, the type a variable was given. They are asked for the
lines on screen and a screenful either side, a tenth of a second after
the text and the view come to rest, and again after an edit or a scroll
past them. An edit drops the hints of the lines it touches at once and
carries the others along. They are virtual text (`core/virtual_text`): the
cursor never rests in one, a click on one lands on the character after
it, soft wrap counts its width, and selections draw around it.

**Known limits:**

- **Inlay hints are plain text.** Their tooltips and the edits a server
  attaches to them are not used; a label over 48 columns is cut; a
  document holds at most 4096. They are asked for the focused window
  only, so a second window on another file shows none until it is focused.
- **Semantic tokens** from the first server that offers them are drawn
  over the tree's colours, asked for 100 ms after the last change for the
  documents on screen; an edit drops the tokens it touches until the next
  answer. An answer of 4096 tokens or more is decoded on a worker
  against a snapshot of the text, and dropped if the text has moved on.
  `space c C` lists incoming and outgoing calls.
- **Code lenses** (`code-lens`, on by default) are drawn after the end
  of their line in the inlay-hint style, asked for 250 ms after a change
  for the documents on screen and resolved for the lines in view.
  `space c L l` runs the one on the cursor's line; `space c L p` picks
  among the document's.
- In a snippet, a tab stop
  written twice starts empty at its second place, and a variable
  (`$TM_FILENAME`) is put in as its name or its default, not its value.
- **Several servers per language**: `language-servers = [["a"], ["b"]]`
  names up to four. Every one is told of the text; a question goes to the
  first that can answer it, and answers are not merged; diagnostics from
  all of them are shown together. Languages that name the same command
  share one server in a project, as C and C++ share `clangd`.
- **The language id sent is the language's name in `languages.toml`**
  unless the language gives a `language-id`. Most servers expect exactly
  the name (`c`, `cpp`, `rust`, `python`, `typescript`, ...); some want
  another (`shellscript` for bash, `typescriptreact` for `.tsx`).
- **A server has 20 seconds to answer anything**, the greeting and the
  request to shut down included; a question given up on is cancelled in
  the server. The limit is not a setting yet.
- **Diagnostics cover both open buffers and the workspace** (`space d`
  for the current file, `space D` for every open and closed file reported
  by servers), including severity, code, source, related places
  (`space d r`), unnecessary/deprecated tags, inline text
  (`inline-diagnostics`), and coloured curly/dotted underlines. A report
  that arrives after edits the server has not yet seen is carried through
  the edits since.
- **Not shown at all**: the server's log messages and progress reports
  (indexing), and its requests to show documents or apply edits, which
  are refused. Requests to register capabilities are agreed to and
  otherwise ignored.
- **Quitting ends servers at once** rather than asking them to shut
  down, so that quitting is never held up by one. Every process a server
  started goes with it.
- **At most 16 servers** at once, and 64 questions waiting on each.
- **On Windows, a server installed as a `.cmd` or `.bat` file** (as npm
  installs them) is run through the command interpreter, and an
  argument holding any of `" % & | < > ^` or a line break is refused
  rather than risk being read as a command. The usual arguments
  (`--stdio`) are not affected.
- **The gutter mark `●`** is drawn one column wide; a terminal set to
  draw East Asian "ambiguous" characters two wide will misplace it.
- **Tried with**: `clangd` 17 on Windows (diagnostics, a change,
  definition, shutdown), and a scripted stand-in server in the tests on
  Windows and Linux. No other real server has been tried yet.

### Buffers

- Any number of files can be open. Each buffer has its own text, undo
  history, selections and scroll position. One is shown at a time (windows
  come later), and the status line says which: `2/5`.
- A file is opened once. Asking for it again, by any spelling of its path,
  shows the buffer it is already in: the file system is asked whether two
  names are one file, rather than comparing the names.
- Opening a file from an untouched scratch buffer replaces it, so starting
  celix and typing `:o file` leaves one buffer, not two.
- Closing the last buffer leaves a new scratch buffer: there is always
  something to edit.
- `:q` asks while any buffer has unsaved changes, naming them: save all
  and quit, or quit without saving. `:q!` does not ask. `:wa`
  saves every changed buffer that has a file, and fails (having saved the
  rest) if one has none.
- `:w` refuses a file another program has changed since it was read, one
  that is not the buffer's own, and one the user may not write (the
  read-only attribute on Windows, the permission bits elsewhere); `:w!`
  writes it anyway. `:update` (`:u`) is `:w` when the buffer has unsaved
  changes and nothing otherwise.
- Saving writes a new file beside the old one and swaps it in. If that is
  refused (the directory takes no new files, or on Windows another program
  holds the file) but the file itself may be written, it is written in
  place, and the message says so. A failure of the write itself never
  leads to that.
- `:reload` (`:rl`) reads the file again in place of the buffer's text, as
  one undo step, keeping the cursor at its line and column where the new
  text has them. It refuses a buffer with unsaved changes; `:reload!`
  discards them (undo brings them back).
- **Marks** (`space m`): a mark is one character naming the primary
  selection's place in a buffer; it follows edits as the jump list does,
  belongs to the editor, not a window, and goes when its buffer closes.
- **Recent files** (`space f r`): the last 50 files opened, kept across
  sessions in the data directory. The list is read when the picker is
  first opened and written when the editor ends, so a crash loses that
  session's additions.
- **Auto-save** is off by default: `auto-save-focus-lost` writes every
  changed buffer that has a file when the terminal loses focus, and
  `auto-save-delay` writes a buffer left alone that many milliseconds.
  It refuses what `:w` refuses, and says so once per buffer.
- **The file explorer** (`space e`) is a tree of the current directory
  in a panel at the left, outside the windows. Nothing is read before it
  is first shown, and each directory once, when opened. New, rename and
  delete ask first; rename never writes over a file and open buffers
  follow it. Deleting a directory that is not empty says how many
  entries go with it (counted up to 10,000), never follows a link out of
  the tree, and is refused for a directory that holds the working
  directory or the explorer's root; the delete itself runs on the main
  thread. Open directories are watched while the panel is shown (at most
  32) and read again 100 ms after a change, and whenever the terminal
  gets the focus back. A listing larger than 512 KB is made on a worker,
  and one larger than 8 MB is not shown. A click selects, a second click
  on the same row opens, the wheel scrolls.
- **Persistent undo** (`undo-file`, on by default): a file's revisions
  are appended to a log in the state directory (`undo/`, named by a hash
  of the path) once a second, at save and at close, never on the path of
  a key. Opening the file brings its history back if the file is as the
  log last saw it (size, time and a hash of the text); otherwise the log
  is renamed aside and a message says so. Past the history's memory
  limit, old revisions leave memory and are read back from the log when
  undo reaches them. A log holds at most 64 MB of revisions; at exit,
  logs older than 30 days and all but the newest 256 go. Text that was
  deleted stays in the log. The log is flushed to the drive by a job,
  its first write included, and a lock file keeps a second session on
  the same file from writing it. A session that ended without closing
  its log is noticed at the next open, which asks whether to replay its
  edits: they are replayed to the revision that session stood at
  (`:revision N`), which the log records since its version 2. A
  version-1 log is read as before and rewritten as version 2 when it
  first needs that record; a celix from before version 2 puts a
  version-2 log aside unread. The format is in `core/history_log.h`.
- **Search in a large file** (over 1 MB) runs on a worker while the
  pattern is typed, on a snapshot of the text; a key returns at once and
  the match shows when the answer lands. Enter does not wait: it uses
  the answer if it has landed and searches in the foreground otherwise.
- Several files on the command line are all opened; the first is shown.
- A file changed by another program is noticed as it happens: the
  directories of the open files are watched (after the first frame, at
  most 64 of them), and a burst of writes is one look at the disk. It is
  also looked for when the terminal gets the focus back, when a buffer is
  shown, and when a shell command ends (and every two seconds, for files
  no watch covers, in a terminal that does not report focus). A buffer
  with no unsaved changes is reloaded in place, as one undo step; set
  `auto-reload = false` to be told instead. A buffer with unsaved changes
  is never touched: the message says so once, and `[!]` marks it in the
  status line and the buffer line until it is saved or reloaded. A file
  that has gone is marked `[gone]`, and `:w` writes it again.
- A UTF-8 byte order mark is taken off the text on loading and written
  back on saving; the status line says `BOM`, and `:bom on` or `:bom off`
  changes it.
- A file that is not UTF-8 is converted: UTF-16 (by its byte order mark,
  or by its zero bytes without one) and, for anything else that is not
  valid UTF-8, Windows-1252. The text is edited as UTF-8 and written back
  in the file's encoding; the status line names it, and `:encoding` shows
  or sets it. A save that the encoding cannot hold fails, naming the
  line, and changes nothing.
- Saving a file reached through a symbolic link writes the file the link
  leads to; the link stays.
- `insert-final-newline` and `trim-trailing-whitespace` tidy the text just
  before a save, as an undo step of its own. Both can be set per language
  in `languages.toml`, and a `.editorconfig` overrides either.
- `.editorconfig` files above a file are read when it is opened, nearest
  first up to one with `root = true`: `indent_style`, `indent_size`,
  `tab_width`, `charset` (`utf-8`, `utf-8-bom`), `insert_final_newline`,
  `trim_trailing_whitespace`, and `end_of_line` for a file that has no
  line break yet. `:indent-style` still overrides them for a buffer. A
  line that is not understood is reported and the rest is used.

### Version control

- The branch of the work tree the current directory is in is shown in the
  status line (the first seven characters of the commit when the head is
  detached). It is read from the `.git` directory, without running git,
  after the first frame, and again when the terminal gets the focus back,
  after a save, after `:cd` and when a shell command ends.
- `space g g` lists the changed files of the work tree (`M A D R ? U` and
  the path), read from `git status` in the background; `enter` opens one.
- A column left of the line numbers marks the lines that differ from the
  file at `HEAD`: added (`diff.plus`), changed (`diff.delta`), and the
  line after a removed stretch (`diff.minus`). The file at `HEAD` is
  fetched with `git show` after the first frame, and again after a save
  or a reload; the diff (`core/diff`, Myers over lines, CRLF and LF lines
  equal) runs on a worker thread a tenth of a second after the last
  change. `diff-gutter = false` under `[editor]` takes the column away.
  A file inside a work tree has the column from its first frame (found
  by looking for `.git` upward, without running git), empty if git does
  not know the file, so that text never moves when the base arrives; a
  file outside one, and a scratch buffer, have none.
- `] g` and `[ g` select the next and previous changed stretch (with a
  count, the count-th), `[ G` and `] G` the first and last.
- `space g r` puts every changed stretch a selection touches back to what
  `HEAD` has, as one edit that `u` undoes: added lines go, removed lines
  come back, changed lines are replaced, in the document's line ending.
- `space g b` says in the message line who changed the cursor's line last:
  the commit, its author, the day and the first line of its message, from
  `git blame` of `HEAD` in the background. The line is found at `HEAD`
  through the diff, so an edited buffer is blamed rightly; a line not
  there yet says "Not committed yet".
- A move of `HEAD` made outside the editor (a commit, a checkout, a
  reset) is noticed wherever the branch is read again: what `HEAD` is at
  is read from the git directory's files, and only if it has moved is the
  file at `HEAD` fetched again.

**Known limits:**

- **A file over 16 MB has no marks.**
- **A removal at the very end of the file** is blamed as git has it:
  `space g b` on the empty last line shows git's own complaint.
- **`] g` and its kin go by the marks on screen**, which are a tenth of a
  second behind the text.

### Configuration and plugins

Configuration follows Helix's model rather than Neovim's: it is data, not a
program.

- One TOML file, `config.toml`, holds editor settings, keymaps and the
  theme (`src/editor/config.h` shows the format). Languages and their
  servers are in `languages.toml`. `docs/CONFIGURATION.md` is the guide.
- It is looked for at `%APPDATA%\celix\config.toml` on Windows and
  `~/.config/celix/config.toml` elsewhere, or wherever `--config` says.
- `:config-reload` applies an edited file without restarting, and
  `celix --health` lists everything wrong with it, by line.
- `config.toml` is celix's own and never mentions a plugin: it has no
  `[plugins]` section and its keys name built-in commands only, so
  everything in it can be checked as it is read, with no interpreter.
- The interpreter and the loading of plugins are built (`src/plugin/`);
  the API so far is three names (`cx.command`, `cx.notify`,
  `cx.version`), and `agents/PLUGINS.md` holds the design of the rest
  and its tasks. Every call into a plugin runs under `lua_pcall` with a
  time allowance (`plugin-soft-limit`, `plugin-hard-limit`): one that
  fails at load or keeps running past the hard limit is named, logged
  (`:plugin-log`) and switched off, and `--health` lists what was found.
  Plugins and everything about them are Lua, in a `plugins/`
  directory beside `config.toml`: every `.lua` file in it is read in name
  order and returns one entry or a list, an entry naming a plugin, its
  options, its keys and when it loads (on a command, a key, a file type or
  an event). Nothing is fetched unasked.
- A user with no `plugins/` directory never starts a Lua interpreter. With
  one, the files are run after the first frame, and a plugin's own code is
  loaded at its first use.
- Plugins run on the main thread, as in Neovim: every API call can touch
  editor state directly, with no locking. Asynchronous work (processes,
  timers, language-server requests) is written as Lua coroutines that yield
  to the event loop. Heavy computation belongs in a child process or a
  built-in background job, not in Lua.
- Every piece of asynchronous or plugin work runs under a context, in the
  manner of Go's `context`: a label saying who and what it is, a start time,
  an optional deadline, a cancel flag, and a parent. Cancelling a context
  cancels its children and releases what they own (processes, timers,
  pending requests, their arena). One type serves plugin calls, background
  jobs and language-server requests.
- Frozen plugins are detected and explained, in three layers:
  - an instruction-count hook checks the current context while Lua code
    runs; past its time allowance, or on Ctrl-C, it captures a Lua stack
    trace and unwinds the call;
  - a watchdog thread notices when the main loop stops turning and logs the
    current context (plugin, entry point, API call in progress, elapsed
    time), which covers the case where Lua is stuck inside a C function and
    the hook cannot fire;
    The allowance counts only time spent running without yielding. A plugin
    waiting on a slow disk or a web request has yielded and is not counted,
    however long it waits. The default allowances are provisional and will
    be tuned on slow hardware before they are relied on.
  - a task list shows every suspended coroutine, what it is waiting for, how
    long it has waited and where, which covers work that never finishes
    without freezing anything.
- There is no workspace trust prompt.
- Plugins are Lua scripts. What they put on the text (signs, styled ranges,
  text at a line's end, overlays) is retained: marks that the editor keeps
  in place through edits and draws itself. A window of a plugin's own (a
  floating one, or a panel docked to a side or the bottom) is drawn in
  immediate mode: the plugin's function is called when the window is to be
  drawn and names its rows and widgets in cells. Either way the C side owns
  the screen; a plugin never writes to the terminal.
- A plugin may replace a built-in command or a built-in key, which
  `--health` then names. The API has a version number from its first
  release.
- A bad config never prevents the editor from opening. Errors are reported
  with file, line and key, and the affected settings fall back to defaults.

### Themes

There are three built-in themes:

- **`one-dark`**, the default: the dark colours of "One", from
  [vim-one](https://github.com/rakr/vim-one), which follow Atom's One
  Dark. Fixed colours and a background of its own, so it looks the same
  in any terminal that can show them. On a terminal with 256 colours or
  16, the nearest are used.
- **`terminal`**: only the terminal's own sixteen colours and a few
  attributes. It follows the terminal's palette, light or dark, and
  leaves the background alone. How well it reads depends on that palette.
- **`paper`**: a light theme of this project's own colours, dark text
  on warm white.

`theme = "name"` at the top of `config.toml` chooses one, and `:theme
name` does for the session (with completion; `:theme` alone says which
is in use). A name that is not built in is a file, `<name>.toml`, looked
for in `themes/` of the configuration directory and then of each runtime
directory. Only the file chosen and those it builds on are read, none at
start-up but the one in use. `runtime/themes/sepia.toml` and
`sepia-quiet.toml` are small examples.

```toml
# ~/.config/celix/themes/mine.toml
inherits = "paper"            # a built-in theme or another file; without it, one-dark
keyword = "plum"
"keyword.conditional" = { fg = "plum", modifiers = ["bold"] }
"diagnostic.error" = { underline = { style = "curl", color = "red" } }

[palette]
plum = "#9a3577"
```

A theme file may build on another up to eight deep; a circle of themes
building on each other is reported and read once. Colour names come from
the file's own `[palette]` first, then from those it builds on.

A `[theme]` section in `config.toml` replaces any style by name, over
the theme its `inherits` names (TOML cannot hold both `theme = "x"` and a
`[theme]` table, so the table names its base itself):

```toml
[theme]
inherits = "one-dark"                                 # a built-in theme or a file; this is the default
keyword = "purple"                                    # a colour: the foreground
comment = { fg = "faint", modifiers = ["italic"] }
"function.builtin" = { fg = "#73d0ff", modifiers = ["bold"] }
"ui.selection" = { bg = "selection" }
"ui.background" = { bg = "#1f2430" }

[theme.palette]                                       # names for colours
purple = "#d4bfff"
faint = "#5c6773"
selection = "#33415e"
```

- **Names** are of two kinds. Source text: any dotted name a highlight
  query captures (`keyword`, `keyword.return`, `string`, `comment`,
  `function.builtin`, `function.method.call`, `variable.member`, `type`,
  `constant`, `number` and the rest: the queries celix comes with use
  nvim-treesitter's names). A capture takes the style of the longest
  leading part of its name the theme has: `function.method.call`, else
  `function.method`, else `function`. This is worked out when a query or a theme is loaded,
  not per frame. A theme can style 255 such names. The
  editor's interface: `ui.text`, `ui.background`, `ui.selection`,
  `ui.cursor`, `ui.cursor.primary`, `ui.cursor.normal`,
  `ui.cursor.select`, `ui.cursor.match`,
  `ui.cursorline`, `ui.search.match`, `ui.virtual.ruler`,
  `ui.virtual.control`, `ui.virtual.overflow`, `ui.virtual.whitespace`,
  `ui.virtual.indent-guide`, `ui.linenr`,
  `ui.linenr.selected`, `ui.past-end`, `ui.statusline`,
  `ui.statusline.mode`, `ui.statusline.normal`, `ui.statusline.insert`,
  `ui.statusline.select`, `ui.message`, `ui.message.warning`,
  `ui.message.error`, `ui.picker.border`, `ui.picker.selected`,
  `ui.picker.match`, `ui.popup.info` (the which-key box, and its keys
  with `ui.popup.info.key`), `ui.bufferline` (the buffer line, and its
  current name with `ui.bufferline.active`; those not set are the status
  line's). What a language server says: `error`, `warning`,
  `info`, `hint` for the mark in the gutter and the message, and
  `diagnostic.error` (and `.warning`, `.info`, `.hint`) laid over the
  text it is about, of which only the colour, underline and modifiers
  are used (a curl under errors and warnings, dots under the others, by
  default).
- **A general name covers the particular ones**: `ui.cursor` is every
  cursor and `ui.cursor.primary` the main one. It does not matter which
  is written first.
- **Colours**: the sixteen by name (`black`, `red`, `green`, `yellow`,
  `blue`, `magenta`, `cyan`, `gray`, each but `black` with a `light-`
  form, `white`, and `default` for the terminal's own); any of the terminal's 256 by
  number; any colour as `"#rrggbb"`; or a name from `[theme.palette]`. On
  a terminal that cannot show a colour, the nearest it can is used.
- **Modifiers**: `bold`, `dim`, `italic`, `underlined`, `reversed`,
  `crossed_out`.
- **Underlines**: `underline = { style = "curl", color = "red" }` in a
  style's table; the styles are `line`, `curl`, `dotted`, `dashed` and
  `double`. A terminal known to draw them (kitty, WezTerm, Alacritty,
  foot, Ghostty, Rio, Contour, Windows Terminal, and any that answers the
  kitty keyboard query) gets them; any other gets a plain underline in
  the text's colour.
- **A style that is given replaces the built-in one whole.** `comment =
  { modifiers = ["italic"] }` is italic in the text's own colour, not
  italic and still gray.
- **A background** (`ui.background`) goes under every part of the screen
  that has no background of its own. It also becomes the terminal's own
  background while celix runs, so that the margin a terminal keeps
  around its cells, and the strip left when the window is not a whole
  number of cells across, are the same colour and not the terminal's.
  The terminal's own is put back on leaving, and if celix dies.
- **Mistakes** are reported by file and line, in the message line, by
  `:config-problems` (which opens the theme file at the line) and by
  `celix --health`, and everything that is right still applies. A theme
  that is not there falls back to the default.
- The format follows Helix's themes, so one of those is most of the way
  to working here. `:config-reload` applies a change at once.

**Known limits:**

- **`:theme` lasts until the configuration is reloaded**, and replaces
  the theme whole: the `[theme]` overrides of `config.toml` are not laid
  over it.
- **Windows Terminal is taken to be 1.19 or later** for styled
  underlines; an older one may draw them wrongly.
- **Colouring the terminal's margin depends on the terminal.** It is
  asked with the usual request (OSC 11) and given its own colour back
  with OSC 111. One that knows neither is unchanged, margin and all. One
  that knows the first and not the second would keep the theme's
  background after celix exits, until the tab is closed; none is known
  to, but few have been tried. Only a background written as red, green
  and blue can be asked for.
- **The default is dark, whatever the terminal is.** It is not chosen to
  suit a light terminal; `theme = "paper"` is the light one. To keep the terminal's own background under the default's
  colours: `"ui.background" = { bg = "default" }`.
- **Which colour goes on what is this project's doing**, not vim-one's:
  the colours are its, but its rules are for Vim's syntax groups, which
  are not the scopes used here. Where the two correspond they agree.
- **A name with a dot in it must be in quotes**, as TOML requires; left
  bare it is read as a table inside a table, which is reported, with the
  quoted form to use.
- **A misspelt name for source text is not reported**: any dotted name
  may be one a query captures, so `kyword = "red"` is kept and styles
  nothing.
- **Helix's interface names that have no counterpart here** (`ui.popup`, other `ui.virtual` names, the general `diagnostic`, and so
  on) are
  reported as unknown.

### Licensing

Helix is MPL-2.0. celix takes ideas from it, not code: nothing is copied or
translated from Helix's source, and its query files are not reused.
Highlight queries are nvim-treesitter's (Apache 2.0), vendored unmodified;
the other tree-sitter queries are written here. The licence of every
vendored dependency, grammar and query is recorded next to it.

The fuzzy matcher scores matches the way the fzy program does (MIT). That
is an algorithm, described in its documentation and reimplemented in many
tools; the code here was written for this project and is not a copy.

celix itself is under the Apache License 2.0 (`LICENSE`).

## Performance

Performance is a key indicator, so it is measured rather than assumed. The
aim for now is to notice regressions quickly, not to gate work: nothing fails
the build on a benchmark number.

Reference points to compare against (not limits):

| Indicator | Reference |
|---|---|
| Startup, no config: time added over an empty program | ≤ 2 ms |
| Startup, typical config, to first frame | ≤ 5 ms over the same floor |
| Keypress to finished frame, typical edit | ≤ 1 ms |
| Keypress to finished frame, worst case | ≤ 16 ms |

Startup is always reported against the *floor*: an empty C program built
with the same flags. The floor is what the OS charges to create any process
(about 3.3 ms on the Windows development machine); only what celix adds to
it is ours to fix.

Startup sequence. The first frame is drawn before the event loop exists:

1. `main` starts the event-loop library's one-time setup on a helper thread
   and carries on without waiting.
2. The main thread reads the configuration, loads the file, reads the
   list of languages if there is a file (for its layout, not its colour)
   and draws the first frame using direct terminal calls only. The frame
   is plain text.
3. It then loads the grammar for the file's language, parses, and draws
   again with colour. (A large file is handed
   to a background job instead, once the loop exists.)
4. Only then does it collect the helper thread, create the loop and start
   waiting for input.

This exists because libuv's one-time setup costs about 3 ms on Windows, and
the DLLs it imports cost about 2 ms more to load before `main` even runs;
together they would nearly triple startup. With the setup on a helper thread
and those DLLs delay-loaded (MSVC builds), time to the first frame stays
within about 0.1 ms of an empty program. Paths that never need the loop
(`--version`, `--health`) never pay for it.

The MinGW build cannot delay-load and pays the 2 ms; it is a development
build, and startup numbers are taken from MSVC.

Tooling:

| Tool | What it answers | How to run |
|---|---|---|
| `bench-startup` | End-to-end startup against the floor: to the first frame (`--exit-when-ready`), to a running event loop, and for `--health` | `cmake --build --preset release --target bench-startup` |
| `celix --startup-time` | Where the time inside `main` goes, and how long the process took to reach `main` | Always available |
| `bench-micro` | Cost of individual primitives | `cmake --build --preset release --target bench-micro` |
| Tracy zones (`PROF_ZONE`) | Per-frame and per-function timing while editing | `profile` preset, then connect the Tracy viewer (v0.11.1) |
| AddressSanitizer | Memory errors | `asan` preset |
| `key_probe` | What a terminal really sends for each key, paste, mouse action and query, and how celix reads it. Run it by hand in the terminal in question | Built with everything else; run `key_probe` from the build directory |

`--target bench` runs both benchmarks. They are run after each milestone or
major piece of work, not after every change, and the numbers are appended to
[bench/results.md](bench/results.md).

Tracy starts background threads at launch, so the `profile` build is for
studying the running editor, not for measuring startup. To profile a
short-lived run, set `TRACY_NO_EXIT=1` so the process waits for the viewer.

## Building

```
cmake --preset release
cmake --build --preset release
ctest --preset release
```

Presets: `debug`, `release`, `asan`, `analyze`, `tidy`, `profile`.
`tidy` needs clang-tidy on `PATH`. It runs on our own code only, not on
what is vendored, with `.clang-tidy` at the root (and `tests/.clang-tidy`,
`bench/.clang-tidy`, which add to it) saying which checks are off and
why. Where clang-tidy is not installed on Windows, run it on Linux (WSL)
for everything but the Windows-only files, and check those with clangd,
which applies the same configuration:

```
wsl --exec bash tools/linux_check.sh tidy -DCELIX_CLANG_TIDY_EXE=<path to clang-tidy>
clangd --check=src/platform/os_win32.c        # and each other *_win32.c
```

The configuration is kept readable by clangd 17 (an older clangd than
the clang-tidy above, and the one this has been tried with): a key it
does not know makes clangd ignore the whole file.

To build and test the Linux side from Windows, with WSL installed (a
compiler, CMake and Ninja inside it):

```
wsl --exec bash tools/linux_check.sh debug
wsl --exec bash tools/linux_check.sh asan -DCELIX_SANITIZE=ON
wsl --exec bash tools/linux_check.sh tsan
wsl --exec bash tools/linux_check.sh clean
```

`tsan` builds with ThreadSanitizer and runs the unit tests, for changes
to anything that works on another thread. The script prints the build
directory, then only failures, sanitizer summaries and totals. It runs
the unit tests once, itself, so the CTest total it prints is one less
than `ctest` gives. This is the real check of the POSIX code: it runs.
macOS can only be compile-checked from here.

The build directory is not in the repository, which WSL sees as a
Windows drive where file access is several times slower: it is
`${XDG_CACHE_HOME:-$HOME/.cache}/celix-build/<checkout>/wsl-<name>` on
the Linux side, one `<checkout>` per worktree. `clean` removes this
checkout's directories there and those of checkouts that no longer
exist. To build in the repository as before:
`wsl --exec env CELIX_CHECK_BUILD_ROOT=build bash tools/linux_check.sh debug`.

To compile-check the POSIX code from Windows, with Zig installed:

```
zig cc -target x86_64-linux-gnu -std=c11 -Wall -Wextra -Werror -Isrc -c src/platform/os_posix.c -o os_posix.o
zig cc -target aarch64-macos    -std=c11 -Wall -Wextra -Werror -Isrc -c src/platform/os_posix.c -o os_posix.o
```

On Windows, the default presets use whatever compiler CMake finds first. To
build with MSVC from any shell, use the `msvc-*` presets through the wrapper,
which sets up the Visual Studio environment:

```
tools\msvc.cmd cmake --preset msvc-release
tools\msvc.cmd cmake --build --preset msvc-release
tools\msvc.cmd ctest --preset msvc-release
```

### Running some of the tests

`ctest` runs `celix_tests --jobs N`: every test function in a process and
a directory of its own (`celix_tests_work/<name>`), `CELIX_TEST_JOBS` at
once (half the processors, eight at most). By itself `celix_tests` runs
them in one process, one after another, which is what a debugger wants;
`celix_tests rope =history` runs the functions whose names contain
`rope` and the one named `history`, `--list` lists them and `--times`
prints what each took. `tools/linux_check.sh` does the same and takes
the names in `CELIX_TEST_ONLY`. The total of checks is the same from run
to run on one system.

`test_pty_session` (`tests/pty_session.c`) runs a script of keys against
the built editor in a pseudo-terminal and prints the screen as text;
`tests/sessions/` holds the scripts, of which CTest runs `lsp`.

### Installing and packaging

```
cmake --install build/release --prefix <prefix> --strip
cmake --build --preset release --target package
bash tools/install_check.sh <prefix>
```

celix finds what it comes with in the `runtime` directory beside its
executable, so the two are installed side by side and what is installed
can be moved anywhere:

```
Windows                    elsewhere
<prefix>\celix.exe         <prefix>/lib/celix/celix
<prefix>\runtime\          <prefix>/lib/celix/runtime/
                           <prefix>/bin/celix -> ../lib/celix/celix
<prefix>\LICENSE           <prefix>/share/doc/celix/LICENSE
<prefix>\docs\             <prefix>/share/doc/celix/
<prefix>\licenses\         <prefix>/share/doc/celix/licenses/
```

`licenses/` holds `third_party/README.md` and the licence file of
everything vendored. Nothing of the vendored libraries' own install rules
is installed.

The `package` target (CPack) makes the release archive of that tree in
`build/<preset>/package/`: `celix-<version>-<system>-<processor>`, a zip
on Windows and a tar.gz elsewhere, with its SHA-256 beside it. Running
`--target package-grammars` beforehand fetches, builds, verifies and
stages all 18 built-in grammars (and their upstream licences under
`licenses/grammars/`) so the archive includes them automatically; without
it, a local `package` build stays offline and carries C only. The
Windows archive is the MSVC release build (`tools\msvc.cmd cmake --build
--preset msvc-release --target package-grammars` then `--target package`),
which imports only KERNEL32. The Linux release archive is built via
`tools/linux_glibc_cc.sh` (`zig cc -target x86_64-linux-gnu.2.28`),
linking only the C library dynamically with a `glibc 2.28` floor (RHEL 8,
Debian 10, Ubuntu 20.04 and newer). A fully static build is not offered,
because grammars are loaded with `dlopen`.

`tools/install_check.sh` copies an installed tree, or an unpacked
archive, somewhere else and runs it there with an empty home directory:
`--version`, `--health` (which must load the installed grammars and
report nothing broken; pass `--all-grammars` to require all 18 languages
and `licenses/grammars/`) and `--exit-when-ready` on a C file.

### Continuous integration

`.github/workflows/ci.yml` runs the commands of this section on GitHub's
machines: the MSVC debug and release presets and a MinGW debug build on
Windows; GCC debug and release, Clang debug, and the `asan` and `tsan`
variants of `tools/linux_check.sh` on Linux; Clang debug and release on
macOS; the `analyze`, `msvc-analyze` and `tidy` presets; and the
structural rules by themselves. Each job keeps its test logs as an
artifact. `tools/linux_check.sh` ends with 1 if the build, a test or a
sanitizer's report says so. The workflow has not run yet: it was written
and its commands tried on Windows and Linux, and its first run is also
the first run of the tests on macOS.

A tag `v<version>`, where `<version>` is the one in `CMakeLists.txt`,
also builds the three archives, unpacks each elsewhere and runs it, and
attaches them to a draft release for the maintainer to publish.

## Repository layout

```
src/<package>/   implementation and internal headers, one directory per layer
tests/<package>/ unit tests, mirroring src/
bench/           benchmarks and recorded results
fuzz/            fuzz targets for the parsers (the `fuzz` preset, clang only)
tools/           build and check scripts
runtime/         what celix loads at run time and is not built from C: the
                 list of languages, queries written for this project
docs/            pages for people using celix: installing, getting started,
                 configuration, troubleshooting, and the generated key and
                 setting references
```

`examples/` holds seven proof Lua plugins exercising the plugin API
(`todo-comments`, `gitsigns`, `file-tree`, `trouble`, `conform-lint`,
`flash`, `session`), and `third_party/` holds vendored dependencies with
their licences, including the C grammar the build makes
(`third_party/grammars/`). The build assembles `runtime/` beside the
executable. Reserved: `include/celix/` for a future public C API (today
the plugin API is Lua).
