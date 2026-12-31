# Adding a language

celix colours a file, finds its text objects and indents it by a tree-sitter
grammar and a few query files. It comes with forty-one languages. This page
is for any other: one of the many nvim-treesitter has a grammar for, or
your own.

You need three things.

1. A section for the language in your `languages.toml`.
2. Its grammar, built and installed.
3. Its queries, which say what to colour.

`celix --grammar install <name>` does the second and third together, once
the first is written.

## 1. The section

Your own `languages.toml` lives in your runtime directory (the second one
`celix --health` lists, `runtime` beside your `config.toml`). It is read
after the one celix comes with, so it can add languages and change those
there. Naming one of celix's languages changes only the keys you give;
the rest stay as celix has them ([CONFIGURATION.md](CONFIGURATION.md#languages)
says how tables and empty lists count).

```toml
[zig2]
file-types = ["zz"]
comment-token = "//"
```

The name is small letters, digits, `-` and `_`. It names the grammar's
file and the directory of its queries. `file-types`, `file-names` and
`shebangs` say which files are in the language; the top of celix's own
`languages.toml` lists everything else a section may hold (indent
settings, language servers, comment tokens).

## 2. Where the grammar comes from

Say one of three things. Each is a way to give `celix --grammar install
<name>` what it needs.

**Say nothing: nvim-treesitter's list.** A section with no `source` and
no `path` is looked up in nvim-treesitter's list of grammars (`parsers.lua`),
at the commit celix pins. Its grammar and its queries are both taken from
there, written for each other. The name has to be the one that list uses.

```toml
[ada]
file-types = ["adb", "ads"]
```

```
celix --grammar install ada
```

or `:grammar-install ada` in the editor. That fetches nvim-treesitter once
(it is kept under `grammars/sources/`) and then the grammar. A grammar
that nvim-treesitter makes with `tree-sitter generate` (its repository has
no `src/parser.c`) cannot be built by celix, which does not run that tool:
celix says so.

**A repository and a commit.**

```toml
[mylang]
file-types = ["ml2"]
source = "https://github.com/someone/tree-sitter-mylang"
rev = "0123456789abcdef0123456789abcdef01234567"
path = "grammar"            # only if the grammar is not at the top
```

The commit is the whole 40 characters, on purpose: a grammar is code that
celix will run, so only exactly what you named is fetched. celix uses
the queries in the repository's `queries/` directory (or one beside the
grammar's `path`).

**A directory on your machine**, for a grammar you are writing:

```toml
[mylang]
file-types = ["ml2"]
path = "/home/me/src/tree-sitter-mylang"
```

With no `source`, `path` is the full path of the grammar, which is built
where it is, with the queries in its `queries/` directory. There is nothing
to fetch. Build again after each change to `src/parser.c`:
`celix --grammar build mylang`. A path that is not a full one is refused.

## 3. Where the queries come from

By default, from the grammar's repository, or from nvim-treesitter for a
language with no `source`. To take them from somewhere else, name it:

```toml
queries = { source = "https://github.com/someone/queries", rev = "<commit>", path = "mylang" }
```

`source` and `rev` are needed. `path` is the directory of the `.scm`
files in that repository, `queries` if not said. These queries win over
those beside the grammar.

Whichever way they arrive, they are put in `queries/<name>/` in your
runtime directory, except a file that another runtime directory already has
(celix's queries for the languages it comes with are written for the
commit it builds). A file you put there or changed yourself is never
replaced. Files named `highlights-*.scm` are added to the end of
`highlights.scm`.

You can also write them by hand. The files, all in `queries/<name>/`:

| File | What it is for |
|---|---|
| `highlights.scm` | colours |
| `textobjects.scm` | `m a f` and the like: captures `function.around`, `function.inside`, and the same for `class`, `parameter`, `comment`, `test`, `entry`, `markup` |
| `indents.scm` | how deep a new line is: `indent.begin`, `indent.end`, `indent.branch`, `indent.dedent`, `indent.align`, `indent.auto`, `indent.ignore`, `indent.zero` |
| `locals.scm` | where names are defined and used: `local.scope`, `local.reference`, `local.definition.<kind>` |
| `injections.scm` | text in another language: `injection.content`, `injection.language`, `(#set! injection.language "c")` |

## What a highlight query may use

celix reads queries written the way nvim-treesitter writes them.

**Capture names** are matched against the theme's scopes. The whole name is
tried, then without its last part, and so on: `@keyword.return` is
styled as `keyword` if the theme has nothing for it. The names celix knows
are `attribute`, `comment`, `constant`, `constant.builtin`, `constructor`,
`escape`, `function`, `function.builtin`, `function.special`, `keyword`,
`label`, `module`, `number`, `operator`, `property`, `punctuation`,
`string`, `string.special`, `tag`, `type`, `type.builtin`, `variable`,
`variable.builtin` and `variable.parameter`, and the other names
nvim-treesitter uses for the same things (`@boolean`, `@variable.member`,
`@function.method`, and so on). `@none` draws ordinary text over what a
larger node was given. `@spell`, `@nospell` and `@conceal` mean nothing.

**Conditions** on a pattern: `#eq?`, `#any-of?`, `#contains?`, `#match?`
(a regular expression), `#lua-match?` (a Lua pattern), `#has-parent?`,
`#has-ancestor?` and `#kind-eq?`, each also with `not-` in front. A
pattern with a condition celix does not know matches nothing, and
`--health` says so. `(#set! priority 95)` ranks a pattern against others
that mark the same text; the higher is drawn, and the usual is 100.

**Adding to another language's query**, in a comment line at the top of the
file:

```
; inherits: ecma,jsx
```

Those names are directories of queries (they need not be languages) and
each one's file of the same name goes ahead of this one. A name in
brackets, `(jsx)`, counts only in the file of the language being loaded.
nvim-treesitter's queries do this; the ones celix comes with cover `ecma`,
`jsx` and `html_tags`, and for another you install the language it
inherits from, or copy its file.

## Checking it

```
celix --health
```

lists the languages whose grammar loaded, those that are missing, and under
`queries` anything a query lost in loading: a pattern with a node type the
grammar does not have, a condition celix does not know, an `; inherits:` that
names nothing. It also shows the C compiler and the C++ compiler that would be
used. A query for a different commit of the grammar is the usual cause of a
lost pattern: use the one written for the commit you built.

## Compilers

Building needs a C compiler. A grammar with a part in C++ (`src/scanner.cc`)
needs a C++ compiler as well: `$CXX`, or the first found of `c++`, `g++`,
`clang++`, `zig` (and `cl` on Windows from its own command prompt).
Without one the install ends with a message that says which, and nothing
else is affected. [INSTALL.md](INSTALL.md) says how to get them.

## Several versions side by side

A grammar is kept per commit, so installing another commit of a language does
not overwrite the first:

```
runtime/grammars/sources/<name>@<commit>/     its source (the first 12 characters)
runtime/grammars/<name>@<commit>.so           what was built from it (.dll on Windows)
runtime/grammars/<name>.so                    the copy celix loads
```

Installing a commit builds its library if there is not one, and then makes
it the copy celix loads: change `rev` in `languages.toml`, install, and
restart. Going back to a commit built before takes only the copy, with no
compiler and no source. The queries are not kept per commit: they are
those of the last install.

Installs made before this, `grammars/sources/<name>` and
`grammars/<name>.so`, keep working. The old source directory is used for
the commit it is at. Installing a different commit replaces the loaded
library (the old one is not kept by commit), and leaves the old source
where it is. A library that is in use cannot be replaced on Windows: close
the other editors first.
