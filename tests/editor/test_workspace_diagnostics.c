#include "editor/workspace_diagnostics.h"

#include <stdio.h>

#include "core/str.h"
#include "test.h"

void test_workspace_diagnostics(void) {
    WorkspaceDiagnostics w = {0};
    LspDiagnostic said = {.range = {{1, 2}, {1, 4}}, .severity = LSP_WARNING};
    Arena a;
    char text[16], path[32];
    isize quarter = (isize)(WORKSPACE_DIAGNOSTICS_BYTES / 4);
    isize too_big = (isize)(WORKSPACE_DIAGNOSTICS_BYTES + KB(64));
    u8 *big;
    isize i;
    Status st = CX_OK;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    // Kept as copies, so that what they came from may go; one entry a file,
    // however it is spelt and however often it is reported on.
    strcpy(text, "gone soon");
    said.message = str_from_cstr(text);
    said.code = S("E1");
    CHECK(workspace_diagnostics_set(&w, S("/p/a.c"), &said, 1) == CX_OK);
    CHECK(workspace_diagnostics_set(&w, S("/p/b.c"), &said, 1) == CX_OK);
    memset(text, 'x', sizeof text - 1);
    CHECK(workspace_diagnostics_set(&w, S("/p/a.c"), &said, 1) == CX_OK);
    CHECK(w.count == 2 && str_eq(w.files[0].path, S("/p/b.c")));
    CHECK(str_eq(w.files[1].items[0].message, S("xxxxxxxxx")));
    CHECK(str_eq(w.files[0].items[0].message, S("gone soon")) &&
          str_eq(w.files[0].items[0].code, S("E1")) &&
          w.files[0].items[0].range.end.character == 4);
    CHECK(workspace_diagnostics_find(&w, S("/p/a.c")) == &w.files[1]);
    // An empty report drops the file.
    CHECK(workspace_diagnostics_set(&w, S("/p/b.c"), NULL, 0) == CX_OK);
    CHECK(w.count == 1 && workspace_diagnostics_find(&w, S("/p/b.c")) == NULL);

    // Reports replaced many times over: what they leave behind is let go of,
    // and what is kept is still whole.
    big = arena_push(&a, (usize)too_big, 1);
    CHECK(big != NULL);
    if (!big) return;
    memset(big, 'b', (usize)too_big);
    said.message = (Str){big, quarter};
    for (i = 0; i < 20 && st == CX_OK; i++) {
        st = workspace_diagnostics_set(&w, S("/p/c.c"), &said, 1);
    }
    CHECK(st == CX_OK && w.count == 2 && str_eq(w.files[0].items[0].message, S("xxxxxxxxx")));
    CHECK(w.files[1].items[0].message.len == quarter);

    // Past the bound in bytes: not kept, and the rest is.
    said.message = (Str){big, too_big};
    CHECK(workspace_diagnostics_set(&w, S("/p/a.c"), &said, 1) == CX_ERR_BUSY);
    CHECK(w.count == 1 && str_eq(w.files[0].path, S("/p/c.c")));

    // Past the bound in files: the next is not kept; one already kept still is.
    said.message = S("m");
    workspace_diagnostics_clear(&w);
    CHECK(w.count == 0);
    for (i = 0; i < WORKSPACE_DIAGNOSTICS_FILES_MAX && st == CX_OK; i++) {
        snprintf(path, sizeof path, "/p/%d.c", (int)i);
        st = workspace_diagnostics_set(&w, str_from_cstr(path), &said, 1);
    }
    CHECK(st == CX_OK && w.count == WORKSPACE_DIAGNOSTICS_FILES_MAX);
    CHECK(workspace_diagnostics_set(&w, S("/p/more.c"), &said, 1) == CX_ERR_BUSY);
    CHECK(workspace_diagnostics_set(&w, S("/p/7.c"), &said, 1) == CX_OK);

    workspace_diagnostics_destroy(&w);
    arena_destroy(&a);
}
