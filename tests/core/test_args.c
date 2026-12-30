#include "core/args.h"

#include "core/str.h"
#include "test.h"

// Parses `line`, a command line written with single spaces. The argument
// strings are kept in static storage, as `a.files` points into them.
static Status parse(const char *line, Args *a, Err *err) {
    static char text[256];
    static char program[] = "celix";
    static char *argv[16];
    int argc = 1;
    char *p;
    snprintf(text, sizeof text, "%s", line);
    argv[0] = program;
    for (p = strtok(text, " "); p && argc < 15; p = strtok(NULL, " ")) argv[argc++] = p;
    argv[argc] = NULL;
    return args_parse(argc, argv, a, err);
}

void test_args(void) {
    Args a;
    Err err = {0};
    Str file;
    i32 line, column;

    CHECK(parse("a.c --exit-when-ready b.c -c x.toml -", &a, &err) == CX_OK);
    CHECK(a.exit_when_ready && a.read_stdin && a.line == 0);
    CHECK(a.file_count == 2 && strcmp(a.files[0], "a.c") == 0 && strcmp(a.files[1], "b.c") == 0);
    CHECK(str_eq(a.config, S("x.toml")));

    CHECK(parse("--log l.txt -v a.c -vv --verbose", &a, &err) == CX_OK);
    CHECK(str_eq(a.log, S("l.txt")) && a.verbose == 4 && a.file_count == 1);
    CHECK(parse("-vx", &a, &err) == CX_ERR_INVALID_ARG);
    CHECK(parse("--log", &a, &err) == CX_ERR_INVALID_ARG);

    CHECK(parse("-- -x +3 --help", &a, &err) == CX_OK);
    CHECK(!a.help && !a.read_stdin && a.line == 0 && a.file_count == 3);
    CHECK(strcmp(a.files[0], "-x") == 0 && strcmp(a.files[1], "+3") == 0 &&
          strcmp(a.files[2], "--help") == 0);

    CHECK(parse("+12 a.c +x", &a, &err) == CX_OK);
    CHECK(a.line == 12 && a.file_count == 2 && strcmp(a.files[1], "+x") == 0);
    CHECK(a.split == ARGS_SPLIT_NONE);

    // Of the two splits, the last given.
    CHECK(parse("--hsplit a.c --vsplit b.c", &a, &err) == CX_OK);
    CHECK(a.split == ARGS_SPLIT_VERTICAL && a.file_count == 2);
    CHECK(parse("--vsplit --hsplit", &a, &err) == CX_OK && a.split == ARGS_SPLIT_HORIZONTAL);

    CHECK(parse("-x", &a, &err) == CX_ERR_INVALID_ARG && strstr(err.msg, "-x"));
    CHECK(parse("--config", &a, &err) == CX_ERR_INVALID_ARG);
    CHECK(parse("--edit-config", &a, &err) == CX_OK && a.edit_config && a.file_count == 0);
    CHECK(parse("--edit-config +12 -c other.toml a.c", &a, &err) == CX_OK && a.edit_config &&
          a.line == 12 && str_eq(a.config, S("other.toml")) && a.file_count == 1 &&
          strcmp(a.files[0], "a.c") == 0);
    CHECK(parse("+99999999999", &a, &err) == CX_ERR_INVALID_ARG);

    CHECK(parse("--plugin install", &a, &err) == CX_OK);
    CHECK(str_eq(a.plugin, S("install")) && a.file_count == 0);
    CHECK(parse("--plugin install foo bar", &a, &err) == CX_OK);
    CHECK(str_eq(a.plugin, S("install")) && a.file_count == 2 &&
          strcmp(a.files[0], "foo") == 0 && strcmp(a.files[1], "bar") == 0);
    CHECK(parse("--plugin", &a, &err) == CX_ERR_INVALID_ARG);

    CHECK(args_split_position(S("src/a.c:12"), &file, &line, &column));
    CHECK(str_eq(file, S("src/a.c")) && line == 12 && column == 0);
    CHECK(args_split_position(S("a.c:12:3"), &file, &line, &column));
    CHECK(str_eq(file, S("a.c")) && line == 12 && column == 3);
    CHECK(args_split_position(S("C:\\dir\\a.c:7"), &file, &line, &column));
    CHECK(str_eq(file, S("C:\\dir\\a.c")) && line == 7);
    CHECK(args_split_position(S("a:1:2:3"), &file, &line, &column));
    CHECK(str_eq(file, S("a:1")) && line == 2 && column == 3);
    CHECK(!args_split_position(S("a.c"), &file, &line, &column) && file.len == 0);
    CHECK(!args_split_position(S("a.c:"), &file, &line, &column));
    CHECK(!args_split_position(S(":12"), &file, &line, &column));
    CHECK(!args_split_position(S("a.c:0"), &file, &line, &column));
    CHECK(!args_split_position(S("a.c:99999999999"), &file, &line, &column));
}
