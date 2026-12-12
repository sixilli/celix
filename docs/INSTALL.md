# Installing celix and what it uses

celix is one program and needs nothing else to run. A few things it can
do rely on other tools being installed; each is optional, and celix says
so when one is missing rather than failing.

| Tool | What it is for | Without it |
|---|---|---|
| A C compiler | Building grammars, which give syntax colours and text objects for a language | Only C is coloured (its grammar comes with celix) |
| git | Fetching a grammar's source | The same |
| ripgrep (`rg`) | Global search, `space /` | That key says ripgrep is needed |
| A clipboard tool (Linux only) | The system clipboard | Yanking and pasting stay inside celix |
| A language server, per language | Diagnostics and go to definition (`] d`, `g d`) | Those keys say no server is running |

To see what celix has found on your machine:

```
celix --health
```

It lists each tool with the path it was found at, or `MISSING`.

There are no packaged releases of celix yet: it is built from source, as
the README's "Building" section describes.

## A C compiler

Grammars are distributed as source, and celix compiles one the first time
you install it. Any of the compilers below will do. celix uses the one the
`CC` environment variable names, or else the first it finds on `PATH` of
`cl` (Windows), `cc`, `gcc`, `clang`, `zig`.

After installing a compiler, open a new terminal so that `PATH` is up to
date, then check with `celix --health`: the `compiler` line shows what will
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
fail to link; if it is the only compiler you have, `celix --health` will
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
`celix --health` shows which C++ compiler will be used.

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
`celix --health` lists each language's server and whether it was found.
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
celix --grammar install rust python      # the languages named
celix --grammar install                  # every language celix knows
```

or, in the editor, `:grammar-install rust`. Opening a file whose language
has no grammar tells you the command to use.

Grammars are installed for your user, into the `runtime` directory beside
your `config.toml` (`%APPDATA%\celix\runtime` on Windows,
`~/.config/celix/runtime` elsewhere). `celix --health` lists which are
installed and which are not.

A language of your own, or one celix does not come with, is added the way
[LANGUAGES.md](LANGUAGES.md) says.

A grammar is code that celix loads and runs. celix only fetches the ones
its list of languages names, each at an exact commit; if you add entries
of your own to `languages.toml`, they are yours to vouch for.

## What has been tried, and what has not

So that you know how far to trust this page:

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
  `celix --health` but not yet used on a project. The other commands in
  that table are the ones each project documents, and have not been
  tried here.
