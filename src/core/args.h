// The command line, read: options, the names of files, and where in a file to
// start. Pure: it takes the argument array and fills a struct; what the
// names refer to on disk is for the caller to find out.
#ifndef CELIX_CORE_ARGS_H
#define CELIX_CORE_ARGS_H

#include "base/base.h"

// How the files named are shown: --vsplit and --hsplit give each its own
// window, side by side or one above the other.
typedef enum ArgsSplit { ARGS_SPLIT_NONE, ARGS_SPLIT_VERTICAL, ARGS_SPLIT_HORIZONTAL } ArgsSplit;

typedef struct Args {
    bool help;
    bool version;
    bool health;
    bool edit_config;     // --edit-config: open the configuration file for editing
    bool settings;        // --settings: print the settings reference
    bool keys;            // --keys: print the keys reference
    bool startup_time;
    bool exit_when_ready; // for benchmarks: stop once the first frame is up
    bool read_stdin;      // "-" was named: take text from standard input
    Str grammar;          // --grammar's verb: fetch, build or install
    Str plugin;           // --plugin's verb: install
    Str config;           // a configuration file to use instead of the usual one
    Str log;              // a file to log to instead of the usual one
    i32 verbose;          // how many times -v was given: each makes the log say more
    char **files;         // the names given, in order (for --grammar, the languages; for --plugin, the plugins)
    int file_count;
    i32 line;             // +N: the line to start on in the first file; 0 if not given
    ArgsSplit split;      // of --vsplit and --hsplit, the one given last
} Args;

// Reads `argv[1..argc)`. The names that are not options are gathered at the
// front of `argv` itself, in order, and `out->files` points there. `--` ends
// the options: every argument after it is a name, even one that begins with
// '-' or '+'. A lone "-" asks for standard input. "-v", "--verbose" and
// "-vv" (two at once) count towards `verbose`. "+N" (digits only) gives
// the line to start on. CX_ERR_INVALID_ARG, with the reason in `err`, for an
// unknown option, an option missing its value, or a "+N" that is too large.
MUST_CHECK Status args_parse(int argc, char **argv, Args *out, Err *err);

// Reads a position from the end of a file name: "name:12" or "name:12:3",
// the line and then the column, both counted from 1. On success `*out_file`
// is the name without it and the numbers are set (`*out_column` is 0 when
// there is none); on failure everything is left empty and false is
// returned. Whether the whole of `name` is a file that exists is not asked
// here: a caller that finds it does should not call this.
bool args_split_position(Str name, Str *out_file, i32 *out_line, i32 *out_column);

#endif
