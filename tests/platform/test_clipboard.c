#include "platform/clipboard.h"

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "platform/file.h"
#include "platform/os.h"

#include "test.h"

#ifndef _WIN32
static void restore_env(Arena *scratch, Str name, bool had, Str value) {
    Err err = {0};
    CHECK(os_env_set(scratch, name, had ? value : S(""), &err) == CX_OK);
}

// Exercises single-pass probing, path caching (succeeds after PATH is cleared)
// and stale-executable re-probing using local fake helper symlinks to
// test_child, without touching the user's real clipboard.
static void test_clipboard_cache(void) {
    Arena perm, scratch;
    Clipboard cb = {0};
    Str saved_path = {0}, saved_wayland = {0}, saved_display = {0}, saved_wsl = {0};
    bool had_path, had_wayland, had_display, had_wsl;
    Str cwd = {0}, dir_a = {0}, dir_b = {0}, dir_empty = {0};
    Str a_set = {0}, a_get = {0}, b_set = {0}, b_get = {0};
    Str sample = S("cached clipboard\nline two\r\n\xC3\xA9");
    Str got = {0};
    StrBuf path_ab;
    char line[128];
    usize perm_used;
    Err err = {0};
    Status ignored;

    CHECK(arena_init(&perm, MB(4)) == CX_OK);
    CHECK(arena_init(&scratch, MB(4)) == CX_OK);

    had_path = os_env_get(&perm, S("PATH"), &saved_path) == CX_OK;
    if (had_path) CHECK(str_copy(&perm, saved_path, &saved_path) == CX_OK);
    had_wayland = os_env_get(&perm, S("WAYLAND_DISPLAY"), &saved_wayland) == CX_OK;
    if (had_wayland) CHECK(str_copy(&perm, saved_wayland, &saved_wayland) == CX_OK);
    had_display = os_env_get(&perm, S("DISPLAY"), &saved_display) == CX_OK;
    if (had_display) CHECK(str_copy(&perm, saved_display, &saved_display) == CX_OK);
    had_wsl = os_env_get(&perm, S("WSL_DISTRO_NAME"), &saved_wsl) == CX_OK;
    if (had_wsl) CHECK(str_copy(&perm, saved_wsl, &saved_wsl) == CX_OK);

    CHECK(os_cwd(&perm, &cwd) == CX_OK);
    CHECK(path_join(&perm, cwd, S("clip_bin_a"), &dir_a) == CX_OK);
    CHECK(path_join(&perm, cwd, S("clip_bin_b"), &dir_b) == CX_OK);
    CHECK(path_join(&perm, cwd, S("clip_bin_empty"), &dir_empty) == CX_OK);
    CHECK(dir_create(&scratch, dir_a) == CX_OK);
    CHECK(dir_create(&scratch, dir_b) == CX_OK);
    CHECK(dir_create(&scratch, dir_empty) == CX_OK);

#ifdef __APPLE__
    CHECK(path_join(&perm, dir_a, S("pbcopy"), &a_set) == CX_OK);
    CHECK(path_join(&perm, dir_a, S("pbpaste"), &a_get) == CX_OK);
    CHECK(path_join(&perm, dir_b, S("pbcopy"), &b_set) == CX_OK);
    CHECK(path_join(&perm, dir_b, S("pbpaste"), &b_get) == CX_OK);
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), a_set) == CX_OK);
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), a_get) == CX_OK);
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), b_set) == CX_OK);
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), b_get) == CX_OK);
#else
    CHECK(path_join(&perm, dir_a, S("wl-copy"), &a_set) == CX_OK);
    CHECK(path_join(&perm, dir_a, S("wl-paste"), &a_get) == CX_OK);
    CHECK(path_join(&perm, dir_b, S("xclip"), &b_set) == CX_OK);
    b_get = b_set;
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), a_set) == CX_OK);
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), a_get) == CX_OK);
    CHECK(file_symlink(&scratch, S(TEST_CHILD_PATH), b_set) == CX_OK);
    CHECK(os_env_set(&scratch, S("WAYLAND_DISPLAY"), S("celix-test"), &err) == CX_OK);
    CHECK(os_env_set(&scratch, S("DISPLAY"), S(":99"), &err) == CX_OK);
    CHECK(os_env_set(&scratch, S("WSL_DISTRO_NAME"), S(""), &err) == CX_OK);
#endif

    strbuf_init(&path_ab, &perm);
    CHECK(strbuf_appendf(&path_ab, "%.*s%c%.*s", (int)dir_a.len, (const char *)dir_a.ptr,
                         CX_PATH_LIST_SEP, (int)dir_b.len, (const char *)dir_b.ptr) == CX_OK);
    CHECK(os_env_set(&scratch, S("PATH"), strbuf_str(&path_ab), &err) == CX_OK);

    // First set/get probes once and round-trips UTF-8 and CRLF.
    CHECK(clipboard_set(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, sample, &err) == CX_OK);
    CHECK(cb.probed);
    CHECK(clipboard_get(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
    CHECK(str_eq(got, sample));

    // Empty text clears the fake clipboard; reading back yields empty.
    CHECK(clipboard_set(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, S(""), &err) == CX_OK);
    got = S("stale");
    CHECK(clipboard_get(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
    CHECK(got.len == 0);

    // Cache hit: pointing PATH at an empty directory still works without re-probing.
    CHECK(clipboard_set(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, sample, &err) == CX_OK);
    perm_used = perm.used;
    CHECK(os_env_set(&scratch, S("PATH"), dir_empty, &err) == CX_OK);
    got = (Str){0};
    CHECK(clipboard_get(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
    CHECK(str_eq(got, sample));
    CHECK(perm.used == perm_used);
    line[0] = 0;
    clipboard_describe(&cb, &perm, &scratch, line, (isize)sizeof line);
    CHECK(line[0] != 0 && perm.used == perm_used);

    // Stale-binary recovery: removing the cached get helper forces one re-probe.
    CHECK(os_env_set(&scratch, S("PATH"), dir_b, &err) == CX_OK);
    CHECK(file_remove(&scratch, a_get) == CX_OK);
    got = (Str){0};
    CHECK(clipboard_get(&cb, &perm, &scratch, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
    CHECK(str_eq(got, sample));
    CHECK(cb.probed);
    CHECK(str_starts_with(cb.get_path[CLIPBOARD_SYSTEM], dir_b));
#ifndef __APPLE__
    CHECK(str_eq(path_base(cb.get_path[CLIPBOARD_SYSTEM]), S("xclip")));
#endif

    // Clean up environment and temporary files.
    restore_env(&scratch, S("PATH"), had_path, saved_path);
    restore_env(&scratch, S("WAYLAND_DISPLAY"), had_wayland, saved_wayland);
    restore_env(&scratch, S("DISPLAY"), had_display, saved_display);
    restore_env(&scratch, S("WSL_DISTRO_NAME"), had_wsl, saved_wsl);
    ignored = file_remove(&scratch, S("fake_clipboard.bin"));
    (void)ignored;
    ignored = file_remove(&scratch, a_set);
    (void)ignored;
    ignored = file_remove(&scratch, a_get);
    (void)ignored;
    ignored = file_remove(&scratch, b_set);
    (void)ignored;
    if (!str_eq(b_get, b_set)) {
        ignored = file_remove(&scratch, b_get);
        (void)ignored;
    }
    ignored = dir_remove(&scratch, dir_a);
    (void)ignored;
    ignored = dir_remove(&scratch, dir_b);
    (void)ignored;
    ignored = dir_remove(&scratch, dir_empty);
    (void)ignored;
    arena_destroy(&scratch);
    arena_destroy(&perm);
}
#endif

// The clipboard belongs to the person at the machine, so nothing here
// touches it unless asked to: set CELIX_TEST_CLIPBOARD=1 to run the part
// that writes. That part puts back the text it found, but anything else
// that was on the clipboard (an image, say) is lost.
void test_clipboard(void) {
    Arena perm, a;
    Clipboard cb = {0};
    char line[128], line2[128];
    Str ignored, before = {0}, got = {0};
    Err err = {0};
    Status st;
    usize perm_after_first;
    // Line breaks of both kinds and text outside ASCII must survive.
    Str sample = S("celix clipboard test\nsecond line\r\n\xC3\xA9\xE6\x97\xA5 \xF0\x9F\x99\x82");

    CHECK(arena_init(&perm, MB(4)) == CX_OK);
    CHECK(arena_init(&a, MB(64)) == CX_OK);

    // Always: saying how the clipboard is reached changes nothing and caches the probe.
    line[0] = 0;
    clipboard_describe(&cb, &perm, &a, line, (isize)sizeof line);
    CHECK(line[0] != 0 && a.used == 0 && cb.probed);
    perm_after_first = perm.used;
    line2[0] = 0;
    clipboard_describe(&cb, &perm, &a, line2, (isize)sizeof line2);
    CHECK(strcmp(line, line2) == 0 && a.used == 0 && perm.used == perm_after_first);

#ifndef _WIN32
    test_clipboard_cache();
#endif

    if (os_env_get(&a, S("CELIX_TEST_CLIPBOARD"), &ignored) != CX_OK) {
        arena_destroy(&a);
        arena_destroy(&perm);
        return;
    }
    st = clipboard_get(&cb, &perm, &a, CLIPBOARD_SYSTEM, &before, &err);
    if (st == CX_ERR_UNSUPPORTED) {
        fprintf(stderr, "test_clipboard: skipped: %s\n", err.msg);
        arena_destroy(&a);
        arena_destroy(&perm);
        return;
    }
    CHECK(st == CX_OK);

    CHECK(clipboard_set(&cb, &perm, &a, CLIPBOARD_SYSTEM, sample, &err) == CX_OK);
    CHECK(clipboard_get(&cb, &perm, &a, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
    CHECK(str_eq(got, sample));
    if (!str_eq(got, sample)) {
        fprintf(stderr, "  clipboard holds %d bytes: \"%.*s\" (%s)\n", (int)got.len, (int)got.len,
                (const char *)got.ptr, err.msg);
    }

    // Empty text empties it, where the system lets a program do so (see
    // clipboard.h); asking is never an error.
    CHECK(clipboard_set(&cb, &perm, &a, CLIPBOARD_SYSTEM, S(""), &err) == CX_OK);
    got = S("stale");
    CHECK(clipboard_get(&cb, &perm, &a, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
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
            CHECK(clipboard_set(&cb, &perm, &a, CLIPBOARD_SYSTEM, (Str){big, len}, &err) == CX_OK);
            CHECK(clipboard_get(&cb, &perm, &a, CLIPBOARD_SYSTEM, &got, &err) == CX_OK);
            CHECK(str_eq(got, (Str){big, len}));
        }
    }

    CHECK(clipboard_set(&cb, &perm, &a, CLIPBOARD_SYSTEM, before, &err) == CX_OK);
    arena_destroy(&a);
    arena_destroy(&perm);
}
