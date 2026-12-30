#include "core/args.h"

#include <string.h>

#include "core/number.h"
#include "core/str.h"

// The digits of `digits` as a number of at least 1 that fits in an i32.
static bool parse_count(Str digits, i32 *out) {
    isize n;
    *out = 0;
    if (number_parse_count(digits, &n) != CX_OK || n == 0) return false;
    *out = (i32)n;
    return true;
}

bool args_split_position(Str name, Str *out_file, i32 *out_line, i32 *out_column) {
    i32 numbers[2] = {0, 0};
    int found = 0;
    isize end = name.len;

    *out_file = (Str){0};
    *out_line = 0;
    *out_column = 0;
    while (found < 2) {
        isize start = end;
        while (start > 0 && name.ptr[start - 1] >= '0' && name.ptr[start - 1] <= '9') start--;
        if (start == end || start < 2 || name.ptr[start - 1] != ':') break;
        if (!parse_count((Str){name.ptr + start, end - start}, &numbers[found])) break;
        found++;
        end = start - 1;
    }
    if (found == 0) return false;
    *out_file = (Str){name.ptr, end};
    *out_line = numbers[found - 1];
    *out_column = found == 2 ? numbers[0] : 0;
    return true;
}

Status args_parse(int argc, char **argv, Args *out, Err *err) {
    bool options = true;
    int i;
    *out = (Args){0};
    out->files = argv + 1;
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!options) {
            out->files[out->file_count++] = argv[i];
        } else if (strcmp(arg, "--") == 0) {
            options = false;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            out->help = true;
        } else if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) {
            out->version = true;
        } else if (strcmp(arg, "--health") == 0) {
            out->health = true;
        } else if (strcmp(arg, "--edit-config") == 0) {
            out->edit_config = true;
        } else if (strcmp(arg, "--settings") == 0) {
            out->settings = true;
        } else if (strcmp(arg, "--keys") == 0) {
            out->keys = true;
        } else if (strcmp(arg, "--startup-time") == 0) {
            out->startup_time = true;
        } else if (strcmp(arg, "--grammar") == 0) {
            if (i + 1 >= argc) return ERR(err, CX_ERR_INVALID_ARG, "%s needs fetch, build or install", arg);
            i++;
            out->grammar = str_from_cstr(argv[i]);
        } else if (strcmp(arg, "--plugin") == 0) {
            if (i + 1 >= argc) return ERR(err, CX_ERR_INVALID_ARG, "%s needs install", arg);
            i++;
            out->plugin = str_from_cstr(argv[i]);
        } else if (strcmp(arg, "--vsplit") == 0) {
            out->split = ARGS_SPLIT_VERTICAL;
        } else if (strcmp(arg, "--hsplit") == 0) {
            out->split = ARGS_SPLIT_HORIZONTAL;
        } else if (strcmp(arg, "--exit-when-ready") == 0) {
            out->exit_when_ready = true;
        } else if (strcmp(arg, "--config") == 0 || strcmp(arg, "-c") == 0) {
            if (i + 1 >= argc) return ERR(err, CX_ERR_INVALID_ARG, "%s needs a file name", arg);
            i++;
            out->config = str_from_cstr(argv[i]);
        } else if (strcmp(arg, "--log") == 0) {
            if (i + 1 >= argc) return ERR(err, CX_ERR_INVALID_ARG, "%s needs a file name", arg);
            i++;
            out->log = str_from_cstr(argv[i]);
        } else if (strcmp(arg, "--verbose") == 0) {
            out->verbose++;
        } else if (arg[0] == '-' && arg[1] == 'v' && strspn(arg + 1, "v") == strlen(arg + 1)) {
            out->verbose += (i32)strlen(arg + 1);
        } else if (strcmp(arg, "-") == 0) {
            out->read_stdin = true;
        } else if (arg[0] == '-') {
            return ERR(err, CX_ERR_INVALID_ARG, "unknown option '%s' (try --help)", arg);
        } else if (arg[0] == '+' && arg[1] != 0 && strspn(arg + 1, "0123456789") == strlen(arg + 1)) {
            if (!parse_count(str_from_cstr(arg + 1), &out->line)) {
                return ERR(err, CX_ERR_INVALID_ARG, "'%s' is not a line number that can be used", arg);
            }
        } else {
            // Never ahead of `i`: what is overwritten has been read.
            out->files[out->file_count++] = argv[i];
        }
    }
    return CX_OK;
}
