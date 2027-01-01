# celix

![Editor Screenshot](screenshot.png)

A modal, selection-first terminal text editor in C, inspired in part by NeoVim, Helix and Kakoune.

## Quick install

**Linux / macOS** (downloads the latest release archive with all 41 prebuilt grammars, verifies SHA-256, and installs into `~/.local`):

```sh
curl -fsSL https://raw.githubusercontent.com/sixilli/celix/main/tools/install.sh | sh
```

**Windows (PowerShell)** (downloads, verifies SHA-256, installs into `%LOCALAPPDATA%\Programs\celix`, and adds it to your user `PATH`):

```powershell
irm https://raw.githubusercontent.com/sixilli/celix/main/tools/install.ps1 | iex
```

Or download a release archive (or standalone `cx` / `cx.exe` binary) manually from [GitHub Releases](https://github.com/sixilli/celix/releases) and unpack it (keep `runtime/` beside `cx` when using an archive).

**Optional tools on `PATH`:** `cx` runs standalone with zero dependencies and picks these up from `PATH` automatically when installed:
- `rg` (ripgrep) — live project search (`space /`)
- Language servers (`clangd`, `rust-analyzer`, `gopls`, `pyright-langserver`, `typescript-language-server`, …) — LSP diagnostics, completions, `g d`, `K`
- `git` — diff gutter, blame, `:plugin-install`, and fetching extra grammars
- C/C++ compiler (`zig`, `gcc`, `clang`, or `cl`) — compiling extra grammars (`cx --grammar install <lang>`); release archives already bundle 41 languages
- Linux clipboard helper — `wl-clipboard` (Wayland) or `xclip` / `xsel` (X11)

Verify your setup and open files:

```sh
cx --health                   # check runtime, grammars, and optional tools on PATH
cx --edit-config              # open config.toml directly
cx main.c                     # open a file (or create on save)
cx +40 main.c                 # jump to line 40
cmd | cx                      # read stdin into a buffer
```

See [docs/INSTALL.md](docs/INSTALL.md) for per-OS package manager commands.

## Building from source

Requires a C11 compiler (GCC, Clang, or MSVC), CMake 3.21+, and Ninja. All library dependencies are vendored; nothing is downloaded during the build.

```sh
cmake --preset release
cmake --build --preset release
cmake --install build/release --prefix ~/.local --strip
```

On Windows with MSVC:

```bat
tools\msvc.cmd cmake --preset msvc-release
tools\msvc.cmd cmake --build --preset msvc-release
cmake --install build\msvc-release --prefix "%LOCALAPPDATA%\Programs\celix"
```

Installing grammars for syntax highlighting and additional language features.
```
# All languages
cx --grammar install

# Single language
cx --grammar install go
```

Source builds include the C grammar out of the box. To fetch and compile the remaining built-in grammars (requires `git` and a C/C++ compiler on `PATH`), run `cx --grammar install`.

## Essential keys

| Keys | Action |
|---|---|
| `i` / `a` / `o` | Enter insert mode (before, after, new line below) |
| `esc` | Return to normal mode / collapse selections |
| `v` | Toggle select mode (motions extend the selection) |
| `w` / `x` | Select next word / select whole line |
| `d` / `c` / `y` / `p` | Delete, change, yank, paste selection |
| `u` / `U` | Undo / redo |
| `space space` | Command palette (all commands and bindings) |
| `space f f` | Find file (fuzzy or glob, e.g. `*.go`) |
| `space /` | Live project search (needs `rg`) |
| `space b b` | Switch open buffer |
| `g d` / `K` | Go to definition / hover docs (LSP) |
| `:w` / `:q` / `:wq` | Save / quit / save and quit |

Press `space`, `g`, `m`, `z`, `[`, `]`, or `C-w` to see available bindings in the live hint box.

## Documentation

### Using celix

- [Getting started & keybind quick reference](docs/GETTING_STARTED.md) — modes, select-then-act motions, multiple selections, `space` menu, pickers, `:s`
- [Default keymap reference](docs/KEYS.md) — every default binding across all modes
- [Configuration & custom keybinds](docs/CONFIGURATION.md) — `config.toml`, rebinding keys, themes, language servers
- [Settings reference](docs/SETTINGS.md) — every `[editor]` option, values, and defaults
- [Installation & external tools](docs/INSTALL.md) — release archives, grammars, LSP servers, `rg`, clipboard tools
- [Languages & grammars](docs/LANGUAGES.md) — `languages.toml`, tree-sitter queries, adding languages
- [Lua plugin API](docs/PLUGINS.md) — writing plugins and `celix.*` API reference
- [Troubleshooting](docs/TROUBLESHOOTING.md) — crash recovery, terminal keys, colours, LSP diagnostics

### Development

- [Development & architecture](docs/DEVELOPMENT.md) — design decisions, memory and threading model, performance targets, building, testing, and packaging
- [Coding rules](AGENTS.md) — layering, naming, error handling, and portability rules enforced by CI
- [Roadmap](ROADMAP.md) — feature status and checklist
- [Benchmarks](bench/results.md) — recorded startup and microbenchmark numbers
- [License](LICENSE)
