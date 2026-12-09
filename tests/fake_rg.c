// A stand-in for ripgrep, for the global search tests to put on PATH. It
// writes the arguments it was given, one to a line, to "fake_rg_args.txt"
// in the directory it runs in, and reports one match in ripgrep's format
// (path, a NUL, then "line:column:text").
#include <stdio.h>

int main(int argc, char **argv) {
    FILE *log = fopen("fake_rg_args.txt", "wb");
    int i;
    if (!log) return 2;
    for (i = 1; i < argc; i++) fprintf(log, "%s\n", argv[i]);
    if (fclose(log) != 0) return 2;
    printf("hit.txt%c1:1:found\n", 0);
    return 0;
}
