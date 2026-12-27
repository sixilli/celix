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
- [x] Arena statistics in `--health` or a debug command (peak use per arena)

**Containers** (arena-backed, generic, one implementation each)
- [x] Growable array
- [x] Hash map
- [x] String interning table (`StrId`)
- [x] Small bitset

**Strings and text primitives**
- [x] `Str`, copy, concatenate, C-string conversion
- [x] Path join, PATH-list iteration
- [x] String builder (`StrBuf`) with formatted append
- [x] Str search, trim, prefix / suffix, case-insensitive compare
- [x] Str split
- [x] Number parsing and formatting
- [x] Path: normalise, basename / dirname / extension, relative-to, `~` expansion
- [x] UTF-8 decode, encode, validate
- [x] Graphemes and display width (vendors utf8proc)

**Diagnostics**
- [x] `Status`, `Err`, `TRY`, `ASSERT`
- [x] Startup trace, Tracy zones
- [x] Log (levels, to a file, never to the terminal the editor is drawing on)

---

## 2. Text core

Package: `core/`. Pure logic, no I/O. Needs: Foundation (pool, UTF-8,
graphemes). This is the heart of the editor and everything else depends on it.

**Buffer**
- [x] Rope with immutable, shared, reference-counted nodes: build from
      bytes (streaming builder), insert, delete, iterate chunks
- [x] Snapshots: a consistent version readable from another thread
- [x] Line index: byte offset to line and back, line count
- [x] Rope: sub-range as a rope (slice), concatenate two ropes
- [x] Rope: grapheme-aware movement across chunk boundaries (`core/text`)
- [x] Rope: edit the leaf in place when nothing else shares the path
      (insert is ~1 to 4 microseconds today; this would cut it several-fold)
- [x] Position conversions: byte to line, display column and back
- [x] Position conversions: UTF-16 column (for LSP)
- [x] Column lookups that do not scan from the start of the line (needed
      for very long lines; today they cost time proportional to the column)
      (a point every 4 KB of the line asked about last, beside the document;
      under soft wrap a line over 32 KB has a row forced to start every
      32 KB, so a frame no longer walks it; the status line's column
      number still walks a 10 MB line once, 6 to 13 ms)
- [x] Line-ending handling (LF, CRLF) as a property of the document

**Selections**
- [x] Range (anchor, head) and its invariants
- [x] Selection: ordered set of ranges with a primary; merge overlaps
- [x] Grapheme-aware cursor semantics (the cursor is a one-wide range)

**Transactions**
- [x] Change set: retain / delete / insert, built from a list of edits
- [x] Apply to a rope
- [x] Compose two change sets
- [x] Invert (for undo)
- [x] Map a position or selection through a change set
- [x] Transaction: change set plus resulting selection
- [x] Apply many edits in one pass over the rope (today each step is a
      separate rope edit; matters for thousands of selections)

**History**
- [x] Undo tree of revisions
- [x] Undo, redo (redo follows the branch last visited)
- [x] Earlier / later by count and by time, across branches
- [x] Commit points (what groups into one undo step; an editor-level policy)
- [x] A memory limit on the history (1 GB a document); the oldest revisions
      are dropped past it
- [x] Configurable memory limit
- [x] Spill old revisions to an append-only log on disk; the same log gives
      persistent undo (`undo-file`, done 2026-12-12)
- [x] Crash recovery from the undo log: a prompt to replay what was
      flushed after the last save, `fsync`, a lock against two sessions
      on one file (done 2026-12-13; where the dead session's history
      stood is not recorded, so a replay goes to its newest revision)

**Motions and text objects** (pure functions: text and range in, range out)
- [x] Character, line (with a sticky goal column), word and WORD motions
- [x] Line start / end, first non-blank
- [x] Sub-word motions (camelCase, snake_case parts)
- [x] Find / till character, repeat
- [x] Paragraph motions (`] p`, `[ p`)
- [x] Matching bracket
- [x] Text objects: word, paragraph, pairs, quotes
- [x] Surround: add, replace, delete

**Text operations** (pure)
- [x] A new line keeps the indentation of the one it came from, and goes
      one level deeper after an opening bracket; an `indent` setting (a tab
      or a number of spaces)
- [x] Indentation detected from the file (`:indent-style` overrides it for
      a buffer)
- [x] Indentation set per language
- [x] Toggle line and block comments, with the tokens from
      `languages.toml`
- [x] Join lines, change case, indent and unindent
- [x] Increment / decrement numbers (decimal, hex, binary, octal)
- [x] Increment / decrement dates
- [x] Auto-pairs (`auto-pairs`, on by default)
- [x] Auto-pairs per language
- [x] Regex matching (`core/regex`, on PCRE2 with its JIT), with a bound on
      the work one search may do
- [x] Regex matching straight over rope chunks, without copying the
      document out first
      (patterns with `\G` or a `(*VERB)` still copy)

---

## 3. Editing model

Package: `editor/`. Needs: Text core. Turns key presses into transactions.

**Commands**
- [x] Command registry: name, function, doc string, one table
- [x] Command context (editor, view, document, count, register, scratch)
- [x] Command line and typed commands: `:write [file]`, `:quit`, `:quit!`,
      `:write-quit`, with their short forms
- [x] Typed commands: `:<number>`, `:goto`, `:buffer-close-others`,
      `:earlier`, `:later`; `~` in the paths given to `:open` and `:write`
- [x] Typed commands: completion of names and file paths on `tab`,
      history, the doc string shown while typing; `:set`, `:get`,
      `:toggle`, `:config-open`, `:indent-style`, `:set-language`, `:cd`,
      `:pwd`, `:sort`, `:rsort`, `:reflow`, `:reg`, `:bc name`
- [ ] Typed commands: the rest of the set (`:line-ending` and others)
      (left: `tutor`, `lsp-workspace-command`, `debug-*`)
      (`lsp-workspace-command` done 2026-12-12)

**Keymaps and modes** (rebinding is a first-class feature; see README)
- [x] Key notation: parse and print (`C-x`, `A-left`, `space`, ...), pure
- [x] Keymap trie, pending-key state, timeout-free which-key behaviour
- [x] Default keymap as a data table in the same form as user config; no
      hard-coded keys anywhere else
- [x] Binding targets: command, typed command with arguments, command
      list, nested keymap (custom minor mode)
- [x] Binding targets: raw-key macro
- [x] Binding targets: a command registered at run time
- [x] Merge user bindings over defaults key by key; unbinding (`no_op`)
- [x] Per-context keymaps for UI components: prompt, picker
- [x] Per-context keymaps for the menu, popup, snippet and shell
- [x] Diagnostics: unknown command, malformed key, wrong kind of value,
      sequence too long
- [x] Diagnostics: a binding of the user's own shadowed by another
- [x] Diagnostics: key the terminal cannot distinguish
- [x] Reload from config (`:config-reload`)
- [x] Run-time `:bind` / `:unbind`
- [x] Generated keymap reference from the live keymap
- [x] Modes: normal, insert, select
- [x] Goto minor mode (`g` prefix: line start / end, first non-blank, first
      and last line)
- [x] Minor modes: match, view, window, space
- [x] Counts
- [x] Sticky modes (`Z`; `sticky_prefix` for any prefix)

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
- [x] A history of yanks
- [x] Repeat last insert (`.`); repeat last find (`A-.`)
- [x] Macros: record and replay, kept as text in a register
- [x] Macros and repeat: carry pasted text; let a macro replay another
      (needs a guard against one that replays itself)
- [x] Shell integration: pipe, filter, insert output, keep by exit status

**Navigation state**
- [x] Jump list: record on search, go-to-line and buffer changes; `C-o`,
      `C-i`, `C-s`
- [x] Jump list: a picker for it (`space j`)
- [x] Jump list: carry positions through later edits
- [x] Marks *(later)*

---

## 4. Documents and files

Package: `editor/`, with pure parts in `core/`. Needs: Text core, Event loop.

**Loading**
- [x] Read a file into a rope (blocking; fine for ordinary files)
- [x] Read large files without blocking the UI
      (8 MB and over: read by background jobs, 4 MB a step)
- [x] Detect line endings (kept per document, `:line-ending`) and binary
      files
- [x] Detect a BOM (UTF-8; kept on save, `:bom`)
- [x] Encoding detection and conversion for non-UTF-8 files (UTF-16 and
      legacy code pages are common on Windows)
- [x] Very large files: progressive load, bounded memory
      (`file:line` on such a file lands at its start; no edits or saves until
      it has all arrived)

**Saving**
- [x] Atomic write (temporary file and rename)
- [x] Preserve permissions and ownership across the rename; fallback when
      the rename is refused because another process has the file open
      (Windows)
- [x] Final-newline and trailing-whitespace options
- [x] Format on save (see Language servers)
- [x] Auto-save *(later)*
- [x] Read-only files refused with a clear error; `:w!` writes anyway
- [x] Write through symlinks

**Document state**
- [x] Document struct: rope, history, selections per view, path, language,
      modified flag, version counter
- [x] Buffer list and scratch buffers: `:open`, `:new`, `:buffer-next`,
      `:buffer-previous`, `:buffer-close`, `:write-all`, `:quit-all`;
      several files on the command line
- [x] File identity: one buffer per file however the path is spelled (asked
      of the file system, so case, links and relative paths are all covered)
- [x] Read-only buffers
- [x] Open the files named on the command line after the first frame,
      except the one shown (each costs about 0.3 ms before it today)
- [x] Change on disk noticed when saving (`:w!` writes over it); `:reload`
- [x] Detect change on disk without saving: reload if unmodified
      (`auto-reload`), otherwise a message and a mark
- [x] Change on disk: watch the file instead of asking on focus
- [x] Language detection: file name, extension, shebang
- [x] Indentation detection (tabs versus spaces, width)
- [x] `.editorconfig` support

**Workspace**
- [x] Workspace root detection (VCS directory, marker files)
- [x] Recent files *(later)*

---

## 5. Event loop and platform

Package: `platform/` (vendors libuv). Needs: Foundation.

**Loop**
- [x] libuv integrated and built from source; status translation in one place
- [x] Loop wrapper: run, stop, timers, deferred calls
- [x] Startup: libuv's one-time setup on a helper thread, its DLLs
      delay-loaded, first frame before the loop exists
- [x] Main loop: input, redraw scheduling, idle work
- [x] Deferred work after first frame (health probe, plugin load)
      (the health probe; plugin load belongs to the plugin work)
- [x] Test that fails if the MSVC release executable gains a load-time DLL

**Jobs**
- [x] Worker-pool jobs with results delivered on the main thread
- [x] Cancelling a job; jobs cancelled and waited for at shutdown
- [ ] Context (`Ctx`): label, start time, deadline, parent; cancelling
      releases owned processes, timers, requests and arena
- [x] Watchdog thread: detect a stalled main loop and log the current context
      (logs the stall and its end; there is no context to name yet)
- [x] Child processes: spawn with an argument list, output streamed from
      both pipes, exit status, kill; killed at shutdown
- [x] Input to a child process
- [x] The editor asks for a frame when background work changes something
- [x] ThreadSanitizer run of the tests on Linux (`linux_check.sh tsan`)
- [x] Killing a child ends everything it started (job object on Windows,
      process group elsewhere)
- [x] The same for every child at an orderly shutdown
- [x] Children ended when the editor itself dies: Windows does this
      already (libuv keeps them in a job that goes with the process);
      elsewhere they are left running
      (POSIX: on a crash or an orderly end; not when the editor is killed
      outright with SIGKILL)
- [x] Executable lookup honouring `PATHEXT`; safe launching of `.cmd` /
      `.bat` shims on Windows

**System services**
- [x] File system: read, write, replace, remove, identity; list, create and
      remove directories
- [x] File system: stat (size, times), rename
- [x] File system: recursive create
- [x] File watching
- [x] Clipboard: the Windows API; `pbcopy` on macOS (unverified); helper
      programs on Linux (`wl-clipboard`, `xclip`, `xsel`; verified with `xsel`)
- [x] Clipboard: OSC 52 for remote sessions (yank only; not yet checked in
      a real terminal)
- [x] Clipboard: Windows clipboard from inside WSL; line-ending conversion
      to match the document
- [x] Suspend / resume (`C-z`; not yet checked in a real terminal)
- [x] Signals and console events: resize, terminate
      (Windows log-off and shutdown restore the terminal but write no
      recovery files)
- [x] Standard directories per OS (config, data, cache, log)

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
- [x] Capability detection: turn the replies (and the environment) into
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
- [x] Replies that arrive as strings (DCS, OSC), should a query need them

**Verification** (input on Windows is the riskiest part; check it early)
- [x] `key_probe`: a tool that shows the bytes each key sends and how they
      are parsed
- [x] Smoke-tested through a pseudo-console (winpty) with scripted input
- [ ] Manual matrix with `key_probe`: Windows Terminal first, then legacy
      console, SSH, tmux
- [ ] Emulator check: feed emitted bytes to a terminal emulator library
      (candidate: libghostty-vt, test-only) and compare its screen with the
      intended cell grid
- [x] Tests against real pseudo-terminals, including ConPTY (exact bytes
      and terminal modes on POSIX; under ConPTY what appears, the exit
      status and the files left)

**Output**
- [x] Cell grid: grapheme, foreground, background, attributes
- [x] Diff against the previous frame; only changed cells are sent
- [x] Colours: true colour, 256, 16, none, with downgrade
- [x] Bold, dim, italic, underline, reverse, strike
- [x] Underline styles (curly, dotted) and underline colour
- [x] Cursor shape and visibility
- [x] Synchronised output brackets
- [x] Enter / leave sequences: alternate screen, paste, focus, mouse,
      keyboard protocol
- [x] Cheaper output for long blank runs (erase to end of line)
- [x] One write per frame to the real terminal
- [x] Wide and zero-width characters
- [x] Ambiguous-width setting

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
- [x] Style spans from several sources merged per line (syntax, selection,
      diagnostics, search matches)
- [x] Selections and cursors, primary distinguished
- [x] Cursor line (`cursorline`), rulers (`rulers`)
- [x] Cursor column
- [x] Whitespace rendering, tab expansion
- [x] Indent guides (`indent-guides`); visible whitespace (`whitespace`)
- [x] Matching-bracket highlight
- [x] Virtual text inside a line (`core/virtual_text`), used by inlay hints
- [x] Virtual text: inline diagnostics, end-of-line annotations

**Chrome**
- [x] Gutter: absolute line numbers
- [x] Line numbers: absolute, relative, or both (`line-number`)
- [x] Gutters: diff
- [x] Gutters: spacer, and which are shown
- [x] Status line: mode, file, modified, pending keys, language,
      position and line count; the path gives way when the row is short
- [x] Status line with configurable segments
- [x] Buffer line (`bufferline`); a click on a name shows that buffer

**Themes**
- [x] Theme model: scope names to styles, set from `[theme]` in the
      configuration file; colours by name, number or RGB; modifiers
- [x] Palette
- [x] Theme files, choosing one by name, a theme that builds on another
- [x] Finer scopes than the fixed set, with fallback along dotted names
      in the theme (today the fallback is in the query, to a fixed set)
- [x] Built-in themes compiled in: One Dark (the default) and one that
      keeps to the terminal's own colours; `inherits` chooses
- [x] A light built-in theme (`paper`)
- [x] Choosing the theme by the terminal's background
- [x] UI element styles there are today (text, background, selection,
      cursors, line numbers, status line, messages, picker)
- [x] UI element styles for the popup, menu, info box, buffer line and
      diagnostics
- [x] Underline styles and colours

---

## 8. UI components

Package: `ui/` (new, above `editor/` rendering primitives). Needs: Rendering,
Editing model. These are the fixed building blocks that both built-in features
and Lua plugins use; each has one implementation and a declarative
description.

**Framework**
- [x] Compositor: layer stack, focus, event routing, redraw requests
      (one table of layers in `editor.c`; the picker and the command line
      draw as layers and take keys as modes)
- [x] Layout: split tree (horizontal / vertical), focus, close
- [x] Layout: swap; a file opened in a new window
- [x] Layout: resize
- [x] Shared one-line input (`core/line_edit`) for the command line and
      the picker's query: a cursor, the editing keys, long lines scrolled
- [x] Shared one-line input: history, `C-r` and a register, completion
      on the command line

**Components**
- [x] Prompt / command line
- [x] Picker: fuzzy filter over several words, scrolling list, matched
      letters picked out, its own keymap
- [x] Picker: matching put off until the list is next needed, and narrowed
      from the previous matches when the query only grew
- [x] Picker: preview pane, items arriving while it is open, open in a
      split
- [x] Picker: columns, multi-select
- [x] Popup at the cursor, with scrolling and markdown-ish text
- [x] Popup: centred
- [x] Menu (completion style), with detail pane
- [x] Info box (which-key hints for pending keys), shown at once or after
      a configured delay, or not at all
- [x] Status messages, the last 64 kept (`:messages`)
- [x] Notifications
- [x] Confirm / choice dialog
- [x] Panel: persistent side or bottom region *(later)*
      (a side region, used by the file explorer)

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
- [x] Language injections (nested languages), layered trees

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
- [x] The grammars beyond C seen to load, and their queries checked
      (on Windows; a sample of each parsed and coloured)
- [x] The same on Linux and macOS
      (Windows and Linux: all 18 built and passed; macOS compile-checked
      for x86-64 and ARM64 and runs in CI)
- [x] Grammars with a C++ part; several installs side by side
- [x] Prebuilt grammars per platform in release packages
- [x] Language registry: `languages.toml` in the runtime directories,
      with name, file types, and the grammar's repository and commit;
      the user's own file laid over the one celix comes with
- [x] Language registry: comment tokens
- [x] Language registry: indent settings; detection by file name and
      shebang line

**Queries**
- [x] Highlights, mapped to theme scopes; `#eq?`, `#match?`, `#any-of?`
- [x] Highlight queries vendored from nvim-treesitter, with the grammars
      pinned to the commits they are written for; `; inherits:` in query
      files; `#lua-match?` as a Lua pattern, `#contains?`,
      `#has-parent?`, `#has-ancestor?`; `#set! priority`; `@none`
- [x] Styles for `markup.*` in the built-in themes
- [x] Markdown, by its blocks, and what is inside a line as a layer
      (`markdown_inline`)
- [x] Compile a language's queries on a worker: tree-sitter takes 10 to
      30 ms over one of nvim-treesitter's, on the main thread, the first
      time a file of the language is opened (`bench/results.md`,
      2026-12-10)
      (done where there is an event loop; a file named on the command line
      still waits for its language on the first frame)
- [ ] TODO: languages celix does not come with (the obscure, and a
      user's own). It works by hand today: a section in the user's
      `languages.toml`, `celix --grammar install <name>`, and the
      grammar's own `queries/highlights.scm`. Still to do:
  - [x] a page in `docs/` that walks through it, with what a query may
        use (names, conditions, `; inherits:`) and how to check one
        (`celix --health`)
  - [x] fetch the query with the grammar: nvim-treesitter has queries
        for some three hundred languages, each pinned to a commit of its
        grammar, so `:grammar-install <name>` for a language not on the
        list could take both from there (its `parsers.lua` and
        `runtime/queries/<name>/`), at a pinned commit of nvim-treesitter
  - [x] `queries = { source, rev, path }` in `languages.toml`, for a
        query kept somewhere other than the grammar's repository
  - [x] a grammar built somewhere else: `path = "/my/grammar"` with no
        `source`, for one being written
  - [x] say so when a user's query file hides the one celix comes with
        and the grammar has moved on since
- [x] Highlight colours from the configuration file's `[theme]`
- [x] Highlights of the visible lines kept between frames when neither the
      tree nor the view has changed
- [x] Text objects (function, class, parameter, comment, test), with a
      query for C written here
- [x] Text-object queries for Go, Java, JavaScript, Lua, Python, Rust,
      TypeScript and Zig
- [x] Text-object queries for the rest
- [x] Indentation
- [x] Locals (scopes, definitions, references)
- [x] Query sources tracked with their licences (not Helix's query files)

**Features on top**
- [x] Syntax-aware selection: expand, shrink, next / previous sibling,
      all siblings, all children, parent's start and end
- [x] Shrink retracing the selections that expand grew from
- [x] Syntax-aware motions (next and previous function, type,
      parameter, comment, test)
- [x] Rainbow brackets *(later)*

---

## 10. Language servers

Package: `lsp/` (new; vendors yyjson). Needs: Jobs and child processes,
Documents, UI components (popup, menu, picker).

**Client**
- [x] JSON-RPC framing and message parsing into a per-message arena (pure)
- [x] Server lifecycle: spawn, initialise, shutdown, restart (`:lsp-restart`),
      crash reported with the server's last words
- [x] Automatic restart after a crash
- [x] Capability negotiation, UTF-8 position encoding with UTF-16 fallback
- [x] Document sync: open, incremental change, save, close
- [x] Server per language and workspace, named in `languages.toml`;
      `celix --health` says which are installed
- [x] Settings for servers (initialisation options, `workspace/configuration`)
- [x] Language ids that differ from the language's name (`shellscript`,
      `typescriptreact`)
- [x] Several servers per language
- [x] Request cancellation, timeouts, progress reporting; restart after a
      crash; `:lsp-log`

**Features**
- [x] Diagnostics: gutter, underline, status-line counts, message at the
      cursor, `] d` `[ d` `] D` `[ D`, picker (`space d`)
- [x] Diagnostics: the server's code, tags, a picker over every open file
      (`space D`)
- [x] Diagnostics: inline text (`inline-diagnostics`), related places
      (`space d r`)
- [x] Diagnostics: for the whole workspace
- [x] Completion, with resolve, documentation and auto-import edits (`C-x`,
      and as you type)
- [x] Hover (`space k`)
- [x] Signature help (`A-s`, and on the server's trigger characters)
- [x] Go to definition (`g d`)
- [x] Go to declaration, type definition, implementation, references
      (`g D`, `g y`, `g i`, `g r`)
- [x] Document and workspace symbols (`space s`, `space S`)
- [x] Rename (`space r`), workspace edits (multi-file)
- [x] Code actions (`space a`)
- [x] Formatting (`:format`)
- [x] Format on save
- [x] Range formatting (`=`)
- [x] Document highlight (`space h`)
- [x] Inlay hints
- [x] Snippets: parsed, put in with the cursor at the first tab stop
- [x] Snippets: moving between tab stops
- [x] Code lens, call hierarchy, semantic tokens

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
- [x] Settings: smart case on or off, wrap-around on or off
- [x] Highlight every match on screen

**Fuzzy matching**
- [x] Fuzzy scorer (pure), with match positions for highlighting
- [x] Incremental filtering of large lists off the main thread (50,000
      items take 5 ms a key today, on the main thread)
      (a worker from 10,000 items; reopening the last picker still filters
      on the main thread)

**Across files**
- [x] File walker honouring `.gitignore`, `.ignore` and hidden-file rules
      (glob matching and the ignore rules are pure, in `core/`)
- [x] File picker, from the current directory
- [x] File walker: the user's global ignore file, `.git/info/exclude` and
      the ignore files above the root; an option to show hidden files
- [x] File picker fills as the walk goes on
- [x] File walker: with no limit; `core.excludesFile`
- [x] Workspace root detection, so that `space f` starts from the project
      and `space F` from the current directory
- [x] Global search through ripgrep, streamed into a picker (`space /`)
- [x] Global search reads PCRE2 patterns when ripgrep's own engine cannot
- [x] Global search: from the project or the current directory, literal
      (`-F`) and by glob (`-g`)
- [x] Global search: a preview of the match
- [x] Workspace root: the nearest directory up with a version-control
      or `.celix` marker; `space f` lists from it, `space F` from the
      current directory
- [x] File picker: the walk on a worker thread, cancellable, up to
      200,000 files
- [x] Picker: matching in pieces of a few milliseconds between frames,
      dropped when the query changes; long lists sorted only at the top
- [x] File picker: files shown as they are found
- [x] "ripgrep is not installed" popup driven by the health struct

**Pickers built on the above**
- [x] Buffers
- [x] Jump list (`space j`), commands (`space ?`), the last picker again
      (`space '`)
- [x] Registers
- [x] Symbols and diagnostics (with Language servers)
- [x] Changed files (with Version control)
- [x] File explorer *(later)*
      (no recursive delete, no refresh on changes from outside, no mouse)

---

## 12. Version control

Package: `vcs/` (new). Needs: Child processes, Documents, Rendering (gutter).

- [x] Line diff (in-house, `core/diff`), run off the main thread
- [x] Base revision of a file through `git`, refreshed on change
- [x] Diff gutter
- [x] Next / previous / first / last hunk, selecting it
- [x] Reset hunk; the base refreshed when HEAD moves outside the editor
- [x] Branch name in the status line
- [x] Changed-files picker
- [x] Blame of the cursor's line

---

## 13. Configuration

Packages: `core/` for parsing, `editor/` for applying. Needs: Foundation.

**File**
- [x] TOML parser: tomlc17, vendored
- [x] Locate `config.toml`: per-OS user directory, or `--config`
- [x] Workspace override
- [x] Errors with line and key; what is right still applies; never blocks
      startup; `celix --health` lists every problem

**Schema**
- [x] One table describing every setting (integers with a range, so far)
- [x] Setting types beyond integers (booleans, choices, lists, text); more
      settings than `tab-width`
- [x] Documentation strings in the schema table
- [x] Keymaps per mode: rebinding, unbinding, sequences of any depth
      (see Editing model, Keymaps)
- [x] Keymaps per UI context
- [x] The theme, in `[theme]` of the configuration file
- [x] Theme selection by name, from theme files
- [x] Language and language-server settings
- [x] No `[plugins]` section: `config.toml` never mentions a plugin
      (section 14)

**Runtime**
- [x] `:set`, `:get`, `:toggle` for a session
- [x] `:config-reload`
- [x] `:config-open`
- [x] Generated settings reference from the schema table

---

## 14. Lua plugins

Package: `plugin/` (new; vendors Lua). Needs: Configuration, Editing model,
UI components. The design, with its reasons and the tasks in build order
(PL1 to PL5), is in `agents/PLUGINS.md`; what the maintainer decided there
is what this section lists. In short: plugins are fully trusted Lua, listed
in the files of a `plugins/` directory beside `config.toml` (which never
mentions a plugin), run after the first frame, and with no such directory
no interpreter is started.

**Groundwork that is useful without Lua** (PL1)
- [x] Run-time command registry: commands added after startup, seen by the
      keymaps, the palette and which-key (`command_register`; also what
      "Binding targets: plugin command" of section 3 needs)
- [x] Names for groups of keys, shown by which-key (`"+name"` in the
      configuration)
- [x] A description on a binding, shown by which-key in place of the
      command's (`"+desc"`)
- [x] Marks: ranges per buffer and namespace that move with the text, drawn
      as a styled range, a gutter sign, text at the line's end, or text
      over characters (`core/decoration`). Diagnostics keep their own
      store: they need a payload and drawing rules the marks do not have. Marks that change line
      layout (text between characters, lines between lines) come later,
      with soft wrap
- [x] Status segments that code sets by name (`editor/segments`)
- [x] A top line that code sets (`editor/topline`)
- [x] Panels docked to a side or the bottom (`editor/panel`)
- [x] Input to a child process

**Runtime** (PL2)
- [x] Lua 5.4 built in with its own allocator and a memory cap
- [x] Discovery from the `plugins/` directory: every `.lua` file in name
      order, each returning one entry or a list; an entry names a plugin,
      its options, its keys and when it loads (a command, a key, a file
      type, an event); its code is loaded at first use (the `event`
      trigger waits for events, PL3: until then it loads at once)
- [x] Error isolation: a failing plugin is reported and disabled, nothing else
- [x] Runs on the main thread; async work as coroutines over the event loop
- [x] Every entry into plugin code runs under `lua_pcall` and a context
      naming the plugin and entry point (`InterpCall`; the general `Ctx`
      of section 5 is not built)
- [x] Instruction-count hook: enforce the context's time allowance and
      Ctrl-C; capture a Lua stack trace; unwind the call
- [x] Soft limit (warn and log once) and hard limit (interrupt), configurable
- [x] Task list command: suspended coroutines, what each awaits, for how
      long, and its stack
- [x] Freeze report: plugin, entry point, API call in progress, elapsed
      time, stack trace; written to the log and shown as a notification
- [x] A plugin log, and `:plugin-log`
- [x] The standard library: all of `io` and `os` (plugins are fully
      trusted, as in Neovim; decided, nothing to restrict)

**API** (one stable, documented surface; generated reference) (PL3 to PL5)
- [x] Commands (typed after `:` too), keys and named groups of keys; a
      plugin may replace a built-in command or key (named in `--health`),
      not the built-in interface parts
- [x] Buffers: read, edit by one transaction, selections, open, new, save, close
- [x] Events, first set: buffer opened, saved, closed; file type; mode
- [x] Events, the rest: changed (once a frame, with the ranges),
      selection, focus, language server attached, diagnostics changed,
      before quit
- [x] Marks and status segments from Lua
- [x] Timers, processes, the file system, JSON, regex, the clipboard and
      registers; coroutines that wait on a process, a timer or a request
- [x] Windows, immediate mode: a float or a panel whose draw function
      places widgets (text, list, tree, input, columns, table, separator,
      progress) that the editor lays out, clips and styles; a list calls
      only for the rows on screen; keys are named actions with default
      keys, a keymap per window
- [x] The built-in parts whole: pick, prompt, notify, menu
- [x] Options a plugin declares, set in its entry's `opts`; a wrong one is
      reported with the file and the name
- [x] Language servers: requests, and diagnostics as a named source
- [x] Syntax: the node at a position, a query over a range
- [x] `:plugin-install` and `celix --plugin install`: a git address and an
      exact commit per plugin; nothing is fetched unasked
- [x] An API version from the first release; a plugin says which it was
      written for, and `--health` names any written for another

**Proofs** (kept in `examples/`, each a test of the API)
- [x] todo-comments and gitsigns (after PL3)
- [x] A file tree and a trouble-style list (after PL4)
- [x] A formatter-and-linter plugin, flash, a session plugin (after PL5)

**Out, at least at first:** an embedded terminal; replacing the message
line or the command line; a remote interface; plugins off the main thread.

---

## 15. Command line and session

Package: `app/`. Needs: Documents.

- [x] `--help`, `--version`, `--health`, `--startup-time`
- [x] Open one file
- [x] Several files, `file:line:column`, `+line`, `--`
- [x] Open in splits (`--vsplit`, `--hsplit`)
- [x] Read from standard input (not yet checked in a real terminal)
- [x] `--config`
- [x] `--log`, verbosity
- [x] UTF-8 arguments on Windows
- [x] `:quit` refuses with unsaved changes; `:quit!` does not
- [x] Write-all, quit-all
- [x] Crash handling: restore the terminal, write a log, preserve unsaved
      text where possible
      (recovery files on a request to end and on a failed assertion; a
      memory fault writes the log line only)
- [ ] Session restore, swap files *(later)*
- [ ] Built-in tutor *(later)*

---

## 16. Quality and release

Cross-cutting. Needs: grows with everything else.

**Testing**
- [x] Unit test runner, structural-rules check
- [x] Headless editor harness: feed keys, assert on text, selections and the
      cell grid
- [x] Property tests for transactions (compose, invert, map)
- [x] Fuzz targets for every parser (`fuzz/`): key input, TOML, JSON-RPC
      framing, UTF-8, snippets
      (written; the `fuzz` preset needs clang and has not been run)

**Performance**
- [x] Startup benchmark against the floor, micro-benchmarks, results log
- [x] Rope benchmarks on a 4 MiB text
- [x] Transaction benchmarks on large files
- [x] Torture files, each a benchmark and a test that the UI stays
      responsive: a 10 MB single-line JSON file, a 1 GB log, a file of very
      long lines with wide characters, a deeply nested file, a file with
      100,000 selections
      (all but the 1 GB log)
      (the 1 GB log row runs when `CELIX_BENCH_HUGE` is set)
- [x] Frame-time benchmark through the headless harness
- [x] Startup benchmark with a configuration of ordinary size
- [x] Startup benchmark with a realistic plugin set

**Tooling**
- [x] Strict warnings on GCC, Clang, MSVC; analyzer presets; sanitizer preset
- [x] clang-tidy clean for the whole tree (LLVM 23 in WSL, 2026-12-27), with
      GCC's and MSVC's analyzers
- [ ] clang-format verified
- [x] Run the test suite on Linux (through WSL: `tools/linux_check.sh`),
      plain and with AddressSanitizer, UBSan and ThreadSanitizer
- [ ] Run the test suite on macOS (today it is compile-checked)
- [ ] Continuous integration: Windows, Linux, macOS; all presets (the
      workflow is written, `.github/workflows/ci.yml`; it has not run)
- [x] Third-party licence inventory

**Release**
- [x] Choose the licence (Apache-2.0)
- [x] Install and a release archive per platform (`cmake --install`, the
      `package` target; Windows and Linux tried, macOS left to CI)
- [x] Prebuilt grammars in the archives; a lower glibc floor than 2.34
      (`package-grammars` stages all 18 grammars + licences; Linux
      release archives target `glibc 2.28` via `tools/linux_glibc_cc.sh`)
- [x] User documentation: keymap reference, configuration, plugin API
      (getting started, configuration, troubleshooting, languages, plugins;
      checked by CTest)

---

## Helix keymap parity

The goal is parity of features with Helix, not of keys (decided
2026-12-09; see "Default keys" in the README). The default keymap is laid
out as Helix's but for the `space` menu, which is grouped (README, "Default keys"). This is what stands behind it.

- [x] Regroup the `space` menu into named groups a key deeper (files,
      search, code, buffers, windows, version control), keeping one or
      two keys for what is used all day; every Helix feature stays
      reachable, on a key that may differ
- [x] Group names for prefixes from the configuration (`"+name"`), so that
      a regrouped or user-made prefix is named in the which-key box
- [x] A table in the README of the keys that differ from Helix's, once any
      do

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
- [x] Shell: `| A-| ! A-! $`
- [x] Text objects under `m a` and `m i`: words, paragraphs, pairs of
      brackets and quotes, the nearest pair; and from the syntax tree
      `f t a c T`, with `]` / `[` to move between those
- [x] Surround: `m s`, `m r`, `m d`
- [x] Pairs found from the syntax tree, so that brackets and quotes in
      strings and comments are not counted
- [x] Language server: `g d D y r i`, `space d`, `] d D` and `[ d D`
- [x] Language server: `space k s S r`, insert-mode `C-x`
- [x] Language server: `=`, `space D a h`
- [x] Files and pickers: `g f .`, `space j ' ?`
- [x] `g m`
- [x] Comments: `C-c`, `space c C A-c`
- [x] Windows: `C-w`, `space w`
- [x] Version control: `] g G`, `[ g G`, `space g`
- [x] Paragraphs and blank lines: `] p`, `[ p`, `] space`, `[ space`
- [x] `z m`
- [x] `g w`
- [x] Sticky view mode `Z`; `] e`, `[ e`, `] x`, `[ x`
- [ ] Debugging `space G`

**Known differences in behaviour** for keys that do work:

- `A-n` and `A-p` go by named nodes: punctuation and keywords are not
  stopped at. This is deliberate: stopping at every comma would make them
  useless for going from one argument or statement to the next.
- With no trailing line break, the cursor can sit past the last character.
- After `i` or `a` the selection is kept, as in Helix, but it is not drawn
  while in insert mode: it is back, with what `a` typed, on leaving it.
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
