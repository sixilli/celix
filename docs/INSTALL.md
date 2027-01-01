# Installing celix and what it uses

## Quick install

**Linux / macOS** (installs into `~/.local`; pass `--prefix` or `--version` via `sh -s -- ...`):

```sh
curl -fsSL https://raw.githubusercontent.com/sixilli/celix/main/tools/install.sh | sh
```

**Windows (PowerShell)** (installs into `%LOCALAPPDATA%\Programs\celix` and adds it to your user `PATH`):

```powershell
irm https://raw.githubusercontent.com/sixilli/celix/main/tools/install.ps1 | iex
```

Both scripts download the release archive for your OS/architecture and verify its SHA-256 checksum before unpacking. If you prefer to install manually, grab the archive (or standalone `cx` / `cx.exe` binary) from [GitHub Releases](https://github.com/sixilli/celix/releases) and follow the steps below.

**Optional tools (install and add to `PATH`):** `cx` needs nothing else to run; it discovers each of these from `PATH` automatically:
- `rg` (ripgrep) — live project search (`space /`)
- Language servers (`clangd`, `rust-analyzer`, `gopls`, `pyright-langserver`, `typescript-language-server`, …) — LSP diagnostics, completions, `g d`, `K`
- `git` — diff gutter, blame, `:plugin-install`, and fetching extra grammars
- A C/C++ compiler (`zig`, `gcc`, `clang`, or `cl`) — compiling extra grammars (`cx --grammar install <lang>`); release archives already bundle 41 languages
- A clipboard tool (Linux only) — `wl-clipboard` (Wayland) or `xclip` / `xsel` (X11)

---

celix is one program and needs nothing else to run. A few things it can
do rely on other tools being installed; each is optional, and celix says
so when one is missing rather than failing.

| Tool | What it is for | Without it |
|---|---|---|
| A C compiler | Building extra/custom grammars (or building from source); release archives already bundle all 41 built-in grammars | All 41 bundled languages still work from a release archive; source builds only have C |
| git | Fetching extra/custom grammars and `:plugin-install` | The same |
| ripgrep (`rg`) | Global search, `space /` | That key says ripgrep is needed |
| A clipboard tool (Linux only) | The system clipboard | Yanking and pasting stay inside celix |
| A language server, per language | Diagnostics and go to definition (`] d`, `g d`) | Those keys say no server is running |

To see what celix has found on your machine:

```
cx --health
```

It lists each tool with the path it was found at, or `MISSING`.

## Installing celix

celix is installed as one directory: the program, and beside it a `runtime`
directory with the prebuilt grammars, the queries and the themes. celix finds
`runtime` from where its own file is, so the directory can be put anywhere
and moved later, as long as the two stay together.

### From a release archive

Each release has one archive (with all 41 prebuilt grammars, queries, themes,
docs and licences) and one standalone executable per system, with a `.sha256`
file for each:

| System | Archive | Standalone binary | Needs |
|---|---|---|---|
| Windows, x86-64 | `celix-<version>-windows-x86_64.zip` | `cx-windows-x86_64.exe` | Nothing else: it uses only what Windows has |
| Linux, x86-64 | `celix-<version>-linux-x86_64.tar.gz` | `cx-linux-x86_64` | glibc 2.28 or later (Ubuntu 20.04, Debian 10, Fedora 28, RHEL 8 and newer) |
| Linux, ARM64 | `celix-<version>-linux-arm64.tar.gz` | `cx-linux-arm64` | glibc 2.28 or later |
| macOS, Apple silicon | `celix-<version>-macos-arm64.tar.gz` | `cx-macos-arm64` | Nothing else |

To check a download against its `.sha256` file, in the directory that has
both:

```
sha256sum -c celix-<version>-linux-x86_64.tar.gz.sha256       # Linux
shasum -a 256 -c celix-<version>-macos-arm64.tar.gz.sha256    # macOS
Get-FileHash celix-<version>-windows-x86_64.zip               # Windows: compare by eye
```

**Windows.** Unpack the zip where you keep programs, then add the
directory that holds `cx.exe` to your `PATH` (Settings, "Edit
environment variables for your account"):

```
Expand-Archive celix-<version>-windows-x86_64.zip -DestinationPath $env:LOCALAPPDATA\Programs
```

That gives `%LOCALAPPDATA%\Programs\celix-<version>-windows-x86_64\`, with
`cx.exe`, `runtime\`, `docs\` (these pages), `LICENSE` and `licenses\`
(those of what celix is built from).

**Linux and macOS.** The archive is laid out the way `/usr/local` and
`~/.local` are, so it can be unpacked over one of them:

```
mkdir -p ~/.local
tar xzf celix-<version>-linux-x86_64.tar.gz -C ~/.local --strip-components=1
```

That gives `~/.local/bin/cx`, which most systems already have on `PATH`,
with the program itself and `runtime/` in `~/.local/lib/celix/`, and these
pages and the licences in `~/.local/share/doc/celix/`. `bin/cx` is a
link to `../lib/celix/cx`. To keep celix in a directory of its own
instead, unpack it there and link to it from a directory on `PATH`:

```
tar xzf celix-<version>-linux-x86_64.tar.gz -C /opt
ln -s /opt/celix-<version>-linux-x86_64/bin/cx ~/bin/cx
```

On macOS, a file downloaded with a browser is marked as coming from the
internet, and macOS will not run an unsigned program so marked. Take the
mark off the archive before unpacking it:

```
xattr -d com.apple.quarantine celix-<version>-macos-arm64.tar.gz
```

**Then, on any system,** `cx --health` shows what was installed and
what it found: under `syntax`, the second `runtime` line is the installed
directory, and `grammars` lists all 41 bundled languages.

To remove celix, delete what was unpacked. Your own settings are not
there: they are in `%APPDATA%\celix` on Windows and `~/.config/celix`
elsewhere.

The release archives bundle prebuilt grammars for all 41 built-in
languages (alongside their licences in `licenses/grammars/`), so no C
compiler is needed for them. Installing additional or custom languages is
described in "Installing grammars" below and uses a C compiler and git.

### From source

This needs a C11 compiler (GCC, Clang or MSVC), CMake 3.21 or later and
Ninja. The vendored libraries are built with it; nothing is downloaded.

```
cmake --preset release
cmake --build --preset release
cmake --install build/release --prefix ~/.local --strip
```

With MSVC on Windows, through the wrapper that finds Visual Studio:

```
tools\msvc.cmd cmake --preset msvc-release
tools\msvc.cmd cmake --build --preset msvc-release
cmake --install build\msvc-release --prefix "%LOCALAPPDATA%\Programs\celix"
```

What is installed is what an archive holds, under the prefix: on Windows
`cx.exe`, `runtime\`, `docs\`, `LICENSE` and `licenses\` directly in
it; elsewhere `bin/cx`, `lib/celix/` and `share/doc/celix/`. The build
directory is not needed afterwards. `install_manifest.txt` in the build
directory lists every file installed, for removing them.

To make the archive itself, which is written to `build/release/package/`:

```
cmake --build --preset release --target package
```

`bash tools/install_check.sh <prefix>` copies an installed celix somewhere
else and runs it there with an empty home directory, to check that it
needs nothing from the build.

## A C compiler

Grammars are distributed as source, and celix compiles one the first time
you install it. Any of the compilers below will do. celix uses the one the
`CC` environment variable names, or else the first it finds on `PATH` of
`cl` (Windows), `cc`, `gcc`, `clang`, `zig`.

After installing a compiler, open a new terminal so that `PATH` is up to
date, then check with `cx --health`: the `compiler` line shows what will
be used.

### Windows

Pick one. They are listed from least setup to most.

**Zig** is the simplest: one download, nothing to configure. It contains a
complete C compiler, which celix uses as `zig cc`.

```
winget install zig.zig
```

**GCC (MinGW-w64)** is the usual GNU compiler, built for Windows. WinLibs
is one way to get it:

```
winget install BrechtSanders.WinLibs.POSIX.UCRT
```

**Visual Studio Build Tools** is Microsoft's compiler. Install it, choosing
the "Desktop development with C++" workload when the installer asks:

```
winget install Microsoft.VisualStudio.2022.BuildTools
```

It only works from its own command prompt, which sets the variables it
finds its libraries by. Start celix from "x64 Native Tools Command Prompt
for VS 2022" (or "Developer PowerShell for VS 2022") when installing
grammars. From an ordinary terminal celix passes it over, since it would
fail to link; if it is the only compiler you have, `cx --health` will
say none was found.

If you have more than one and want a particular one, name it:

```
$env:CC = "zig"          # this terminal only
setx CC zig              # from now on, in new terminals
```

### macOS

Apple's command line tools include a C compiler (`cc`, which is clang) and
git:

```
xcode-select --install
```

### Linux

Use your distribution's packages. These also install git:

```
sudo apt install build-essential git      # Debian, Ubuntu
sudo dnf install gcc git                  # Fedora
sudo pacman -S base-devel git             # Arch
```

## A C++ compiler

A few grammars have a part written in C++ (`src/scanner.cc`). Building one
needs a C++ compiler as well as the C compiler: the one the `CXX`
environment variable names, or else the first found on `PATH` of `cl`
(Windows, from its own command prompt), `c++`, `g++`, `clang++`, `zig`.
The compilers above include one, but a `gcc` alone may not: on Debian and
Ubuntu `build-essential` has `g++`, on Fedora it is `gcc-c++`. Without one,
installing such a grammar says so and the rest of celix is unaffected;
`cx --health` shows which C++ compiler will be used.

## git

Windows:

```
winget install Git.Git
```

On macOS it comes with the command line tools above; on Linux it is in the
commands above.

## ripgrep

```
winget install BurntSushi.ripgrep.MSVC    # Windows
brew install ripgrep                      # macOS, with Homebrew
sudo apt install ripgrep                  # Debian, Ubuntu
sudo dnf install ripgrep                  # Fedora
sudo pacman -S ripgrep                    # Arch
```

## A clipboard tool (Linux)

Windows and macOS need nothing. On Linux celix uses whichever of these it
finds: `wl-copy` and `wl-paste` (Wayland), `xclip` or `xsel` (X11).

```
sudo apt install wl-clipboard             # Wayland
sudo apt install xclip                    # X11
```

## Language servers

Each language uses the server named for it in `languages.toml`; celix
starts it when a file of that language is shown, if it is on PATH.
`cx --health` lists each language's server and whether it was found.
Install the ones for the languages you use; most come with the
language's own tools:

| Language | Server | How to get it |
|---|---|---|
| C, C++ | `clangd` | `winget install LLVM.clangd`, `brew install llvm` (then put its `bin` on PATH), `sudo apt install clangd` |
| Rust | `rust-analyzer` | `rustup component add rust-analyzer` |
| Go | `gopls` | `go install golang.org/x/tools/gopls@latest` |
| Python | `pyright-langserver` | `npm install -g pyright` |
| JavaScript, TypeScript | `typescript-language-server` | `npm install -g typescript-language-server typescript` |
| HTML, CSS, JSON | `vscode-html-language-server` and the others | `npm install -g vscode-langservers-extracted` |
| Bash | `bash-language-server` | `npm install -g bash-language-server` |
| Lua | `lua-language-server` | its releases page, or `brew install lua-language-server` |
| TOML | `taplo` | `cargo install taplo-cli --locked` |
| Zig | `zls` | its releases page, matching your Zig |
| Java | `jdtls` | its releases page, or `brew install jdtls` |
| OCaml | `ocamllsp` | `opam install ocaml-lsp-server` |

The ones installed with npm need Node.js. On Windows npm installs them
as `.cmd` files, which celix runs through the command interpreter.

To use another server, or the same one with other arguments, put a
`languages.toml` of your own in your runtime directory (beside
`config.toml`) naming the language again:

```toml
[python]
language-server = ["pylsp"]
```

Note that naming a language again replaces what is said of it: give its
`file-types` too, and its grammar's `source` and `rev` if you want to
keep installing that.

## Installing grammars

With a compiler and git in place:

```
cx --grammar install rust python         # the languages named
cx --grammar install                     # every language celix knows
```

or, in the editor, `:grammar-install rust`. Opening a file whose language
has no grammar installed prompts to install it (`Yes`, `No`, or
`No (don't ask again)`; controlled by `grammar-prompt` under `[editor]`).

Grammars are installed for your user, into the `runtime` directory beside
your `config.toml` (`%APPDATA%\celix\runtime` on Windows,
`~/.config/celix/runtime` elsewhere). `cx --health` lists which are
installed and which are not.

A language of your own, or one celix does not come with, is added the way
[LANGUAGES.md](LANGUAGES.md) says.

A grammar is code that celix loads and runs. celix only fetches the ones
its list of languages names, each at an exact commit; if you add entries
of your own to `languages.toml`, they are yours to vouch for.

## What has been tried, and what has not

So that you know how far to trust this page:

- **Installing celix**: the Windows archive (built with MSVC) and the
  Linux archive (built on Ubuntu 22.04) have each been unpacked somewhere
  else and run there, with the build directory out of the way; so has an
  install from source with GCC on both. The macOS archive is made and
  run by the project's continuous integration only; no one has yet used
  it on a Mac, and the note on the quarantine mark above is what Apple
  documents, not something tried here. No Linux other than Ubuntu 22.04
  has been tried: the list of distributions is of those whose glibc is
  2.34 or later.
- **Windows 11**: building grammars has been run with Zig 0.13, with GCC
  (a MinGW-w64 build), and with Visual Studio Build Tools 2022 from its
  command prompt. The `winget` package names above have been checked to
  exist; the WinLibs package itself has not been installed and tried.
- **Ubuntu 22.04** (under WSL): run with the distribution's GCC and git.
- **Fedora, Arch**: the package names are the usual ones and have not been
  tried.
- **macOS**: nothing here has been run on a Mac.
- **Language servers**: `clangd` 17 (from `winget install LLVM.clangd`)
  has been run on Windows; `rust-analyzer` from rustup has been found by
  `cx --health` but not yet used on a project. The other commands in
  that table are the ones each project documents, and have not been
  tried here.
