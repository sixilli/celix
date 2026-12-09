# Roadmap

Features grouped by category. This is a menu, not a schedule: pick from it in
whatever order makes sense. Each category names the package it lives in and
what it needs first, so the constraints on ordering are visible.

- `[x]` done, `[ ]` not started. Items marked *(later)* are wanted but not
  needed for a usable editor.
- Decisions behind these items are in [README.md](README.md); rules for
  building them are in [AGENTS.md](AGENTS.md).

Contents:

1. [Foundation](#1-foundation)
2. [Text core](#2-text-core)
3. [Editing model](#3-editing-model)
4. [Documents and files](#4-documents-and-files)
5. [Event loop and platform](#5-event-loop-and-platform)
6. [Terminal](#6-terminal)
7. [Rendering](#7-rendering)
8. [UI components](#8-ui-components)
9. [Syntax](#9-syntax)
10. [Language servers](#10-language-servers)
11. [Search and navigation](#11-search-and-navigation)
12. [Version control](#12-version-control)
13. [Configuration](#13-configuration)
14. [Lua plugins](#14-lua-plugins)
15. [Command line and session](#15-command-line-and-session)
16. [Quality and release](#16-quality-and-release)
17. [Helix keymap parity](#helix-keymap-parity)

A suggested first slice is at the [end](#a-first-vertical-slice).

---

## 1. Foundation

Packages: `base/`, `mem/`, `core/`, `prof/`. Needs: nothing.

**Memory**
- [x] Arena (reserve, commit on demand, mark and rewind)
- [x] Pool / free list on top of an arena, for fixed-size nodes
- [x] Thread-safe pool and atomic reference counts (for rope nodes)
- [ ] Arena statistics in `--health` or a debug command (peak use per arena)

**Containers** (arena-backed, generic, one implementation each)
- [x] Growable array
- [ ] Hash map
- [ ] String interning table (`StrId`)
- [ ] Small bitset

**Strings and text primitives**
- [x] `Str`, copy, concatenate, C-string conversion
- [x] Path join, PATH-list iteration
- [x] String builder (`StrBuf`) with formatted append
- [ ] Str search, split, trim, prefix / suffix, case-insensitive compare
- [ ] Number parsing and formatting
- [ ] Path: normalise, basename / dirname / extension, relative-to, `~` expansion
- [x] UTF-8 decode, encode, validate
- [x] Graphemes and display width (vendors utf8proc)

**Diagnostics**
- [x] `Status`, `Err`, `TRY`, `ASSERT`
- [x] Startup trace, Tracy zones
- [ ] Log (levels, to a file, never to the terminal the editor is drawing on)

---

## 2. Text core

Package: `core/`. Pure logic, no I/O. Needs: Foundation (pool, UTF-8,
graphemes). This is the heart of the editor and everything else depends on it.

**Buffer**
- [x] Rope with immutable, shared, reference-counted nodes: build from
      bytes (streaming builder), insert, delete, iterate chunks
- [x] Snapshots: a consistent version readable from another thread
- [x] Line index: byte offset to line and back, line count
- [ ] Rope: sub-range as a rope (slice), concatenate two ropes
- [x] Rope: grapheme-aware movement across chunk boundaries (`core/text`)
- [ ] Rope: edit the leaf in place when nothing else shares the path
      (insert is ~1 to 4 microseconds today; this would cut it several-fold)
- [x] Position conversions: byte to line, display column and back
- [ ] Position conversions: UTF-16 column (for LSP)
- [ ] Column lookups that do not scan from the start of the line (needed
      for very long lines; today they cost time proportional to the column)
- [ ] Line-ending handling (LF, CRLF) as a property of the document

**Selections**
- [x] Range (anchor, head) and its invariants
- [x] Selection: ordered set of ranges with a primary; merge overlaps
- [ ] Grapheme-aware cursor semantics (the cursor is a one-wide range)

**Transactions**
- [x] Change set: retain / delete / insert, built from a list of edits
- [x] Apply to a rope
- [x] Compose two change sets
- [x] Invert (for undo)
- [x] Map a position or selection through a change set
- [x] Transaction: change set plus resulting selection
- [ ] Apply many edits in one pass over the rope (today each step is a
      separate rope edit; matters for thousands of selections)

**History**
- [x] Undo tree of revisions
- [x] Undo, redo (redo follows the branch last visited)
- [x] Earlier / later by count and by time, across branches
- [x] Commit points (what groups into one undo step; an editor-level policy)
- [ ] Configurable memory limit; drop the oldest revisions past it
- [ ] Spill old revisions to an append-only log on disk; the same log gives
      persistent undo and crash recovery *(later)*

**Motions and text objects** (pure functions: text and range in, range out)
- [x] Character, line (with a sticky goal column), word and WORD motions
- [x] Line start / end, first non-blank
- [ ] Sub-word motions (camelCase, snake_case parts)
- [x] Find / till character, repeat
- [x] Paragraph motions (`] p`, `[ p`)
- [ ] Matching bracket
- [ ] Text objects: word, paragraph, pairs, quotes
- [ ] Surround: add, replace, delete

**Text operations** (pure)
- [x] A new line keeps the indentation of the one it came from, and goes
      one level deeper after an opening bracket; an `indent` setting (a tab
      or a number of spaces)
- [x] Indentation detected from the file (`:indent-style` overrides it for
      a buffer)
- [ ] Indentation set per language
- [x] Toggle line and block comments, with the tokens from
      `languages.toml`
- [x] Join lines, change case, indent and unindent
- [x] Increment / decrement numbers (decimal, hex, binary, octal)
- [ ] Increment / decrement dates
- [x] Auto-pairs (`auto-pairs`, on by default)
- [ ] Auto-pairs per language
- [x] Regex matching (`core/regex`, on PCRE2 with its JIT), with a bound on
      the work one search may do
- [ ] Regex matching straight over rope chunks, without copying the
      document out first

---

## 3. Editing model

Package: `editor/`. Needs: Text core. Turns key presses into transactions.

**Commands**
- [x] Command registry: name, function, doc string, one table
- [ ] Command context (editor, view, document, count, register, scratch)
- [x] Command line and typed commands: `:write [file]`, `:quit`, `:quit!`,
      `:write-quit`, with their short forms
- [x] Typed commands: `:<number>`, `:goto`, `:buffer-close-others`,
      `:earlier`, `:later`; `~` in the paths given to `:open` and `:write`
- [x] Typed commands: completion of names and file paths on `tab`,
      history, the doc string shown while typing; `:set`, `:get`,
      `:toggle`, `:config-open`, `:indent-style`, `:set-language`, `:cd`,
      `:pwd`, `:sort`, `:rsort`, `:reflow`, `:reg`, `:bc name`
- [ ] Typed commands: the rest of the set (`:line-ending` and others)

**Keymaps and modes** (rebinding is a first-class feature; see README)
- [x] Key notation: parse and print (`C-x`, `A-left`, `space`, ...), pure
- [x] Keymap trie, pending-key state, timeout-free which-key behaviour
- [x] Default keymap as a data table in the same form as user config; no
      hard-coded keys anywhere else
- [x] Binding targets: command, typed command with arguments, command
      list, nested keymap (custom minor mode)
- [ ] Binding targets: raw-key macro, plugin command
- [x] Merge user bindings over defaults key by key; unbinding (`no_op`)
- [x] Per-context keymaps for UI components: prompt, picker
- [ ] Per-context keymaps for the components to come (menu, popup)
- [x] Diagnostics: unknown command, malformed key, wrong kind of value,
      sequence too long
- [ ] Diagnostics: shadowed sequence, key the terminal cannot distinguish
- [x] Reload from config (`:config-reload`)
- [ ] Run-time `:bind` / `:unbind`
- [ ] Generated keymap reference from the live keymap
- [x] Modes: normal, insert, select
- [x] Goto minor mode (`g` prefix: line start / end, first non-blank, first
      and last line)
- [ ] Minor modes: match, view, window, space
- [x] Counts
- [ ] Sticky modes

**Selection commands**
- [x] Extend, collapse, flip, keep primary, remove primary
- [x] Select all, whole lines (extend, to bounds, shrink to bounds), split on
      lines, merge, trim, rotate and remove the primary
- [x] Select regex within selections, split on regex
- [x] Keep / remove selections matching a regex
- [x] Copy selection to the line above / below
- [x] Rotate selection contents, align, merge consecutive selections

**Editing commands**
- [x] Insert, append, open line above / below
- [x] Delete, change
- [x] Replace with a character, replace with yanked
- [x] Yank, paste before / after (one unnamed register)
- [x] Named and special registers (`" _ / + * % # .`), system clipboard
- [x] The `:` register (last command), `C-r` on the command line, `:reg`
      to list the registers
- [ ] A history of yanks
- [x] Repeat last insert (`.`); repeat last find (`A-.`)
- [x] Macros: record and replay, kept as text in a register
- [ ] Macros and repeat: carry pasted text; let a macro replay another
      (needs a guard against one that replays itself)
- [ ] Shell integration: pipe, filter, insert output, keep by exit status

**Navigation state**
- [x] Jump list: record on search, go-to-line and buffer changes; `C-o`,
      `C-i`, `C-s`
- [ ] Jump list: carry positions through later edits (today a jump into
      changed text lands at the old offset); a picker for it
- [ ] Marks *(later)*

---

## 4. Documents and files

Package: `editor/`, with pure parts in `core/`. Needs: Text core, Event loop.

**Loading**
- [x] Read a file into a rope (blocking; fine for ordinary files)
- [ ] Read large files without blocking the UI
- [x] Detect line endings (kept per document, `:line-ending`) and binary
      files
- [ ] Detect a BOM
- [ ] Encoding detection and conversion for non-UTF-8 files (UTF-16 and
      legacy code pages are common on Windows)
- [ ] Very large files: progressive load, bounded memory

**Saving**
- [x] Atomic write (temporary file and rename)
- [ ] Preserve permissions and ownership across the rename; fallback when
      the rename is refused because another process has the file open
      (Windows)
- [ ] Final-newline and trailing-whitespace options
- [ ] Format on save (see Language servers)
- [ ] Auto-save *(later)*
- [ ] Write through symlinks and to read-only files, with clear errors

**Document state**
- [x] Document struct: rope, history, selections per view, path, language,
      modified flag, version counter
- [x] Buffer list and scratch buffers: `:open`, `:new`, `:buffer-next`,
      `:buffer-previous`, `:buffer-close`, `:write-all`, `:quit-all`;
      several files on the command line
- [x] File identity: one buffer per file however the path is spelled (asked
      of the file system, so case, links and relative paths are all covered)
- [ ] Read-only buffers
- [ ] Open the files named on the command line after the first frame,
      except the one shown (each costs about 0.3 ms before it today)
- [ ] Detect change on disk, reload, and conflict prompt
- [x] Language detection: file name, extension, shebang
- [x] Indentation detection (tabs versus spaces, width)
- [ ] `.editorconfig` support

**Workspace**
- [ ] Workspace root detection (VCS directory, marker files)
- [ ] Recent files *(later)*

---

## 5. Event loop and platform

Package: `platform/` (vendors libuv). Needs: Foundation.

**Loop**
- [x] libuv integrated and built from source; status translation in one place
- [x] Loop wrapper: run, stop, timers, deferred calls
- [x] Startup: libuv's one-time setup on a helper thread, its DLLs
      delay-loaded, first frame before the loop exists
- [x] Main loop: input, redraw scheduling, idle work
- [ ] Deferred work after first frame (health probe, plugin load)
- [ ] Test that fails if the MSVC release executable gains a load-time DLL

**Jobs**
- [x] Worker-pool jobs with results delivered on the main thread
- [x] Cancelling a job; jobs cancelled and waited for at shutdown
- [ ] Context (`Ctx`): label, start time, deadline, parent; cancelling
      releases owned processes, timers, requests and arena
- [ ] Watchdog thread: detect a stalled main loop and log the current context
- [x] Child processes: spawn with an argument list, output streamed from
      both pipes, exit status, kill; killed at shutdown
- [ ] Input to a child process (its standard input is closed today)
- [x] The editor asks for a frame when background work changes something
- [x] ThreadSanitizer run of the tests on Linux (`linux_check.sh tsan`)
- [x] Killing a child ends everything it started (job object on Windows,
      process group elsewhere)
- [x] The same for every child at an orderly shutdown
- [ ] Children ended when the editor itself dies: Windows does this
      already (libuv keeps them in a job that goes with the process);
      elsewhere they are left running
- [ ] Executable lookup honouring `PATHEXT`; safe launching of `.cmd` /
      `.bat` shims on Windows

**System services**
- [x] File system: read, write, replace, remove, identity; list, create and
      remove directories
- [ ] File system: stat (size, times), rename, recursive create
- [ ] File watching
- [x] Clipboard: the Windows API; `pbcopy` on macOS (unverified); helper
      programs on Linux (`wl-clipboard`, `xclip`, `xsel`; verified with `xsel`)
- [x] Clipboard: OSC 52 for remote sessions (yank only; not yet checked in
      a real terminal)
- [ ] Clipboard: Windows clipboard from inside WSL; line-ending conversion
      to match the document
- [x] Suspend / resume (`C-z`; not yet checked in a real terminal)
- [ ] Signals and console events: resize, terminate
- [ ] Standard directories per OS (config, data, cache, log)

---

## 6. Terminal

Package: `term/` (new, above `platform/`). Needs: Event loop. Knows nothing
about the editor: it turns bytes into input events and a cell grid into bytes.

**Setup**
- [x] Raw mode on Windows and POSIX, with the previous settings restored
- [x] Windows console: VT input and output modes, UTF-8
- [x] Terminal size, direct writes, and input through the event loop
- [x] Restore the terminal on every exit path: crashes, failed assertions,
      kill signals, the window being closed
- [x] Capability queries sent and their replies parsed
- [ ] Capability detection: turn the replies (and the environment) into
      `TermCaps`: true colour, kitty keyboard, synchronised output

**Input**
- [x] Parser for key sequences (pure, in `core/`, fuzzable)
- [x] Kitty keyboard protocol, with legacy fallback (parsing; not yet
      checked against a real terminal)
- [x] Bracketed paste
- [x] Mouse: click, drag, scroll (SGR reports)
- [x] Focus in / out
- [x] Replies to capability queries recognised and passed on
- [x] Resize notices
- [ ] Replies that arrive as strings (DCS, OSC), should a query need them

**Verification** (input on Windows is the riskiest part; check it early)
- [x] `key_probe`: a tool that shows the bytes each key sends and how they
      are parsed
- [x] Smoke-tested through a pseudo-console (winpty) with scripted input
- [ ] Manual matrix with `key_probe`: Windows Terminal first, then legacy
      console, SSH, tmux
- [ ] Emulator check: feed emitted bytes to a terminal emulator library
      (candidate: libghostty-vt, test-only) and compare its screen with the
      intended cell grid
- [ ] Tests against real pseudo-terminals, including ConPTY *(later)*

**Output**
- [x] Cell grid: grapheme, foreground, background, attributes
- [x] Diff against the previous frame; only changed cells are sent
- [x] Colours: true colour, 256, 16, none, with downgrade
- [x] Bold, dim, italic, underline, reverse, strike
- [ ] Underline styles (curly, dotted) and underline colour
- [x] Cursor shape and visibility
- [x] Synchronised output brackets
- [x] Enter / leave sequences: alternate screen, paste, focus, mouse,
      keyboard protocol
- [ ] Cheaper output for long blank runs (erase to end of line)
- [x] One write per frame to the real terminal
- [ ] Wide and zero-width characters, ambiguous-width setting

---

## 7. Rendering

Package: `editor/` (view to cell grid). Needs: Text core, cell grid from
Terminal. Runs headless, so it is testable without a terminal.

**View**
- [x] View struct: document, scroll offset, size, per-view selection
- [x] Scrolling that follows the cursor; pages and half pages; centre / top /
      bottom alignment; line-by-line view scrolling
- [x] Scroll-off margin (`scrolloff`, 5 by default)
- [x] Soft wrap, with wrap indicator and indent-aware continuation
      (`soft-wrap`; not yet tried in a real terminal)
- [x] Horizontal scroll when wrap is off

**Text decoration**
- [ ] Style spans from several sources merged per line (syntax, selection,
      diagnostics, search matches)
- [x] Selections and cursors, primary distinguished
- [x] Cursor line (`cursorline`), rulers (`rulers`)
- [ ] Cursor column
- [x] Whitespace rendering, tab expansion
- [x] Indent guides (`indent-guides`); visible whitespace (`whitespace`)
- [x] Matching-bracket highlight
- [ ] Virtual text: inlay hints, inline diagnostics, end-of-line annotations

**Chrome**
- [x] Gutter: absolute line numbers
- [x] Line numbers: absolute, relative, or both (`line-number`)
- [ ] Gutters: diff, spacer, and which are shown
- [x] Status line: mode, file, modified, pending keys, language,
      position and line count; the path gives way when the row is short
- [ ] Status line with configurable segments
- [x] Buffer line (`bufferline`); a click on a name is still to come

**Themes**
- [x] Theme model: scope names to styles, set from `[theme]` in the
      configuration file; colours by name, number or RGB; modifiers
- [x] Palette
- [ ] Theme files, choosing one by name, a theme that builds on another
- [ ] Finer scopes than the fixed set, with fallback along dotted names
      in the theme (today the fallback is in the query, to a fixed set)
- [x] Built-in themes compiled in: One Dark (the default) and one that
      keeps to the terminal's own colours; `inherits` chooses
- [ ] A light built-in theme, and choosing by the terminal's background
- [x] UI element styles there are today (text, background, selection,
      cursors, line numbers, status line, messages, picker)
- [ ] UI element styles for what is still to come (popup, menu, ...)
- [ ] Underline styles and colours

---

## 8. UI components

Package: `ui/` (new, above `editor/` rendering primitives). Needs: Rendering,
Editing model. These are the fixed building blocks that both built-in features
and Lua plugins use; each has one implementation and a declarative
description.

**Framework**
- [ ] Compositor: layer stack, focus, event routing, redraw requests
- [x] Layout: split tree (horizontal / vertical), focus, close
- [x] Layout: swap; a file opened in a new window
- [ ] Layout: resize
- [x] Shared one-line input (`core/line_edit`) for the command line and
      the picker's query: a cursor, the editing keys, long lines scrolled
- [x] Shared one-line input: history, `C-r` and a register, completion
      on the command line

**Components**
- [ ] Prompt / command line
- [x] Picker: fuzzy filter over several words, scrolling list, matched
      letters picked out, its own keymap
- [x] Picker: matching put off until the list is next needed, and narrowed
      from the previous matches when the query only grew
- [ ] Picker: preview pane, columns, multi-select, items arriving while it
      is open (async source), open in a split
- [ ] Popup (anchored to cursor or centred), with scrolling and markdown-ish
      text
- [ ] Menu (completion style), with detail pane
- [x] Info box (which-key hints for pending keys), shown at once or after
      a configured delay, or not at all
- [ ] Notifications and status messages
- [ ] Confirm / choice dialog
- [ ] Panel: persistent side or bottom region *(later)*

---

## 9. Syntax

Package: `syntax/` (vendors tree-sitter). Needs: Text core, Jobs.

**Engine**
- [x] tree-sitter built in, reading from the rope without copying
- [x] Incremental re-parse from transactions, undo and redo included
- [x] A time budget for parsing, on the main thread: a parse that overruns
      it is abandoned and the document stays plain
- [x] Parse off the main thread: large first parses, and any parse that
      overruns its frame; edits made meanwhile replayed onto the result;
      a parse nobody wants any more cancelled and discarded
- [x] The status line says when a parse is under way
- [ ] Language injections (nested languages), layered trees

**Grammars**
- [x] Grammar loading on first use, from shared libraries in the runtime
      directories (`CELIX_RUNTIME`, the user's, the one beside the program)
- [x] The C grammar, built with celix
- [x] `celix --health` lists the runtime directories and the grammars
      that load
- [x] `celix --grammar fetch`, `build` and `install`, for the languages
      named or all of them; `:grammar-install` in the editor
- [x] A line to say that a grammar can be installed, when a file's
      language has none; nothing is fetched unasked
- [x] An install page for users (`docs/INSTALL.md`): the optional tools,
      and a C compiler on each system; `--health` says which will be used
- [ ] The fourteen grammars beyond C seen to load, and their queries
      checked
- [ ] Grammars with a C++ part; several installs side by side
- [ ] Prebuilt grammars per platform in release packages
- [x] Language registry: `languages.toml` in the runtime directories,
      with name, file types, and the grammar's repository and commit;
      the user's own file laid over the one celix comes with
- [x] Language registry: comment tokens
- [x] Language registry: indent settings; detection by file name and
      shebang line

**Queries**
- [x] Highlights, mapped to theme scopes; `#eq?`, `#match?`, `#any-of?`
- [x] Highlight colours from the configuration file's `[theme]`
- [ ] Highlights of the visible lines kept between frames when neither the
      tree nor the view has changed
- [x] Text objects (function, class, parameter, comment, test), with a
      query for C written here
- [ ] Text-object queries for the other languages
- [ ] Indentation
- [ ] Locals (scopes, definitions, references)
- [x] Query sources tracked with their licences (not Helix's query files)

**Features on top**
- [x] Syntax-aware selection: expand, shrink, next / previous sibling,
      all siblings, all children, parent's start and end
- [ ] Shrink retracing the selections that expand grew from
- [x] Syntax-aware motions (next and previous function, type,
      parameter, comment, test)
- [ ] Rainbow brackets *(later)*

---

## 10. Language servers

Package: `lsp/` (new; vendors yyjson). Needs: Jobs and child processes,
Documents, UI components (popup, menu, picker).

**Client**
- [x] JSON-RPC framing and message parsing into a per-message arena (pure)
- [x] Server lifecycle: spawn, initialise, shutdown, restart (`:lsp-restart`),
      crash reported with the server's last words
- [ ] Automatic restart after a crash
- [x] Capability negotiation, UTF-8 position encoding with UTF-16 fallback
- [x] Document sync: open, incremental change, save, close
- [x] Server per language and workspace, named in `languages.toml`;
      `celix --health` says which are installed
- [ ] Settings for servers (initialisation options, `workspace/configuration`)
- [ ] Language ids that differ from the language's name (`shellscript`,
      `typescriptreact`)
- [ ] Several servers per language
- [ ] Request cancellation, timeouts, progress reporting

**Features**
- [x] Diagnostics: gutter, underline, status-line counts, message at the
      cursor, `] d` `[ d` `] D` `[ D`, picker (`space d`)
- [ ] Diagnostics: inline text, code and related places, tags; for the
      whole workspace
- [ ] Completion, with resolve, documentation and auto-import edits
- [ ] Hover, signature help
- [x] Go to definition (`g d`)
- [x] Go to declaration, type definition, implementation, references
      (`g D`, `g y`, `g i`, `g r`)
- [ ] Document and workspace symbols
- [ ] Rename, code actions, workspace edits (multi-file)
- [ ] Formatting, range formatting, format on save
- [ ] Inlay hints, document highlight
- [ ] Snippets: parse and expand with tab stops
- [ ] Code lens, call hierarchy, semantic tokens *(later)*

**Debugging**
- [ ] Debug adapter protocol client *(later)*

---

## 11. Search and navigation

Packages: `core/` for matching, `editor/` for the features. Needs: UI
components (picker, prompt), Jobs.

**In the buffer**
- [x] Search forward / backward with live preview, next / previous, going
      round the ends of the document
- [x] Search for the selection, as whole words or not
- [x] Smart case
- [x] Search register (`/`)
- [x] History of patterns
- [ ] Settings: smart case on or off, wrap-around on or off
- [x] Highlight every match on screen

**Fuzzy matching**
- [x] Fuzzy scorer (pure), with match positions for highlighting
- [ ] Incremental filtering of large lists off the main thread (50,000
      items take 5 ms a key today, on the main thread)

**Across files**
- [x] File walker honouring `.gitignore`, `.ignore` and hidden-file rules
      (glob matching and the ignore rules are pure, in `core/`)
- [x] File picker, from the current directory
- [x] File walker: the user's global ignore file, `.git/info/exclude` and
      the ignore files above the root; an option to show hidden files
- [x] File picker fills as the walk goes on
- [ ] File walker: with no limit; `core.excludesFile`
- [ ] Workspace root detection, so that `space f` starts from the project
      and `space F` from the current directory
- [x] Global search through ripgrep, streamed into a picker (`space /`)
- [x] Global search reads PCRE2 patterns when ripgrep's own engine cannot
- [x] Global search: from the project or the current directory, literal
      (`-F`) and by glob (`-g`)
- [ ] Global search: a preview of the match
- [x] Workspace root: the nearest directory up with a version-control
      or `.celix` marker; `space f` lists from it, `space F` from the
      current directory
- [x] File picker: the walk on a worker thread, cancellable, up to
      200,000 files
- [x] Picker: matching in pieces of a few milliseconds between frames,
      dropped when the query changes; long lists sorted only at the top
- [ ] File picker: files shown as they are found
- [ ] "ripgrep is not installed" popup driven by the health struct

**Pickers built on the above**
- [x] Buffers
- [x] Jump list (`space j`), commands (`space ?`), the last picker again
      (`space '`)
- [ ] Registers
- [ ] Symbols and diagnostics (with Language servers)
- [ ] Changed files (with Version control)
- [ ] File explorer *(later)*

---

## 12. Version control

Package: `vcs/` (new). Needs: Child processes, Documents, Rendering (gutter).

- [ ] Line diff (vendored xdiff or in-house), run off the main thread
- [ ] Base revision of a file through `git`, refreshed on change
- [ ] Diff gutter
- [ ] Next / previous hunk, select hunk, reset hunk
- [ ] Branch name in the status line
- [ ] Changed-files picker
- [ ] Blame *(later)*

---

## 13. Configuration

Packages: `core/` for parsing, `editor/` for applying. Needs: Foundation.

**File**
- [x] TOML parser: tomlc17, vendored
- [x] Locate `config.toml`: per-OS user directory, or `--config`
- [ ] Workspace override
- [x] Errors with line and key; what is right still applies; never blocks
      startup; `celix --health` lists every problem

**Schema**
- [x] One table describing every setting (integers with a range, so far)
- [ ] Setting types beyond integers; documentation strings; more settings
      than `tab-width`
- [x] Keymaps per mode: rebinding, unbinding, sequences of any depth
      (see Editing model, Keymaps)
- [ ] Keymaps per UI context
- [x] The theme, in `[theme]` of the configuration file
- [ ] Theme selection by name, from theme files
- [ ] Language and language-server settings
- [ ] `[plugins] paths`

**Runtime**
- [x] `:set`, `:get`, `:toggle` for a session
- [x] `:config-reload`
- [x] `:config-open`
- [ ] Generated settings reference from the schema table

---

## 14. Lua plugins

Package: `plugin/` (new; vendors Lua). Needs: Configuration, Editing model,
UI components. The interpreter is created only when plugins are configured.

**Runtime**
- [ ] Lua built in with its own allocator and a memory cap
- [ ] Plugin discovery from the configured paths, load order, lazy loading
- [ ] Error isolation: a failing plugin is reported and disabled, nothing else
- [ ] Runs on the main thread; async work as coroutines over the event loop
- [ ] Every entry into plugin code runs under a context naming the plugin
      and entry point
- [ ] Instruction-count hook: enforce the context's time allowance and
      Ctrl-C; capture a Lua stack trace; unwind the call
- [ ] Soft limit (warn and log once) and hard limit (interrupt), configurable
- [ ] Task list command: suspended coroutines, what each awaits, for how
      long, and its stack
- [ ] Freeze report: plugin, entry point, API call in progress, elapsed
      time, stack trace; written to the log and shown as a notification
- [ ] Restricted standard library (decide what `io` / `os` access is allowed)

**API** (one stable, documented surface; generated reference)
- [ ] Editor: documents, text, selections, apply a transaction
- [ ] Commands: register, run; keymaps: bind
- [ ] Events: document open / change / save, mode change, selection change
- [ ] UI: picker, popup, prompt, menu, notification, described declaratively
- [ ] Jobs: spawn a process, timers, async callbacks on the main thread
- [ ] Settings: declare plugin options in `config.toml`
- [ ] Language servers: requests and notifications *(later)*
- [ ] API versioning

---

## 15. Command line and session

Package: `app/`. Needs: Documents.

- [x] `--help`, `--version`, `--health`, `--startup-time`
- [x] Open one file
- [x] Several files, `file:line:column`, `+line`, `--`
- [x] Open in splits (`--vsplit`, `--hsplit`)
- [x] Read from standard input (not yet checked in a real terminal)
- [x] `--config`
- [ ] `--log`, verbosity
- [x] UTF-8 arguments on Windows
- [x] `:quit` refuses with unsaved changes; `:quit!` does not
- [ ] Write-all, quit-all
- [ ] Crash handling: restore the terminal, write a log, preserve unsaved
      text where possible
- [ ] Session restore, swap files *(later)*
- [ ] Built-in tutor *(later)*

---

## 16. Quality and release

Cross-cutting. Needs: grows with everything else.

**Testing**
- [x] Unit test runner, structural-rules check
- [x] Headless editor harness: feed keys, assert on text, selections and the
      cell grid
- [ ] Property tests for transactions (compose, invert, map)
- [ ] Fuzz targets for every parser (`fuzz/`): key input, TOML, JSON-RPC
      framing, UTF-8, snippets

**Performance**
- [x] Startup benchmark against the floor, micro-benchmarks, results log
- [ ] Rope and transaction benchmarks on large files
- [ ] Torture files, each a benchmark and a test that the UI stays
      responsive: a 10 MB single-line JSON file, a 1 GB log, a file of very
      long lines with wide characters, a deeply nested file, a file with
      100,000 selections
- [ ] Frame-time benchmark through the headless harness
- [x] Startup benchmark with a configuration of ordinary size
- [ ] Startup benchmark with a realistic plugin set

**Tooling**
- [x] Strict warnings on GCC, Clang, MSVC; analyzer presets; sanitizer preset
- [ ] clang-tidy and clang-format verified once LLVM is installed
- [x] Run the test suite on Linux (through WSL: `tools/linux_check.sh`),
      plain and with AddressSanitizer and UBSan
- [ ] Run the test suite on macOS (today it is compile-checked)
- [ ] Continuous integration: Windows, Linux, macOS; all presets *(later)*
- [ ] Third-party licence inventory

**Release**
- [ ] Choose the licence
- [ ] Packaging per platform, static binaries
- [ ] User documentation: keymap reference, configuration, plugin API

---

## Helix keymap parity

The default keymap is laid out as Helix's. This is what stands behind it.

**Working:** `h j k l` and arrows; `w b e W B E`; `f t F T` and `A-.`;
`G`, `home`, `end`, `pageup`, `pagedown`, `C-b C-f C-u C-d`; `g` followed by
`g e h l s t c b j k |`; `m m`; `z` followed by `z c t b j k` and the paging
keys; `; A-; A-: , A-, ( ) % x X A-x A-s A-minus _ C A-C v`; `i a I A o O`;
`d A-d c A-c r R ~` and backtick, `A-`backtick; `> < J`; `y p P`;
`u U A-u A-U`; `/ ? n N * A-*`; `s S K A-K`; `"` and a register name;
`space y Y p P R`; `g n p a`; `C-o C-i C-s`; `Q q .`; `space f F b`; `:` with `:w :q :q! :wq :x :wa :qa :wqa`,
`:o :new :bn :bp :bc :bc! :bco :g :earlier :later :set :get :toggle
:config-open :indent-style :lang :cd :pwd :sort :rsort :reflow :reg`;
`& A-_ A-( A-) A-J`; `C-a C-x`; `] p`, `[ p`, `] space`, `[ space`;
`g f`, `g .`, `z m`; `space j ' ?`; `C-c`, `space c C A-c`; in insert mode `C-r`, `backspace C-h
del C-d C-w A-backspace A-d A-del C-u C-k enter C-j tab C-s` and the
movement keys.

**Bound to "not implemented yet"**, grouped by what they wait for:

- [x] Selection shaping: `& A-_ A-( A-) A-J`
- [x] Increment and decrement: `C-a C-x`
- [ ] Shell: `| A-| ! A-! $`
- [x] Text objects under `m a` and `m i`: words, paragraphs, pairs of
      brackets and quotes, the nearest pair; and from the syntax tree
      `f t a c T`, with `]` / `[` to move between those
- [x] Surround: `m s`, `m r`, `m d`
- [ ] Pairs found from the syntax tree, so that brackets and quotes in
      strings and comments are not counted
- [x] Language server: `g d D y r i`, `space d`, `] d D` and `[ d D`
- [ ] Language server: `=`, `space k s S D r a h`,
      insert-mode `C-x`
- [x] Files and pickers: `g f .`, `space j ' ?`
- [ ] `g m`
- [x] Comments: `C-c`, `space c C A-c`
- [ ] Windows: `C-w`, `space w`
- [ ] Version control: `] g G`, `[ g G`, `space g`
- [x] Paragraphs and blank lines: `] p`, `[ p`, `] space`, `[ space`
- [x] `z m`
- [ ] The rest: `g w`, sticky view mode `Z`, debugging `space G`

**Known differences in behaviour** for keys that do work:

- `t` and `T` pressed again from next to their target do not move on to the
  following occurrence.
- `A-i` goes to the first node inside the selection; it does not step
  back through the selections `A-o` grew from.
- `A-n` and `A-p` go by named nodes: punctuation and keywords are not
  stopped at.
- `m m` matches brackets by counting characters, not by the syntax tree, so
  a bracket inside a string or comment is counted.
- `>` indents with a tab; there is no per-language indentation yet.
- `C` copies the selection to the next line that can hold it; a count is
  ignored.
- With no trailing line break, the cursor can sit past the last character.
- `esc` in normal mode drops the selection, shrinking each one to its
  cursor (as `;` does). This is deliberate: Helix leaves the selection
  alone. Several cursors stay several cursors; `,` reduces them to one.

## A first vertical slice

One possible path to something you can type into, touching each layer once.
**Done:** all eight steps are complete. `celix file` opens a file, edits it
with multiple selections and undo, saves it and quits, and the same editor
runs headless under test.

1. Foundation: pool, growable array, UTF-8, graphemes
2. Text core: rope, selection, transaction, basic motions
3. Event loop: libuv, main loop
4. Terminal: raw mode, key parser, cell grid, diffed output
5. Rendering: one view, line numbers, cursor
6. Editing model: command registry, keymap trie, normal and insert mode
7. Documents: open and save a file
8. Quality: headless harness, so everything after this is tested end to end

After that, the categories are largely independent and can be taken in any
order.
