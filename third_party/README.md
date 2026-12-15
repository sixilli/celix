# Third-party code

Everything here is vendored: copied in unmodified, built from source by our
`CMakeLists.txt`, and linked statically. Each entry keeps its upstream
licence file beside it.

Rules:

- Do not edit vendored files. If a fix is needed, record the patch here.
- Vendored code is compiled with its own warning settings, not ours, and may
  use the C heap.
- To update: replace the files with those from the new tag, update the row
  below, rebuild, and run the tests.
- Our code includes third-party headers with angle brackets, and only from
  the packages allowed in `tools/check_rules.cmake`.

| Library | Version | Upstream | Licence | Files taken | Used by | For |
|---|---|---|---|---|---|---|
| utf8proc | 2.12.0 (commit `79cdd5ab`), Unicode 18.0.0 | https://github.com/JuliaStrings/utf8proc | MIT, plus the Unicode data licence (see `utf8proc/LICENSE.md`) | `utf8proc.c`, `utf8proc.h`, `utf8proc_data.c`, `LICENSE.md` | `core/grapheme` | Grapheme cluster boundaries, display width |
| libuv | 1.53.0 (commit `840404c`) | https://github.com/libuv/libuv | MIT; parts under BSD and ISC terms (see `libuv/LICENSE` and `libuv/LICENSE-extra`) | `include/`, `src/`, `CMakeLists.txt`, `configure.ac`, `libuv*.pc.in`, `LICENSE`, `LICENSE-extra` (docs, tests and tooling left out) | `platform/` | Event loop, timers, TTY, processes, file system |
| PCRE2 | 10.49, with the sljit it bundles under `deps/` | https://github.com/PCRE2Project/pcre2 | BSD 3-clause with the PCRE2 exception (see `pcre2/LICENCE.md`); sljit is BSD 2-clause (see `pcre2/deps/sljit/LICENSE`) | `src/` without its test, demo and grep programs; `deps/sljit`; `cmake/`, `CMakeLists.txt`, `configure.ac` (the build reads the version from it), `*.pc.in`, `pcre2-config.in`, `LICENCE.md`, `COPYING`, `AUTHORS.md` | `core/regex` | Regular expressions: search, and selecting by pattern |
| tree-sitter | 0.27.2 (commit `3fb7be4`) | https://github.com/tree-sitter/tree-sitter | MIT (see `tree-sitter/LICENSE`); the ICU headers it bundles under `lib/src/unicode` are under the Unicode licence beside them | `lib/include/`, `lib/src/` without `wasm-stdlib/` and the `.def` files, `LICENSE` | `syntax/` | Syntax trees and the queries run over them |
| tomlc17 | R261116 (commit `93f6a3e`, 2026-11-16) | https://github.com/cktan/tomlc17 | MIT (see `tomlc17/LICENSE`) | `tomlc17.c`, `tomlc17.h`, `LICENSE` | `editor/config` | Parsing `config.toml` |
| yyjson | 0.13.0 (commit `6447536`) | https://github.com/ibireme/yyjson | MIT (see `yyjson/LICENSE`) | `src/yyjson.c`, `src/yyjson.h` (as `yyjson.c`, `yyjson.h`), `LICENSE` | `lsp/client` | Reading and writing the JSON of the language-server protocol, in the client's own arenas |
| Lua | 5.4.9 (`lua-5.4.9.tar.gz`, sha256 `2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6`, as https://www.lua.org/ftp/ publishes it) | https://www.lua.org/ftp/lua-5.4.9.tar.gz | MIT (see `lua/LICENSE`, which is the notice at the end of `lua/src/lua.h`: the release has no licence file) | `src/*.c` and `src/*.h` without the two programs (`lua.c`, `luac.c`), `lua.hpp` and the `Makefile`; `LICENSE` written here from `lua.h` | `plugin/` | The interpreter plugins run in, on memory `mem/heap` gives it |

## Grammars

Under `grammars/<language>/`. Each is built into a shared library of its
own, never linked into celix, and put in the build's `runtime/grammars/`
with its query files in `runtime/queries/<language>/` (the `celix_grammar`
function in `CMakeLists.txt`). The same rules apply: unmodified, licence
beside it.

| Grammar | Version | Upstream | Licence | Files taken |
|---|---|---|---|---|
| c | 0.24.3 (commit `f3202ac`) | https://github.com/tree-sitter-grammars/tree-sitter-c | MIT (see `grammars/c/LICENSE`) | `src/parser.c`, `src/tree_sitter/`, `LICENSE` |

The commit is the one nvim-treesitter pins for C, since the highlight
query is theirs (below) and is written for it.

## Queries

Under `nvim-treesitter/queries/<language>/`, copied by the build into
`runtime/queries/<language>/` beside the queries written for celix
(`runtime/queries/` in the source tree, which win where both have a file).
The same rules apply: unmodified, licence beside them. None comes from
Helix.

| What | Version | Upstream | Licence | Files taken |
|---|---|---|---|---|
| Highlight, injection, indent and locals queries | `main`, commit `a7250f6` (2026-12-08) | https://github.com/nvim-treesitter/nvim-treesitter | Apache 2.0 (see `nvim-treesitter/LICENSE`) | `runtime/queries/<language>/highlights.scm`, `injections.scm` and `indents.scm` (as `queries/<language>/...`) for the eighteen languages of `runtime/languages.toml` (`markdown_inline` has no `indents.scm`), and for `ecma`, `jsx` and `html_tags`, which those of JavaScript, TypeScript, TSX and HTML add to; `locals.scm` of every one of those directories that has one (all but `css`, `markdown`, `markdown_inline`, `jsx` and `html_tags`); `LICENSE` |

Each query is written for one commit of its grammar: the `revision` in
nvim-treesitter's `lua/nvim-treesitter/parsers.lua`. To update: replace
the files with those of the new commit, set the `source` and `rev` of each
language in `runtime/languages.toml` (and the C grammar above) to what
that `parsers.lua` gives, then install the grammars into a spare runtime
directory and run the tests with `CELIX_TEST_GRAMMARS=1` (see
`tests/syntax/test_grammars.c`). `celix --health` names anything a query
lost in loading.

## Other things taken

| What | From | Licence | Where it is used |
|---|---|---|---|
| The sixteen colour values of the "One" dark scheme | vim-one, commit `187f5c8`, https://github.com/rakr/vim-one (which follows Atom's One Dark) | MIT (see `vim-one/LICENSE`) | `src/editor/theme.c`, the default theme. No file of vim-one is included; only the colours. |
