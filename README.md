# celix

A modal, selection-first terminal text editor in C, inspired in part by Helix and Kakoune.

Multiple selections, tree-sitter syntax highlighting and text objects (18 languages bundled in releases), LSP diagnostics/completions/hover/rename/formatting, live project search (`space /`) and glob-aware file picking (`space f f`), git diff and blame, persistent undo and crash recovery, single-file TOML configuration, and Lua 5.4 plugins.

## Goals

1. **Fast, and measurably so.** Sub-10 ms startup and tracked input latency on Windows, Linux, and macOS.
2. **Modular inside, extensible outside.** Strict layered C11 architecture; Lua plugins add commands, keys, marks, status items, and windows through a bounded API.
3. **Robust.** Every runtime failure is an explicit status code; errors in commands, plugins, or language servers never cost you a buffer.
4. **Predictable code.** Arena-allocated memory (zero heap calls in editor code), one home per subject, and structural rules enforced by the build.

## Quick start

Grab a prebuilt release archive (see [docs/INSTALL.md](docs/INSTALL.md)) or build from source:

```sh
cmake --preset release
cmake --build --preset release
celix --health
```

Open files from your terminal:

```sh
celix main.c                  # open a file (or create on save)
celix +40 main.c              # jump to line 40
cmd | celix                   # read stdin into a buffer
```

### Essential keys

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
