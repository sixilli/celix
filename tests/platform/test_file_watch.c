// Tests of platform/file_watch, on the real loop, in a directory of their
// own (test_watch_dir).
#include "platform/file_watch.h"

#include "core/path.h"
#include "platform/file.h"
#include "platform/loop.h"

#include "test.h"

// The longest a change may take to be reported before the test fails.
#define WATCH_WAIT_MS 5000
// How long the rest of one change's reports are given to come in.
#define WATCH_DRAIN_MS 200

typedef struct WatchSeen {
    Loop *loop;
    FileWatch *watch;
    int calls;
    Status last;
    bool stop_inside; // stops the watch from inside its first call
} WatchSeen;

static void on_change(void *user, Status st) {
    WatchSeen *seen = user;
    seen->calls++;
    seen->last = st;
    if (seen->stop_inside) {
        file_watch_stop(seen->watch);
        seen->watch = NULL;
    }
    loop_stop(seen->loop);
}

// Runs the loop until the watch reports, or the wait is over. Whether it
// reported.
static bool wait_for_call(WatchSeen *seen) {
    TestTimeout timeout;
    int before = seen->calls;
    if (!test_timeout_start(&timeout, seen->loop, WATCH_WAIT_MS)) return false;
    while (seen->calls == before && !timeout.expired) CHECK(loop_run(seen->loop) == CX_OK);
    test_timeout_cancel(&timeout);
    return seen->calls > before && seen->last == CX_OK;
}

// Lets the reports of the last change that are still to come arrive, so
// that the next wait hears only the next change.
static void drain(WatchSeen *seen) {
    TestTimeout timeout;
    if (!test_timeout_start(&timeout, seen->loop, WATCH_DRAIN_MS)) return;
    while (!timeout.expired) CHECK(loop_run(seen->loop) == CX_OK);
    test_timeout_cancel(&timeout);
}

void test_file_watch(void) {
    Arena perm, scratch;
    Err err = {0};
    Loop *loop = NULL;
    WatchSeen seen = {0};
    FileWatch *missing = NULL;
    Str dir, file = {0}, temp = {0}, none = {0};
    if (arena_init(&perm, MB(4)) != CX_OK || arena_init(&scratch, MB(4)) != CX_OK) {
        CHECK(false);
        return;
    }
    CHECK(test_watch_dir(&perm, "celix_fw", &dir) &&
          path_join(&perm, dir, S("a.txt"), &file) == CX_OK &&
          path_join(&perm, dir, S("a.txt.tmp"), &temp) == CX_OK &&
          path_join(&perm, dir, S("none"), &none) == CX_OK);
    test_remove_file(&scratch, file);
    test_remove_file(&scratch, temp);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);
    if (!loop) return;
    seen.loop = loop;

    CHECK(file_watch_start(loop, &scratch, none, on_change, &seen, &missing, &err) ==
          CX_ERR_NOT_FOUND);
    CHECK(missing == NULL && err.msg[0] != 0);

    CHECK(file_watch_start(loop, &scratch, dir, on_change, &seen, &seen.watch, &err) == CX_OK);
    CHECK(test_write_file(&scratch, file, S("one\n")));
    CHECK(wait_for_call(&seen));
    drain(&seen);

    // Replaced by rename, twice: the second is heard as well as the first.
    for (int i = 0; i < 2; i++) {
        CHECK(test_write_file(&scratch, temp, i == 0 ? S("two\n") : S("three\n")));
        drain(&seen);
        CHECK(file_replace(&scratch, temp, file, &err) == CX_OK);
        CHECK(wait_for_call(&seen));
        drain(&seen);
    }

    // Stopped from inside its call, with more changes already reported:
    // no further call, and nothing left for the loop to wait for.
    seen.stop_inside = true;
    CHECK(test_write_file(&scratch, file, S("four\n")));
    CHECK(test_write_file(&scratch, file, S("five\n")));
    CHECK(wait_for_call(&seen));
    seen.calls = 0;
    CHECK(loop_run(loop) == CX_OK && seen.calls == 0 && file_watch_live_count(loop) == 0);

    test_remove_file(&scratch, file);
    CHECK(dir_remove(&scratch, dir) == CX_OK);
    loop_destroy(loop);
    arena_destroy(&scratch);
    arena_destroy(&perm);
}
