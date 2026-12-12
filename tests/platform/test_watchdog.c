#include "platform/watchdog.h"

#include "core/str.h"
#include "platform/file.h"
#include "port/clock.h"

#include "test.h"

// Lets the loop run for about `ms`.
static void wait_ms(Loop *loop, u64 ms) {
    TestTimeout limit;
    CHECK(test_timeout_start(&limit, loop, ms));
    CHECK(loop_run(loop) == CX_OK);
    test_timeout_cancel(&limit);
}

// How many times `text` holds `want`.
static int count_of(Str text, Str want) {
    int n = 0;
    isize at;
    while ((at = str_find(text, want)) >= 0) {
        n++;
        text.ptr += at + want.len;
        text.len -= at + want.len;
    }
    return n;
}

void test_watchdog(void) {
    Arena perm, a;
    Loop *loop = NULL;
    Watchdog *w = NULL;
    Err err = {0};
    Str log = S("celix_watchdog_test.log"), text = {0};
    Status cleanup;
    u64 start;

    CHECK(arena_init(&perm, MB(4)) == CX_OK && arena_init(&a, MB(4)) == CX_OK);
    cleanup = file_remove(&a, log);
    CHECK(cleanup == CX_OK || cleanup == CX_ERR_NOT_FOUND);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);
    CHECK(watchdog_start(loop, &perm, log, 200, &w, &err) == CX_OK);

    // A loop that turns, if only for its timers, is not stuck.
    wait_ms(loop, 600);
    CHECK(!file_exists(&a, log));

    // The main thread kept from the loop for well over the limit is said
    // once; the loop turning again after it is said once.
    start = clock_now_ns();
    while (clock_now_ns() - start < 1500ULL * 1000000ULL) {
    }
    // The loop's clock stood still meanwhile, so the first wait ends at once.
    wait_ms(loop, 300);
    wait_ms(loop, 300);
    watchdog_stop(w);
    CHECK(test_read_file(&a, log, &text));
    CHECK(count_of(text, S("ERROR the main loop has not turned for ")) == 1);
    CHECK(count_of(text, S("WARN  the main loop turned again after ")) == 1);

    cleanup = file_remove(&a, log);
    CHECK(cleanup == CX_OK);
    loop_destroy(loop);
    arena_destroy(&a);
    arena_destroy(&perm);
}
