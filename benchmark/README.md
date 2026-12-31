# `cx` vs `hx` Startup Benchmark

A reproducible, apples-to-apples startup benchmark comparing `cx` (celix) and `hx` (Helix) on real terminal **time-to-first-rendered-frame**.

This is purely a litmus test and should not be taken seriously. It loosely serves as a proof of concept so I can say celix feels responsive with some proof. :)

## Files

- `pty_bench.c` — Small standalone C harness (Windows ConPTY and POSIX `forkpty`) that spawns an editor in a 120×40 pseudo-terminal and times how long it takes for actual rendered frame text to appear.
- `run.ps1` — Windows runner script (compiles `pty_bench.c` into `build/benchmark/` and runs all scenarios).
- `run.sh` — Linux / macOS runner script.

## Running it

Build a release binary of `cx` first (see the root [README.md](../README.md)), make sure `hx` is on `PATH`, and run from the repository root:

**Windows (PowerShell):**

```powershell
powershell -ExecutionPolicy Bypass -File benchmark\run.ps1
```

Optional overrides: `-Cx path\to\cx.exe -Hx path\to\hx.exe -Runs 40 -Warmup 3`.

**Linux / macOS:**

```sh
sh benchmark/run.sh
```

Optional overrides: `CX=/path/to/cx HX=/path/to/hx RUNS=40 WARMUP=3 sh benchmark/run.sh`.

## Methodology

Because Helix does not have an `--exit-when-ready` flag (and both editors require a real TTY to render), both editors are timed through the same interactive pseudo-terminal path:

1. **Create the PTY before starting the timer:** Pipes and the pseudo-terminal (Windows `CreatePseudoConsole` or POSIX `forkpty`, 120×40) are set up so PTY creation overhead is excluded on Windows and identical for both editors.
2. **Start the clock at process launch:** Timed with `QueryPerformanceCounter` on Windows and `CLOCK_MONOTONIC` on POSIX.
   - On Windows, `STARTUPINFOEXW` attaches `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` and sets `STARTF_USESTDHANDLES` with `NULL` handles so the child binds to the ConPTY rather than inheriting the harness's redirected pipes.
3. **Wait for rendered buffer/status text (not just terminal setup escapes):**
   - Output bytes are read continuously (`PeekNamedPipe` + `ReadFile` with `Sleep(0)` on Windows to avoid 15.6 ms timer granularity; `poll` + `read` on POSIX).
   - ANSI escape sequences (CSI/OSC/DCS) are stripped on the fly so syntax-highlighting colour codes inserted between tokens do not break matching.
   - The timer stops the moment a marker string from the first rendered frame appears:
     - Empty buffer: `"NOR"` (both `cx` and `hx` draw `NOR` on the status line)
     - Plain text (`LICENSE`): `"Apache License"`
     - C source (`src/editor/command.c`): `"editor/command.h"`
     - Markdown (`README.md`): `"selection-first"`
4. **Teardown and sampling:** Once the marker appears, the child process is terminated and the PTY closed. Each scenario runs **3 discarded warmup iterations** (warming OS file and DLL caches), followed by **30–40 measured runs**, reporting median and p95.
5. **CLI floor (`--version`):** Measured separately using `bench/startup.c` (`startup_bench -n 50`, 5 warmups), timing process creation through process exit with stdio redirected to `NUL` / `/dev/null`.

## Notes for a fair comparison

- **Release builds:** Always compare release binaries (`msvc-release` on Windows or `release` on Linux/macOS).
- **Grammars & config:** The results below were measured with the machine's normal config and matching tree-sitter grammars installed (`c`, `markdown`, and `markdown_inline` installed for both `cx` and `hx`). A fresh `cx` source build without extra grammars installed will open `README.md` even faster (~12 ms) because no Markdown grammar loads; install the grammars (`cx --grammar install markdown markdown_inline`) for an apples-to-apples syntax-highlighted test.
- **Warm cache:** Warmup runs measure typical repeated launches during active development rather than cold-boot disk reads.

## Results

### Startup: `cx` vs `hx` (Windows, ConPTY time-to-first-frame)

Measured on Windows comparing `cx` (MSVC release, 3.1 MB) against `hx` (Helix 24.07, 22.9 MB). Timed from process creation until rendered buffer/status text arrives on a real Windows ConPTY (`n = 30–40`, 3 warmups):

| Scenario | `cx` median (p95) | `hx` median (p95) | Speedup |
|---|---:|---:|---:|
| **Empty buffer** | **11.7 ms** (12.3 ms) | 43.2 ms (49.2 ms) | **3.7× faster** |
| **Plain text (`LICENSE`)** | **13.2 ms** (14.3 ms) | 103.2 ms (108.1 ms) | **7.8× faster** |
| **C source (`command.c`, 243 KB)** | **87.9 ms** (92.9 ms) | 202.3 ms (215.3 ms) | **2.3× faster** |
| **Markdown (`README.md`, 4 KB)** | **108.6 ms** (112.9 ms) | 187.4 ms (198.3 ms) | **1.7× faster** |
| **CLI floor (`--version`, `n = 50`)** | **3.7 ms** | 8.7 ms | **2.4× faster** |
