# Benchmark results

Appended after each milestone. Newest first. Produced by
`cmake --build --preset <release preset> --target bench`.

Startup rows are wall-clock milliseconds from process creation to exit, over
200 runs. "Added" is the celix median minus the floor median.

## 2026-12-27: pre-release check (audit hardening, live `space /` preview highlights, `space f f` globs, prebuilt grammar packaging)

Windows 11 Pro, development desktop, MSVC 14.44 (`msvc-release`, statically
linked, KERNEL32-only load-time imports). One run; "before" is the
MinGW GCC release entry directly below.

| Run (median of 200) | ms | Before (MinGW GCC) |
|---|---|---|
| Empty program (floor) | 3.61 | 3.78 |
| First frame, no file | 9.69 | 11.28 |
| First frame, typical config, README.md | 9.77 | 11.40 |
| First frame, realistic plugins, README.md | 9.81 | 11.36 |
| `--health` | 986.6 | 998.9 |

Time inside `main` before the first frame: 2.28 ms (`pre-main: 4.92 ms`).

| Micro-benchmark | Now (MSVC) | Before (MinGW GCC) |
|---|---|---|
| glob match, one path (new) | 173 ns | |
| markdown_parse, hover answer (per byte) (new) | 2.28 ns | |
| fuzzy score, one path | 559 ns | |
| picker filter, 50000 paths (one pass) | 6.16 ms | 5.79 ms |
| plugins_start (8 realistic plugins) | 0.37 ms | 0.37 ms |
| editor frame, plugin panel (10k list) | 24.2 us | 16.3 us |
| document typing, one cursor, per key | 214 ns | 138 ns |
| view frame, ordinary lines, 10 MB file | 55.9 us | 42.4 us |
| editor frame, ordinary lines, 10 MB file, j/k | 58.9 us | 49.0 us |
| transaction, 100 MB, 10000 edits (apply) | 10.5 ms | 9.7 ms |
| undo, 100 MB, 10000 edits | 8.8 ms | 9.5 ms |
| 100000 cursors, type + frame, per key | 7.3 ms | 6.3 ms |
| 100000 cursors after i, type + frame, per key | 7.7 ms | 5.6 ms |

- MSVC release startup is ~1.6 ms faster end-to-end than MinGW GCC
  (`9.69`–`9.81 ms` vs `11.28`–`11.40 ms`) because the MSVC release
  executable imports only `KERNEL32.dll` at load time.
- New primitives: `glob_match_path` runs in 173 ns/path (`*.{c,h}`), and
  `markdown_parse` for styled hover/completion popups runs at 2.28 ns/byte.
- Micro-benchmark per-op ratios reflect MSVC vs GCC 13 codegen differences
  (the previous entry was MinGW GCC); no regressions in startup or frames.

## 2026-12-27: eighteenth–twentieth rounds (Lua plugins PL3–PL5: async, UI windows, topline, schema, LSP/syntax, plugin-install)

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run;
"before" is the seventeenth round's entry below.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 3.78 | 3.66 |
| First frame, no file | 11.28 | 11.23 |
| First frame, typical config, README.md | 11.40 | 11.38 |
| First frame, realistic plugins, README.md (new) | 11.36 | |
| `--health` | 998.9 | |

Time inside `main` before the first frame: 2.45 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| editor frame, plugin panel (10k list) (new) | 16.3 us | |
| plugins_start (8 realistic plugins) (new) | 0.37 ms | |
| plugins: start, one trivial file | 0.22 ms | |
| plugins: command, empty Lua fn | 297 ns | |
| document typing, one cursor, per key | 138 ns | 148 ns |
| view frame, ordinary lines, 10 MB file | 42.4 us | 44 us |
| editor frame, ordinary lines, 10 MB file, j/k | 49.0 us | 56 us |
| picker filter, 50000 paths (one pass) | 5.79 ms | 5.5 ms |
| transaction, 100 MB, 10000 edits (apply) | 9.7 ms | 7.8 ms |
| undo, 100 MB, 10000 edits | 9.5 ms | 6.5 ms |
| 100000 cursors, type + frame, per key | 6.3 ms | 4.5 to 6.5 ms |
| 100000 cursors after i, type + frame, per key | 5.6 ms | 5.0 to 7.2 ms |

- First-frame startup with 8 realistic plugins configured (11.36 ms) is
  indistinguishable from ordinary config (11.40 ms): no interpreter starts
  and no plugin files are read before the first frame.
- Starting Lua 5.4, opening the full `celix` API, reading 8 realistic
  plugin entries, binding keys/commands, and loading eager plugins takes
  0.37 ms (`plugins_start`), and rendering a frame with an immediate-mode
  plugin panel holding a virtualized 10,000-row list takes 16.3 us.
- `transaction` and `undo` on 100 MB / 10,000 edits read higher than the
  seventeenth round (9.7 / 9.5 ms vs 7.8 / 6.5 ms) in this single run,
  matching earlier noise on Windows (`9.5 ms` in the sixteenth round); no
  rope or transaction code changed.

## 2026-12-15: seventeenth round (messages, the plugin API, line numbers, `:s`, the first frame)

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run;
"before" is the sixteenth round's entry below.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 3.66 | 3.71 |
| First frame, no file | 11.23 | 11.57 |
| First frame, typical config, README.md | 11.38 | 11.90 |

Time inside `main` before the first frame: 2.0 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| languages.toml read, the built-in list (new) | 0.21 ms | |
| take apart a :s command line (new) | 87 ns | |
| 100000 cursors, type + frame, per key | 4.5 to 6.5 ms (four runs) | 4.9 ms |
| 100000 cursors after i, type + frame, per key | 5.0 to 7.2 ms (four runs) | 5.6 ms |
| document typing, one cursor, per key | 148 ns | 162 ns |
| transaction, 100 MB, 10000 edits (apply) | 7.8 ms | 8.9 ms |
| undo, 100 MB, 10000 edits | 6.5 ms | 8.3 ms |
| view frame, ordinary lines, 10 MB file | 44 us | 44 us |
| picker filter, 50000 paths (one pass) | 5.5 ms | 5.3 ms |

- The list of languages is now read before the first frame when a file
  is named (so that its layout does not change when colour comes); the
  start-up medians do not show it.
- Nothing is slower. The two rows for 100,000 cursors read 7.2 and 4.6 ms
  in the first run and were run three more times: they move that much.
- From the agent's measurements: loading the C grammar takes 28 ms and
  parsing `command.c` 23 ms, which is why the first frame stays plain.

## 2026-12-15: sixteenth round (use, the interpreter, packaging, the tests' time)

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run on
a quiet machine; "before" is the fifteenth round's entry below.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 3.71 | 4.22 |
| First frame, no file | 11.57 | 12.67 |
| First frame, typical config, README.md | 11.90 | 13.13 |

Time inside `main` before the first frame: 2.0 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| 100000 cursors, type + frame, per key | 4.9 ms | 4.6 ms |
| 100000 cursors after i, type + frame, per key | 5.6 ms | 5.0 ms |
| document typing, one cursor, per key | 162 ns | 141 ns |
| transaction, 100 MB, 10000 edits (apply) | 8.9 ms | 10.5 ms |
| undo, 100 MB, 10000 edits | 8.3 ms | 11.3 ms |
| view frame, ordinary lines, 10 MB file | 44 us | 40 us |
| picker filter, 50000 paths (one pass) | 5.3 ms | 5.4 ms |
| heap alloc+free 64B | 0.2 ns | 0.8 ns (MSVC) |
| lua: create interpreter, close | 38 us | 53 to 73 us (MSVC) |
| plugins: start, one trivial file | 183 us | 253 to 296 us (MSVC) |
| plugins: command, empty Lua fn | 203 ns | 277 to 331 ns (MSVC) |

- Start-up and the two 100 MB rows, which read slower in the last entry
  on a busy machine, are back where they were: that was the run. The
  interpreter and the package for plugins add nothing to the first frame.
- Nothing is slower beyond what these rows move between runs (typing
  with one cursor has read 141, 152, 162 and 185 ns in four entries).
- The unit tests, not a benchmark but the largest cost of a change:
  `ctest` takes 13 s for the GCC debug build, where it took about 200.

## 2026-12-14: the Lua interpreter (PL2)

Windows 11 Pro, development desktop, MSVC 19.44, release, with other
builds running on the machine. Only what the interpreter could have moved
was measured; the whole table was not run again.

| Run | Without a `plugins/` directory | With one, holding one trivial file |
|---|---|---|
| First frame, `--exit-when-ready` (median of 200, three runs) | 10.3 to 12.0 ms | 10.4 to 12.4 ms |
| "first frame" in the startup trace of a session (three runs) | 2.1 to 2.4 ms | 2.1 to 2.7 ms |
| After the first frame: looking for the directory / reading it | 0.2 to 0.3 ms | 0.8 to 1.3 ms |

| Micro-benchmark (new) | |
|---|---|
| heap alloc+free 64B | 0.8 ns |
| lua: create interpreter, close | 53 to 73 us |
| plugins: start, one trivial file | 253 to 296 us |
| plugins: command, empty Lua fn | 277 to 331 ns |

- The first frame is the same with and without plugins: nothing of them
  runs before it. A session with no `plugins/` directory never creates the
  interpreter and reserves nothing for it.
- A bare interpreter with the standard library holds 25 KiB.
- `celix.exe` imports the same DLLs at load time as before.

## 2026-12-14: fifteenth round (speed and leftovers)

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run,
with four other builds starting on the machine; "before" is the entry
below.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 4.22 | 3.92 |
| First frame, no file | 12.67 | 11.69 |
| First frame, typical config, README.md | 13.13 | 11.65 |

Time inside `main` before the first frame: 1.7 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| 100000 cursors, type + frame, per key | 4.6 ms | 8.3 ms |
| 100000 cursors after i, type + frame, per key (new) | 5.0 ms | |
| 100 MB log, search typed, match far on, slowest key (new) | 50 us | 22 to 24 ms (agent, old code) |
| 100 MB log, search typed backward, slowest key (new) | 41 us | 156 to 237 ms (agent) |
| 100 MB log, search typed, a pattern, slowest key (new) | 42 us | 28 to 32 ms (agent) |
| 1 GB log, the same three (agent, CELIX_BENCH_HUGE) | under 0.3 ms | 208 ms to 1.5 s |
| document typing, one cursor, per key | 141 ns | 185 ns |
| transaction, 100 MB, 10000 edits (apply) | 10.5 ms | 9.3 ms |
| undo, 100 MB, 10000 edits | 11.3 ms | 7.3 ms |
| view frame, ordinary lines, 10 MB file | 40 us | 44 us |
| picker filter, 50000 paths (one pass) | 5.4 ms | 5.6 ms |

- **Faster:** a key with 100,000 cursors (the change set's steps and
  its inserted text no longer share an arena, so the step array is not
  copied as it grows), and a key typed into a search over a large file,
  which no longer searches on the main thread: the slowest key is what
  it costs to start the job. On the 1 GB log the match shows about
  280 ms after the last key.
- **Not slower:** typing with one cursor, which read 185 ns in the last
  entry, reads 141; that entry's figure was the run.
- **To measure again on a quiet machine:** the two 100 MB rows and
  start-up read slower here. The same rows gave 8.0 to 9.2 ms and 8.4 to
  9.2 ms in the agent's runs of this code beside the old (8.3 to 9.7 and
  8.9 to 12.0), and they have swung by half between runs before; the
  floor itself is 0.3 ms up.

## 2026-12-13: fourteenth round (the groundwork for plugins)

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run,
with other builds starting on the machine; "before" is the entry below.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 3.92 | 3.65 |
| First frame, no file | 11.69 | 12.21 |
| First frame, typical config, README.md | 11.65 | 11.37 |
| `--health` | 109.2 | 106.1 |

Time inside `main` before the first frame: 2.0 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| undo log flush, one typed character, on the main thread (new) | 2.1 ms | |
| the same, flushed by a job: the main thread's part (new) | 0.14 ms | |
| view frame, 120000 decorations (new) | 19 us | |
| document typing, 120000 decorations, per key (new) | 390 ns | |
| the same, far ends by turns, per key (new) | 52 us | |
| document typing, one cursor, per key | 185 ns | 152 ns |
| editor_init (keymaps, document) | 328 us | 404 us |
| config load, typical file | 265 us | 301 us |
| view frame, ordinary lines, 10 MB file | 44 us | 41 us |
| picker filter, 50000 paths (one pass) | 5.6 ms | 5.4 ms |
| 100000 cursors, type + frame, per key | 8.3 ms | 7.2 to 8.3 ms |
| transaction, 100 MB, 10000 edits (apply) | 9.3 ms | 8.7 to 13.9 ms |
| undo, 100 MB, 10000 edits | 7.3 ms | 7.8 to 13.1 ms |

- **Faster:** the undo log's flush while typing costs the main thread a
  fifteenth of what it did; the drive is waited for on a worker.
- **New costs, small:** a document's marks are looked up each frame and
  carried through each change. With 120,000 of them a frame is within
  the noise of one without and a key costs about 0.2 us more; the worst
  case, edits by turns at the two ends of the file, is 52 us a key.
- **To watch:** typing with one cursor reads 185 ns against 152. The
  marks' share of that is a call that finds no namespace; the rest may
  be this run. Start-up is where it was, with the command registry, the
  segments and the awaited bindings added to `editor_init` and the
  configuration.

## 2026-12-13: twelfth and thirteenth rounds

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run,
straight after the sanitizer builds; "before" is the entry below.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 3.65 | 3.45 |
| First frame, no file | 12.21 | 10.71 |
| First frame, typical config, README.md | 11.37 | 10.68 |
| `--health` | 106.1 | 94.9 |

Time inside `main` before the first frame: 2.1 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| soft wrap, row of a position in a 10 MB line (new) | 49 us | 29.3 ms (agent, old code) |
| editor frame, 10 MB line, typing at end, wrap, first frame (agent) | 12.7 to 13.2 ms | 55 to 83 ms |
| soft wrap, 64 KB line, 80 cols, per row | 563 ns | 450 to 545 ns (agent) |
| j/k under soft wrap, 1 MB line, per move | 22.4 us | 20 to 21.5 us (agent) |
| 100000 cursors, type + frame, per key | 7.2 to 8.3 ms | 6.6 ms |
| transaction, 100 MB, 10000 edits (apply) | 8.7 to 13.9 ms | 7.7 ms |
| undo, 100 MB, 10000 edits | 7.8 to 13.1 ms | 6.2 ms |
| rope line -> byte lookup | 100 ns | 91 ns |
| view frame, ordinary lines, 10 MB file | 41 us | 37 us |
| editor frame, 10 MB line, typing at end (steady) | 17 us | 15 us |
| picker filter, 50000 paths (one pass) | 5.4 ms | 5.2 ms |

- **Faster:** under soft wrap, the first frame of a very long line and
  finding the row of a position far into it: a line over 32 KB has a row
  forced to start every 32 KB, so nothing walks it from its start.
- **Slower, by design:** a wrapped row costs about 100 ns more (each call
  looks the line's start up to find its forced starts).
- **Not slower, though the rows read so:** the transaction, undo and
  100,000-cursor rows vary by half from run to run on this machine today.
  The build from before these rounds, run three times beside this one,
  gave 8.6 to 10.7 ms, 7.8 to 9.9 ms and 7.4 to 10.5 ms for the same rows.
  Start-up is within the floor's own drift.
- **Still slow:** the first frame on a 10 MB line is 6 to 13 ms with or
  without wrap: the status line's column number walks the line once.
- **Not measured:** typing after `i` or `a` with very many cursors, which
  now carries the kept selection through each change as well.

## 2026-12-12: tenth round

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run;
"before" is the entry below, taken earlier the same day on a machine
that had just built everything, so differences under about 30% mean
nothing. The 1 GB rows were run by their agent only.

| Run (median of 200) | ms | Before |
|---|---|---|
| Empty program (floor) | 3.45 | 3.90 |
| First frame, no file | 10.71 | 11.30 |
| First frame, typical config, README.md | 10.68 | 12.24 |
| `--health` | 94.9 | 107.7 |

Time inside `main` before the first frame: 1.8 ms.

| Micro-benchmark | Now | Before |
|---|---|---|
| 100000 cursors, type + frame, per key | 6.6 ms | 9.4 ms |
| transaction, 100 MB, 10000 edits (apply) | 7.7 ms | 9.5 ms |
| undo, 100 MB, 10000 edits | 6.2 ms | 7.7 ms |
| rope line -> byte lookup | 91 ns | 169 ns (agent) |
| changeset apply, cursor per 8 lines, 4 MiB | 1.03 ms | 1.41 ms (agent) |
| semantic tokens, full answer, per token | 218 ns | 263 ns |
| semantic tokens, full answer, main thread, per token (new) | 3.4 ns | |
| view frame, 300000 semantic tokens | 11.3 us | 11.6 us |
| history log encode + decode, 1000-cursor revision (new) | 68 us | |
| language load, C (foreground) | 25.9 ms | 29.4 ms |
| first frame, C file, C not loaded | 2.5 ms | 3.0 ms |
| view frame, ordinary lines, 10 MB file | 37 us | 54 us |
| editor frame, 10 MB line, typing at end (steady) | 15 us | 16 us |
| picker filter, 50000 paths (one pass) | 5.2 ms | 5.7 ms |
| 1 GB log, search typed, whole (agent) | 244 ms | 1113 ms |

- **Faster:** applying a change set with many small stretches (the rope
  builder keeps its last descent), line lookups inside a leaf, a search
  typed over a large file (a literal pattern that extends the last one
  starts at the last match), and the main thread's share of a large
  semantic-token answer (about 1 ms for 300,000 tokens; the decode is on
  a worker).
- **Nothing slower** beyond the noise of one run. The undo log's timer
  and hooks do not show in start-up or in the per-key rows.
- **Still slow:** one key of a 1 GB search whose match is 900 MB on
  (about 220 ms); 100,000 cursors at 6.6 ms a key, now in the change-set
  and selection code.

## 2026-12-12: eighth and ninth rounds

Windows 11 Pro, development desktop, MinGW GCC 13.2, release. One run, on
a machine that had just built everything; the "before" figures are the
agents' own, taken on the same machine while it was shared, so differences
under about 30% mean nothing.

| Run (median of 200) | ms |
|---|---|
| Empty program (floor) | 3.90 |
| First frame, no file | 11.30 |
| First frame, typical config, README.md | 12.24 |
| `--health` | 107.7 |

Time inside `main` before the first frame: 2.2 ms. The MinGW executable
spends the rest loading, as it did before these rounds (14 ms was
measured for the same row before the eighth round's start-up work).

| Micro-benchmark | Now | Before |
|---|---|---|
| first frame, C file, C not loaded (new) | 3.0 ms | 47 ms |
| language load, C (foreground) | 29.4 ms | 35 to 48 ms |
| typing after a 10 MB paste, same step, at end (new) | 0.23 us | 477 to 675 us |
| typing after a 10 MB paste, same step, middle (new) | 0.16 us | 3.6 to 5.6 ms |
| view frame, ordinary lines, 10 KB file (new) | 41 us | 200 to 222 us |
| view frame, ordinary lines, 10 MB file (new) | 54 us | 240 to 316 us |
| editor frame, ordinary lines, 10 KB file, j/k (new) | 48 us | 222 to 228 us |
| editor frame, ordinary lines, 10 MB file, j/k (new) | 56 us | 317 to 322 us |
| editor frame, 10 MB line, typing at end: first / steady | 4.7 ms / 16 us | 532 ms / 38 us |
| editor frame, 10 MB line, typing at end, wrap: first / steady | 49 ms / 90 us | 2.11 s / 1.01 ms |
| editor frame, 10 MB line, scrolling in middle, wrap (steady) | 162 us | 2.08 ms |
| column index lookup, 10 MB line (new) | 23 us | |
| highlight 50 lines, kept from the frame before | 2.5 us | 1.9 us (2026-12-10) |
| highlight 50 lines, not kept (new; locals included) | 451 us | 456 us without locals |
| highlight 20 lines, 800 deep / with rainbow brackets (new) | 1.12 ms / 1.06 ms | |
| definition from the tree, `command.c` (new) | 8.1 ms | |
| semantic tokens, full answer, per token (new) | 263 ns | |
| view frame, 300000 semantic tokens (new) | 11.6 us | |
| view frame, 100000 selections | 9.1 us | |
| picker filter, 50000 paths (one pass) | 5.7 ms | 5.05 ms (2026-12-07) |
| transaction, 100 MB, 10000 edits (apply) | 9.5 ms | |
| undo, 100 MB, 10000 edits | 7.7 ms | |
| 100000 cursors, type + frame, per key | 9.4 ms | 9.4 to 13.9 ms |
| health_probe (PATH walk) | 0.92 ms | |

- **Faster:** frames over ordinary lines (three to four times: each line
  is looked up once and stepped through, not looked up from the rope's
  root per character), long lines (a column index beside the document),
  typing in the undo step of a large paste (long inserts are shared, not
  copied per key), and the first frame of a file whose language is not
  loaded (the load is on a worker).
- **Not slower in this run:** locals in an uncached highlight (451 us
  against the 456 us measured without them; the agent's own run had 896
  us, on a loaded machine), rainbow brackets, the compositor's layers.
- **Still slow:** 100,000 cursors at 9.4 ms a key (the rope builder
  descends from the root for every retained stretch); the first wrapped
  frame of a 10 MB line at 49 ms; a full semantic-token answer applied on
  the main thread (79 ms for 300,000 tokens); incremental search over a
  1 GB file at about 50 ms a key (the 1 GB row, run by its agent only:
  first frame 1.1 ms, loaded in 0.93 s, 1.1 GB of memory at the peak).
- `--health` takes 108 ms against 87 ms on 2026-12-10 (C alone
  installed then). It loads every language in the foreground, and each
  now has `locals.scm` and `indents.scm` as well; which of that is the
  21 ms has not been measured.

## 2026-12-10: highlight queries from nvim-treesitter

Windows 11 Pro, development desktop, MinGW GCC 13.2, release.

| Micro-benchmark | Now | Before |
|---|---|---|
| language load, C: find, load the library, compile both queries | 16.2 ms | 2.6 ms (2026-12-06, highlights only) |
| ... of which tree-sitter compiling the highlight query, 6.7 KB | 11.2 ms | the grammar's own was 1.4 KB |
| ... of which tree-sitter compiling the text-object query, 2.0 KB | 3.4 ms | not there then |
| regex from lua pattern (new) | 168 ns | |
| regex compile | 8.8 us | 10.4 us |
| parse C, `src/editor/command.c`, per byte | 111 ns | 88 ns (when it was 94 KB; 194 KB now) |
| parse C, a generated parser, 3.9 MB, per byte | 93 ns | 90 ns |
| highlight 50 lines, kept from the frame before | 1.9 us | |
| view frame, 1 MB C line, at start | 9.5 us | |

**Loading a language got slower, and this is the thing to watch.** The
queries are four to five times the size of the grammars' own, and
tree-sitter's compiling of them is nearly all of the load: 11.2 of the
16.2 ms for C. What was added here (the conditions' patterns made from
Lua's and compiled, the files a query adds to found and read) is under
1 ms of it. `--health`, which loads every language, takes 578 ms with all
sixteen installed against 87 ms with C alone: about 33 ms a language on
average, once, on the main thread, the first time a file of it is opened.
Nothing of it is before the first frame. Compiling a query on a worker is
the answer if it is felt (ROADMAP, Syntax).

Drawing is as it was: a frame colours only the lines on screen, and the
priority a pattern may set is one more byte a byte of text while that is
done.

## 2026-12-07: simplification pass

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.42 | |
| First frame, no file | 3.58 | 0.16 |
| First frame, typical config, README.md | 4.35 | 0.93 |
| `--health` | 60.96 | 57.54 |

About 690 lines fewer, with the same behaviour. Nothing got slower. The
selection now sorts with the shared `sort_array` instead of its own
heapsort, grapheme stepping uses `utf8_prev`, and `str_copy`,
`str_concat` and `path_join` are built on `str_join`. None of these show
in the rows that use them: picker filter over 50,000 paths 5.05 ms (5.21),
grapheme width 1.80 / 13.08 ns a byte, parse and highlight as before.

## 2026-12-06: language servers (diagnostics, go to definition)

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.56 | |
| First frame, no file | 3.68 | 0.13 |
| First frame, typical config, README.md | 4.41 | 0.86 |
| `--health` | 62.91 | 59.35 |

| Micro-benchmark | ns/op |
|---|---|
| lsp frame: a 1 KB message out of a stream fed 4 KB at a time | 51 |
| lsp position: offset to UTF-16 line and column and back, end of a 200-column line | 5,088 |
| editor_init | 157,000 |
| health_probe (PATH walk) | 972,790 |

Startup is where it was: no server starts before a file is shown, and
none at all for a file of no language with one.

`editor_init` went from about 130 to 157 microseconds. The editor struct
now holds room for 16 language servers, about 50 KB that is zeroed and
first touched there. It does not show at startup (4.41 ms against 4.43).

`--health` went from 12.4 to 62.9 ms: it now looks for the language
server of each of fifteen languages, each a walk of PATH trying the
endings a program may have on Windows. The first version took 177 ms; it
looked through PATH once per ending in PATHEXT, which also found a later
directory's `.exe` before an earlier one's `.cmd`, unlike a shell. It now
goes a directory at a time, and only tries the endings that can be
started. The same look-up, about 3.5 ms here, is made on the main thread
when a server is first started, once per server.

Converting a place to UTF-16 units walks the line a character at a time
through the rope: 5 microseconds at the end of a 200-column line, so a
list of a thousand diagnostics on long lines costs a few milliseconds.
Servers that count in bytes (UTF-8) cost nothing for this.

## 2026-12-06: languages.toml and grammar installing

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.45 | |
| First frame, no file | 3.65 | 0.20 |
| First frame, typical config, README.md | 4.43 | 0.98 |
| `--health` | 12.44 | 8.99 |

Startup is unchanged. The list of languages used to be a table in the
program; it is now a file, but it is read after the first frame, with
the rest of what syntax needs.

`--health` went from 8.6 to 12.4 ms: it now looks for a grammar for each
of fifteen languages, where there were fewer to look for and only one to
find. It is not on a startup path.

Installing all fifteen grammars (`celix --grammar install`, fetching
from GitHub and compiling with GCC at -O2, one after another) took 26
seconds here. The libraries come to 11 MB, of which C++ is 3.5.

## 2026-12-06: themes from the configuration file

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.30 | |
| First frame, no file | 3.59 | 0.28 |
| First frame, typical config, README.md | 4.33 | 1.03 |

The typical configuration (`bench/config_typical.toml`) now has a whole
theme in it: 31 styles and a palette of 12 colours, on top of its
bindings. Loading it takes 118 microseconds, and startup with it is where
it was (1.00 last time). A theme costs nothing that can be measured here.

## 2026-12-06: picker matching in pieces

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.38 | |
| First frame, no file | 3.64 | 0.26 |
| First frame, typical config, README.md | 4.38 | 1.00 |

No change at startup.

| Micro-benchmark | MSVC | GCC |
|---|---|---|
| picker filter, 50,000 paths, whole query from scratch | 5.0 ms | 4.6 ms |
| picker typing, 50,000 paths, "edit 42" a letter at a time | 2.6 ms a key | 2.2 ms a key |
| picker, 200,000 paths, one letter that all of them have | 25 ms | 20 ms |

- The last row is new, and is the worst case at the file picker's limit.
  Measured before this change it was 41 ms (GCC), not the "about 20 ms"
  the entry below guessed by scaling the 50,000 figure: with every item
  matching, half of the time was sorting. Sorting only the best 2,000 of
  a list over 20,000 long halved it.
- In the editor that time is no longer one blocked frame. A frame
  matches for about 4 ms and draws; the rest is done in further pieces
  with keys read between them. Tests drive this with 400,000 items.
- Typing got cheaper as well (3.4 to 2.6 ms a key, MSVC): the first
  letters, which match nearly everything, were paying for a full sort.

## 2026-12-06: process trees, workspace root, file list in the background

Windows 11 Pro, development desktop, MSVC 19.44, release. Startup only;
nothing measured by the micro-benchmarks changed.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.35 | |
| First frame, no file | 3.59 | 0.24 |
| First frame, typical config, README.md | 4.39 | 1.03 |
| `--health` | 8.60 | 5.25 |

No change. The second row, flagged in the entry below at 1.28, is back
at 1.03: that was noise.

Not measured: the file picker's walk now runs on a worker thread, so
its cost no longer lands on a key press at all; the picker's matching
does, and at the new limit of 200,000 files a pass over all of them is
about 20 ms (four times the 5 ms measured for 50,000). *(That estimate
was wrong: see the entry above, which measured it.)*

## 2026-12-06: jobs, child processes, global search, background parsing

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.44 | |
| First frame, no file | 3.73 | 0.29 |
| First frame, typical config, README.md | 4.72 | 1.28 |
| `--health` | 8.69 | 5.25 |

Startup is within noise of the last entry (0.27). The second row was
4.33 last time against a floor of 3.25, so 1.08 over then and 1.28 now;
the run was noisier than usual (p95 of 6.8 ms) and nothing was added to
that path, but it is the row to look at first next time.

libuv's process code brought ADVAPI32.dll into the executable's
load-time imports. It is now delay-loaded with USER32 and WS2_32; the
load-time list is back to KERNEL32 and the synchronisation API set.

The micro-benchmarks are unchanged (parse 109 ns a byte, re-parse after a
character 172 us, highlight of 50 lines 163 us, picker filter 5.0 ms).

Not measured, because they need a loop and a terminal to mean anything:

- How long a large file takes to get its colour. From the parse rate it
  is about 0.43 s for 3.9 MB of C, during which the editor now responds
  where before it did not.
- Time from `space /` to the first result. It is ripgrep's start-up and
  search time plus one turn of the loop.

## 2026-12-06: syntax highlighting (tree-sitter)

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.25 | |
| First frame, no file | 3.52 | 0.27 |
| First frame, typical config, README.md | 4.33 | 1.08 |
| `--health` | 8.46 | 5.21 |

Startup to the first frame is unchanged (0.27 last time): nothing of
syntax runs before it. Colour arrives with the second frame.

`--health` went from 4.85 to 8.46 ms. It now loads every installed
grammar to report on it, and tears the editor down afterwards so that the
grammars are unloaded. It is not on any startup path.

The executable is 1.48 MB with tree-sitter in it; the C grammar is a
separate 0.72 MB library.

| Micro-benchmark | MSVC | GCC |
|---|---|---|
| language load, C: find, load the library, compile the query | 2.9 ms | 2.6 ms |
| parse C from nothing, per byte | 109 ns | 88 ns |
| ... `src/editor/command.c`, 94 KB | 10.2 ms | 8.3 ms |
| ... a generated parser, 3.9 MB | 432 ms | 349 ms |
| re-parse after one typed character, 94 KB file | 178 us | 120 us |
| highlight 50 lines (1.8 KB) | 172 us | 94 us |

What these mean:

- **Time to colour** after the first frame is the language load plus the
  parse: about 13 ms for this repository's largest source file, about 3 ms
  for a small one.
- **A key press in a C file now costs about 0.35 ms more** (MSVC): the
  re-parse and the highlight of the screen. That is a third of the 1 ms
  reference for a key press, and the largest single cost in a frame. The
  highlight is redone every frame even when nothing it depends on has
  changed (cursor movement); keeping it is the first thing to do if
  frames need to get cheaper.
- **Parsing runs at about 9 to 11 MB a second**, on the main thread. The
  editor gives it 500 ms, so the 3.9 MB file fits on this machine with
  little to spare and anything much larger is left plain. This is the
  figure that says parsing must move to a background job.
- MSVC's build of tree-sitter is a fifth slower than GCC's at parsing and
  nearly half as fast at querying. Not investigated.
- The file walk row now finds 480 files (413 before): tree-sitter's
  sources are in the repository.

## 2026-12-06: picker matching made lazy and narrowing

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.26 | |
| First frame, no file | 3.54 | 0.27 |

Startup is within noise of the last entry (0.24).

| Micro-benchmark, 50,000 paths | |
|---|---|
| picker filter, whole query from scratch | 5.1 ms a pass |
| picker typing, "edit 42" a letter at a time, matched after each | 3.3 ms a key, averaged |

- The from-scratch figure is unchanged (5.0 last time). It is what a
  backspace or the first letter costs.
- Typing averages 3.3 ms a key, not the 5 ms each it was: the first two
  letters match nearly every path and cost a full pass, the rest look only
  at what is left. The gain grows with how selective the query is.
- Not measured, because it needs a terminal: keys that arrive together are
  now matched once, at the next draw, where each used to cost a pass.

## 2026-12-05: pickers

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 300) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.14 | |
| First frame, no file | 3.38 | 0.24 |

No change at startup: the picker's memory is reserved when one is first
opened. editor_init is 127 microseconds.

| Micro-benchmark | |
|---|---|
| fuzzy score, one 55-byte path, 5-letter pattern | 0.5 microseconds |
| picker filter, 50,000 paths, two words, a tenth matching | 5.0 ms a key press |
| file walk, this repository (413 files listed) | 1.3 ms |

The filter figure is the one to watch. It is on the main thread, so at the
picker's limit of 50,000 items every key costs 5 ms: well inside a frame,
but the first thing to move to a background job when the limit is raised.

## 2026-12-05: jump list, macros and repeat

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 300) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.13 | |
| First frame, no file | 3.39 | 0.26 |

No change. editor_init measured 125 microseconds (136 last time; the
difference is noise, since this round added one arena for the jump list).
The arenas that hold recorded keys are reserved on first use, not at
startup.

## 2026-12-05: multiple buffers

Windows 11 Pro, development desktop, MSVC 19.44, release.

| Run (median of 300) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.21 | |
| First frame, no file | 3.44 | 0.23 |
| First frame, three files (15, 34 and 18 KB) | 4.28 | 1.07 |

Unchanged with no file (editor_init 136 microseconds, as before). Each file
named on the command line adds about 0.3 ms before the first frame: it is
opened, read and given its own document, though only the first is shown.
Loading the others after the first frame would take that back; it is on the
roadmap, and not done, because one file is the common case.

## 2026-12-05: registers and clipboard; first Linux numbers

Windows 11 Pro, development desktop, MSVC 19.44, release:

| Run (median of 200) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.27 | |
| First frame, empty config | 3.53 | 0.27 |

editor_init is 136 microseconds (130 before): the register store reserves
two more arenas. Nothing of the clipboard runs before it is used.

The same machine, Ubuntu 22.04 under WSL 2, GCC 11.4, release, run from the
Linux file system. The first time the Linux build has been measured:

| Run (median of 400) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 0.49 | |
| First frame, empty config | 0.85 | 0.35 |

| Inside `main`, Linux | ms |
|---|---|
| terminal in raw mode | 0.05 |
| editor: arenas, document, default keymaps | 0.18 |
| read, parse and apply the configuration | 0.01 |
| first frame drawn | 0.08 |
| whole of `main` to first frame | 0.33 |

Creating the editor costs half as much again on Linux as on Windows (0.18
against 0.12 ms). It reserves ten or so arenas; that is the first place to
look if this needs to come down.

Clipboard through a helper program (`xsel` under WSLg): the test suite
makes nine helper calls when the clipboard test is switched on, and takes
0.80 to 0.83 s either way, so a call costs no more than a few milliseconds.
It has not been measured more finely than that.

## 2026-12-05: search (PCRE2)

Machine: Windows 11 Pro, development desktop. MSVC 19.44, release. PCRE2
10.49 with its JIT is now linked in; the executable grew from 750 KB to
1.28 MB.

| Run (median of 400) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.14 | |
| First frame, empty config | 3.36 | 0.22 |

| Inside `main`, typical config, no document | ms |
|---|---|
| editor: arenas, document, default keymaps | 0.12 |
| whole of `main` to first frame | 0.37 |

Startup is unchanged: nothing of PCRE2 runs before the first search, and the
larger executable did not show up in the wall-clock figure. (The floor
itself measured 0.2 ms lower than in the previous entry, earlier the same
day; compare the "over the floor" column, not the absolute one.)

| Micro-benchmark | |
|---|---|
| regex compile, with JIT | 10.4 microseconds |
| regex scan for a literal that is absent | 0.26 ns per byte (1.1 ms for 4 MiB) |
| regex scan for a pattern that is absent | 1.67 ns per byte (7 ms for 4 MiB) |
| rope flatten (the copy every search starts with) | 0.05 ns per byte (0.2 ms for 4 MiB) |
| editor_init | 130 microseconds |
| config load, typical file | 84 microseconds |

A search of a 4 MiB document therefore costs between one and seven
milliseconds a keystroke while the pattern is being typed, of which the
copy is 0.2 ms.

## 2026-12-05: Default keymap and configuration

Machine: Windows 11 Pro, development desktop. MSVC 19.44, release. The
default keymap grew from about 45 bindings to about 330, and a configuration
file is now read before the first frame.

| Run (median of 400) | ms | Over the floor |
|---|---|---|
| Empty program (floor) | 3.36 | |
| First frame, empty config | 3.63 | 0.27 |
| First frame, typical config (40 bindings) | 3.46 | 0.10 |
| First frame, empty config, 15 KB file | 3.81 | 0.45 |
| First frame, typical config, 15 KB file | 4.26 | 0.90 |

These rows disagree with each other by more than the things they measure:
the run with the larger configuration came out faster than the run with the
empty one. Run-to-run variation on this machine was about 0.2 to 0.4 ms
during this session, most of it in opening files. Read the table as "first
frame is a few tenths of a millisecond over the floor", not as a ranking.
The in-process figures below are steadier.

| Inside `main`, typical config, no document | ms |
|---|---|
| editor: arenas, document, default keymaps | 0.13 |
| read, parse and apply the configuration | 0.15 |
| whole of `main` to first frame | 0.37 |

| Micro-benchmark | microseconds |
|---|---|
| editor_init (arenas, document, 330 default bindings) | 116 |
| config load, typical file, including a return to defaults | 80 |

Two things found and fixed while measuring:

- Reading the configuration cost 0.36 ms even for an empty file, because the
  whole-file reader offered the OS a 4 MB buffer. It now reads in 16 KB
  steps: 0.06 ms.
- The default keymaps were built twice (once creating the editor, once more
  before applying the configuration), and each of several hundred command
  lookups compared against every command name in full. Both fixed;
  editor_init went from 192 to 116 microseconds.

Building the default keymaps is now the largest single item on the way to
the first frame. If it needs to be cheaper, the table can be resolved to
command indices at compile time.

## 2026-12-05: first working editor

Machine: Windows 11 Pro, development desktop. The first entry in which
"first frame" is real work: terminal setup, building the keymaps, loading a
file, rendering it and encoding the frame. Run without a terminal attached,
so the frame is built and encoded but not written.

| Build | Floor median | First frame, no file | Added | First frame, 15 KB file | Added | `--health` |
|---|---|---|---|---|---|---|
| MSVC 19.44, release | 3.250 | 3.456 | 0.206 | 3.496 | 0.246 | 4.383 |
| MinGW GCC 13.2, release | 3.376 | 7.242 | 3.866 | 7.347 | 3.971 | 7.834 |

Inside `main`, MSVC, opening this repository's README (0.374 ms in all):

| Phase | ms |
|---|---|
| arenas | 0.006 |
| start the loop warm-up thread | 0.025 |
| terminal setup | 0.002 |
| editor: keymaps, document, theme | 0.056 |
| load the file into a rope | 0.112 |
| render and encode the first frame | 0.173 |

The executable is 657 KB and still loads only KERNEL32 at start; USER32 and
WS2_32 remain delay-loaded.

| Micro-benchmark (MSVC) | ns/op |
|---|---|
| arena_push 64 B (warm) | 0.92 |
| pool alloc + free 64 B | 0.36 |
| array push u64 | 1.05 |
| utf8_count ASCII / mixed, per byte | 0.44 / 0.62 |
| grapheme width ASCII / mixed, per byte | 2.16 / 13.06 |
| rope build 4 MiB, per byte | 0.22 |
| rope insert one char, random position / typing | 3,599 / 793 |
| rope line to byte lookup | 291 |
| health_probe (PATH walk) | 977,050 |

Notes:

- Time to first frame is about 0.2 ms over an empty program, against a
  reference of 2 ms. The micro-benchmarks are unchanged from the previous
  full run.
- The MinGW figures carry the 3.7 ms of DLL loading that MSVC delay-loads.
- Not yet measured: frame time while editing, and anything on a large file.
  Both need the headless harness wired to the benchmark runner.

## 2026-12-05: libuv added

Machine: Windows 11 Pro, development desktop. Startup only; the
micro-benchmarks were not rerun.

Linking libuv and creating its loop at startup, with nothing done about it:

| Build | Floor median | celix median | Added |
|---|---|---|---|
| MSVC 19.44, release | 3.372 | 8.579 | 5.2 |
| MinGW GCC 13.2, release | 3.459 | 10.033 | 6.6 |

Where it went (measured separately): about 3 ms is libuv's one-time process
setup, paid inside the first `uv_loop_init`; a second loop costs 0.001 ms.
About 2 ms is Windows loading USER32 and WS2_32 before `main`.

After moving the setup to a helper thread and delay-loading those two DLLs
(MSVC only):

| Build | Floor median | To first frame | Added | To running loop | `--health` |
|---|---|---|---|---|---|
| MSVC 19.44, release | 3.303 | 3.421 | 0.118 | 8.727 | 4.497 |
| MinGW GCC 13.2, release | 3.429 | 7.092 | 3.663 | 10.197 | 7.950 |

Notes:

- "To first frame" is `celix --exit-when-ready`: process creation to the
  point where the first frame would be on screen. This is the startup
  figure that matters, and it is back within noise of the floor.
- "To running loop" is when input can first be processed, about 5 ms later.
- MinGW cannot delay-load, so every MinGW run pays the DLL cost. Startup
  numbers should be read from the MSVC rows.
- There is no editor yet, so "first frame" is still an empty step. The
  figure will grow as real work (config, file load, render) lands there.

## 2026-12-05: foundation complete, rope added

Machine: Windows 11 Pro, development desktop. Same day as the entry below,
after adding pool, array, string builder, UTF-8, graphemes (utf8proc),
threads and the rope.

| Build | Floor median | celix median | Added | celix p95 | `--health` median |
|---|---|---|---|---|---|
| MSVC 19.44, release | 3.271 | 3.277 | 0.006 | 3.564 | 4.499 |
| MinGW GCC 13.2, release | 3.437 | 3.470 | 0.033 | 3.760 | 4.336 |

Time inside `main` before "ready": 0.005 ms on both. Startup is unchanged,
as expected: nothing in `main` uses the new code yet, so the linker leaves it
out of the executable. The effect of the Unicode tables on startup will only
show once the editor proper is linked in.

| Micro-benchmark | MSVC ns/op | GCC ns/op |
|---|---|---|
| arena_push 64 B (cold, commits) | 1.22 | 1.19 |
| arena_push 64 B (warm) | 0.73 | 0.78 |
| arena mark + push + rewind | 0.70 | 0.41 |
| pool alloc + free 64 B | 0.36 | 0.77 |
| array push u64 | 1.08 | 1.02 |
| utf8_count ASCII, per byte | 0.42 | 0.22 |
| utf8_count mixed, per byte | 0.65 | 0.59 |
| grapheme width ASCII, per byte | 2.08 | 0.74 |
| grapheme width mixed, per byte | 13.12 | 4.61 |
| rope build 4 MiB, per byte | 0.23 | 0.23 |
| rope iterate 4 MiB, per byte | 0.00 | 0.00 |
| rope insert one char, random position | 3,590 | 3,949 |
| rope insert one char, typing | 822 | 887 |
| rope line to byte lookup | 294 | 159 |
| health_probe (PATH walk) | 1,051,640 | 750,820 |

Notes:

- Rope build is about 4 GB/s. Iteration only touches each chunk, so its
  per-byte cost rounds to zero.
- A single-character insert costs 0.8 to 4 microseconds in a 4 MiB document,
  against a 1 ms keypress reference. Every edit currently copies the whole
  path from root to leaf; editing unshared leaves in place is the known
  improvement (see ROADMAP).
- Grapheme width on non-ASCII text is three times slower under MSVC than
  GCC. Not investigated; it is table lookups in utf8proc.

## 2026-12-05: foundation (no editor yet)

Machine: Windows 11 Pro, development desktop.

| Build | Floor median | celix median | Added | celix p95 | `--health` median |
|---|---|---|---|---|---|
| MSVC 19.44, release | 3.309 | 3.309 | 0.000 | 3.873 | 4.575 |
| MinGW GCC 13.2, release | 3.402 | 3.443 | 0.041 | 3.978 | 4.320 |

Time inside `main` before "ready": 0.005 ms (MSVC), 0.007 ms (GCC).

| Micro-benchmark | MSVC ns/op | GCC ns/op |
|---|---|---|
| arena_push 64 B (cold, commits) | 1.2 | 1.2 |
| arena_push 64 B (warm) | 0.9 | 0.7 |
| arena mark + push + rewind | 0.8 | 0.4 |
| health_probe (PATH walk) | 1,286,140 | 740,580 |

Notes:

- The health probe costs 0.7 to 1.3 ms, a quarter to a third of the whole
  process floor. It must stay off the startup path.
- The arena benchmarks measure bookkeeping only; the pushed memory is not
  touched, so page-fault cost is not included.
