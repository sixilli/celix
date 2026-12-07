// Languages file: reading languages.toml, the list of languages the editor
// knows (their names, file types, and where their grammars come from).
//
//   [rust]
//   file-types = ["rs"]
//   source = "https://github.com/tree-sitter/tree-sitter-rust"
//   rev = "77a3747266f4d621d0757825e6b11edcbf991ca5"
//
// The format is described at the top of runtime/languages.toml. Every
// runtime directory may have one. They are read from the last directory
// searched to the first, each laid over what came before, so that a
// user's file adds to the one celix comes with and can change its entries.
#ifndef CELIX_EDITOR_LANGUAGES_FILE_H
#define CELIX_EDITOR_LANGUAGES_FILE_H

#include "base/base.h"
#include "mem/arena.h"
#include "syntax/language.h"

// What was wrong with the files, if anything: how many things, and the
// first of them, with its file and line, in words for the user.
typedef struct LanguagesFileReport {
    isize problems;
    char first[240];
} LanguagesFileReport;

// Applies TOML text to the languages. An entry with something wrong in it
// is passed over and counted in `report`; the rest are added. `file` is
// named in what is reported. Fails only if memory runs out.
MUST_CHECK Status languages_file_apply(Languages *l, Arena *scratch, Str file, Str toml,
                                       LanguagesFileReport *report);

// Reads languages.toml from each of the runtime directories `l` has, in
// the order described above. A directory without one is passed over; with
// none anywhere, there are no languages, and `report` says so.
MUST_CHECK Status languages_file_load(Languages *l, Arena *scratch, LanguagesFileReport *report);

#endif
