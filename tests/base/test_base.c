#include "base/base.h"

#include "test.h"

static Status failing_fn(Err *err) {
    return ERR(err, CX_ERR_IO, "cannot open %s", "x.txt");
}

static Status propagating_fn(Err *err, int *reached_end) {
    TRY(failing_fn(err));
    *reached_end = 1;
    return CX_OK;
}

void test_base(void) {
    Err err = {0};
    int reached_end = 0;
    int st;

    for (st = 0; st < CX_STATUS_COUNT; st++) {
        CHECK(status_name((Status)st) != NULL);
        CHECK(strcmp(status_name((Status)st), "unknown status") != 0);
    }
    CHECK(strcmp(status_name(CX_STATUS_COUNT), "unknown status") == 0);

    // TRY propagates, and Err keeps what the failing site recorded.
    CHECK(propagating_fn(&err, &reached_end) == CX_ERR_IO);
    CHECK(reached_end == 0);
    CHECK(err.code == CX_ERR_IO);
    CHECK(strcmp(err.msg, "cannot open x.txt") == 0);
    CHECK(err.line > 0 && err.file != NULL);
    CHECK(failing_fn(NULL) == CX_ERR_IO); // a NULL Err is allowed

    CHECK(str_eq(S("abc"), S("abc")));
    CHECK(!str_eq(S("abc"), S("abd")));
    CHECK(!str_eq(S("abc"), S("ab")));
    CHECK(str_eq(S(""), (Str){0}));
}
