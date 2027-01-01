// A program for the process tests to run. What it does is its first
// argument:
//
//   lines N        prints N numbered lines to standard output
//   both TEXT      prints TEXT to standard output and to standard error
//   exit N         ends with exit code N
//   args ...       prints each further argument on a line of its own
//   cat FILE       prints the content of FILE (found from where it runs)
//   stdin          prints "closed" if there is nothing to read, "open" if there is
//   copy           prints what it reads, as it reads it, then "<end>"
//   hang           prints "started", then does nothing for a long time
//   beat FILE      for a long time, writes a growing number to FILE
//   tree EXE FILE  starts "EXE beat FILE" as a program of its own, through
//                  the system's shell, and waits for it
//   upper          prints what it reads, in capitals
//   has TEXT       reads everything, and ends with 0 if TEXT was in it, else 1
//   fail TEXT      prints TEXT and a second line to standard error, ends with 1
//   crlf WORD...   prints each word on a line ending in "\r\n"
//   shell LINE...  stands in for a shell run as "shell -c LINE": the rest of
//                  its arguments, joined by spaces and split again at them,
//                  are a mode and its arguments, as above
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

// The number `text` is, or `fallback` if it is not one.
static int number(const char *text, int fallback) {
    char *end = NULL;
    long value;
    errno = 0;
    value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != 0 || value < -1000000 || value > 1000000)
        return fallback;
    return (int)value;
}

static int run_lines(int argc, char **argv) {
    int i, n = argc > 2 ? number(argv[2], 0) : 0;
    for (i = 1; i <= n; i++) printf("line %d of %d\n", i, n);
    return 0;
}

static int run_both(int argc, char **argv) {
    if (argc < 3) return 2;
    fprintf(stdout, "%s", argv[2]);
    fflush(stdout);
    fprintf(stderr, "%s", argv[2]);
    return 0;
}

static int run_exit(int argc, char **argv) {
    return argc > 2 ? number(argv[2], 2) : 2;
}

static int run_args(int argc, char **argv) {
    int i;
    for (i = 2; i < argc; i++) printf("[%s]\n", argv[i]);
    return 0;
}

static int run_cat(int argc, char **argv) {
    FILE *f;
    int c;
    if (argc < 3) return 2;
    f = fopen(argv[2], "rb");
    if (!f) return 3;
    while ((c = fgetc(f)) != EOF) putchar(c);
    return fclose(f) == 0 ? 0 : 3;
}

// Standard input to standard output, a byte at a time and unchanged
// (binary: no line-ending translation on Windows), then "<end>" once the
// input is closed.
static int run_copy(int argc, char **argv) {
    int c;
    (void)argc;
    (void)argv;
#ifdef _WIN32
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
#endif
    while ((c = fgetc(stdin)) != EOF) {
        putchar(c);
        if (c == '\n') fflush(stdout);
    }
    printf("<end>");
    return 0;
}

static int run_stdin(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("%s\n", fgetc(stdin) == EOF ? "closed" : "open");
    return 0;
}

static int run_beat(int argc, char **argv) {
    time_t start = time(NULL);
    clock_t last = clock();
    int n = 0;
    if (argc < 3) return 2;
    // Thirty seconds at most, for the reason given under "hang".
    while (time(NULL) - start < 30) {
        FILE *f;
        // About twenty times a second.
        if ((double)(clock() - last) / CLOCKS_PER_SEC < 0.05) continue;
        last = clock();
        f = fopen(argv[2], "wb");
        if (!f) continue;
        fprintf(f, "%d", ++n);
        if (fclose(f) != 0) return 3;
    }
    return 0;
}

static int run_tree(int argc, char **argv) {
    char command[2048];
    if (argc < 4) return 2;
    // The whole command is quoted once more for cmd.exe, which takes off
    // the outermost pair.
#ifdef _WIN32
    snprintf(command, sizeof command, "\"\"%s\" beat \"%s\"\"", argv[2], argv[3]);
#else
    snprintf(command, sizeof command, "\"%s\" beat \"%s\"", argv[2], argv[3]);
#endif
    printf("started\n");
    fflush(stdout);
    return system(command);
}

static int run_hang(int argc, char **argv) {
    time_t start = time(NULL);
    (void)argc;
    (void)argv;
    printf("started\n");
    fflush(stdout);
    // Sixty seconds at most, so that a test that fails to kill it does not
    // leave it behind for ever.
    while (time(NULL) - start < 60) {
    }
    return 0;
}

static void binary_streams(void) {
#ifdef _WIN32
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
#endif
}

static int run_upper(int argc, char **argv) {
    int c;
    (void)argc;
    (void)argv;
    binary_streams();
    while ((c = fgetc(stdin)) != EOF) putchar(toupper(c));
    return 0;
}

static int run_has(int argc, char **argv) {
    static char text[65536];
    size_t len = 0;
    int c;
    if (argc < 3) return 2;
    binary_streams();
    while ((c = fgetc(stdin)) != EOF) {
        if (len + 1 < sizeof text) text[len++] = (char)c;
    }
    text[len] = 0;
    return strstr(text, argv[2]) ? 0 : 1;
}

static int run_fail(int argc, char **argv) {
    fprintf(stderr, "%s\nsecond line\n", argc > 2 ? argv[2] : "failed");
    return 1;
}

static int run_crlf(int argc, char **argv) {
    int i;
    binary_streams();
    for (i = 2; i < argc; i++) printf("%s\r\n", argv[i]);
    return 0;
}

static int dispatch(int argc, char **argv);

static int run_shell(int argc, char **argv) {
    static char line[4096];
    char *words[64];
    size_t len = 0;
    int i, count = 1;
    words[0] = argv[0];
    for (i = 2; i < argc; i++) {
        size_t n = strlen(argv[i]);
        if (len + n + 2 > sizeof line) return 2;
        memcpy(line + len, argv[i], n);
        len += n;
        line[len++] = ' ';
    }
    line[len] = 0;
    for (i = 0; line[i] && count < 64; i++) {
        if (line[i] == ' ') {
            line[i] = 0;
        } else if (i == 0 || line[i - 1] == 0) {
            words[count++] = line + i;
        }
    }
    return dispatch(count, words);
}

typedef struct Mode {
    const char *name;
    int (*run)(int argc, char **argv);
} Mode;

static const Mode MODES[] = {
    {"lines", run_lines}, {"both", run_both}, {"exit", run_exit},   {"args", run_args},
    {"cat", run_cat},     {"copy", run_copy}, {"stdin", run_stdin}, {"beat", run_beat},
    {"tree", run_tree},   {"hang", run_hang}, {"upper", run_upper}, {"has", run_has},
    {"fail", run_fail},   {"crlf", run_crlf}, {"shell", run_shell},
};

static int fake_clip_write(int clear) {
    FILE *f;
    int c;
    binary_streams();
    f = fopen("fake_clipboard.bin", "wb");
    if (!f) return 3;
    if (!clear) {
        while ((c = fgetc(stdin)) != EOF) {
            if (fputc(c, f) == EOF) {
                (void)fclose(f);
                return 3;
            }
        }
    }
    return fclose(f) == 0 ? 0 : 3;
}

static int fake_clip_read(void) {
    FILE *f;
    int c;
    binary_streams();
    f = fopen("fake_clipboard.bin", "rb");
    if (!f) return 1;
    while ((c = fgetc(f)) != EOF) putchar(c);
    return fclose(f) == 0 ? 0 : 3;
}

static const char *argv_basename(const char *path) {
    const char *p = path;
    const char *base = path;
    while (*p) {
        if (*p == '/' || *p == '\\') base = p + 1;
        p++;
    }
    return base;
}

static int dispatch(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    size_t i;
    for (i = 0; i < sizeof MODES / sizeof MODES[0]; i++) {
        if (strcmp(mode, MODES[i].name) == 0) return MODES[i].run(argc, argv);
    }
    if (argc == 1 && argc > 0 && argv[0]) {
        const char *base = argv_basename(argv[0]);
        if (strcmp(base, "pbcopy") == 0) return fake_clip_write(0);
        if (strcmp(base, "pbpaste") == 0) return fake_clip_read();
    }
    if (strcmp(mode, "--type") == 0) return fake_clip_write(0);
    if (strcmp(mode, "--clear") == 0) return fake_clip_write(1);
    if (strcmp(mode, "--no-newline") == 0) return fake_clip_read();
    if (strcmp(mode, "-selection") == 0 && argc >= 4) {
        if (strcmp(argv[3], "-in") == 0) return fake_clip_write(0);
        if (strcmp(argv[3], "-out") == 0) return fake_clip_read();
    }
    fprintf(stderr, "child: unknown mode '%s'\n", mode);
    return 2;
}

int main(int argc, char **argv) {
    return dispatch(argc, argv);
}
