// The one place libuv error codes become Status values. Internal to
// platform/: nothing above it sees a libuv type or code.
#ifndef CELIX_PLATFORM_UV_STATUS_H
#define CELIX_PLATFORM_UV_STATUS_H

#include "base/base.h"

// `rc` is a libuv return value: zero or positive for success, a negative
// UV_E* code for failure.
Status status_from_uv(int rc);

// The same, recording libuv's description of the failure in `err`:
//   return uv_fail(err, rc, "cannot start timer");
Status uv_fail(Err *err, int rc, const char *what);

#endif
