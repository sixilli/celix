#include "platform/clipboard.h"

#include "platform/os.h"

#include "test.h"

// The clipboard belongs to the person at the machine, so nothing here
// touches it unless asked to: set CELIX_TEST_CLIPBOARD=1 to run the part
// that writes. That part puts back the text it found, but anything else
// that was on the clipboard (an image, say) is lost.
void test_clipboard(void) {
    Arena a;
    char line[128];
    Str ignored, before = {0}, got = {0};
    Err err = {0};
    Status st;
    // Line breaks of both kinds and text outside ASCII must survive.
    Str sample = S("celix clipboard test\nsecond line\r\n\xC3\xA9\xE6\x97\xA5 \xF0\x9F\x99\x82");

    CHECK(arena_init(&a, MB(64)) == CX_OK);

    // Always: saying how the clipboard is reached changes nothing.
    line[0] = 0;
    clipboard_describe(&a, line, (isize)sizeof line);
    CHECK(line[0] != 0 && a.used == 0);

    if (os_env_get(&a, S("CELIX_TEST_CLIPBOARD"), &ignored) != CX_OK) {
        arena_destroy(&a);
        return;
    }
    st = clipboard_get(&a, CLIPBOARD_SYSTEM, &before, &err);
    if (st == CX_ERR_UNSUPPORTED) {
        fprintf(stderr, "test_clipboard: skipped: %s\n", err.msg);
        arena_destroy(&a);
        return;
    }
    CHECK(st == CX_OK);

    CHECK(clipboard_set(&a, CLIPBOARD_SYSTEM, sample, &err) == CX_OK);
    CHECK(clipboard_get(&a, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
    CHECK(str_eq(got, sample));
    if (!str_eq(got, sample)) {
        fprintf(stderr, "  clipboard holds %d bytes: \"%.*s\" (%s)\n", (int)got.len, (int)got.len,
                (const char *)got.ptr, err.msg);
    }

    // Empty text empties it, where the system lets a program do so (see
    // clipboard.h); asking is never an error.
    CHECK(clipboard_set(&a, CLIPBOARD_SYSTEM, S(""), &err) == CX_OK);
    got = S("stale");
    CHECK(clipboard_get(&a, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
#ifdef _WIN32
    CHECK(got.len == 0);
#endif

    // Something large enough not to fit in one pipe or one read.
    {
        isize len = (isize)KB(300), i;
        u8 *big = arena_push(&a, (usize)len, 1);
        CHECK(big != NULL);
        if (big) {
            for (i = 0; i < len; i++) big[i] = (u8)('a' + i % 26);
            CHECK(clipboard_set(&a, CLIPBOARD_SYSTEM, (Str){big, len}, &err) == CX_OK);
            CHECK(clipboard_get(&a, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
            CHECK(str_eq(got, (Str){big, len}));
        }
    }

    CHECK(clipboard_set(&a, CLIPBOARD_SYSTEM, before, &err) == CX_OK);
    arena_destroy(&a);
}
