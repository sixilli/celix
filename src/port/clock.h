// Clock port: time sources that low-level packages need.
// Declared here, implemented in platform/.
#ifndef CELIX_PORT_CLOCK_H
#define CELIX_PORT_CLOCK_H

#include "base/base.h"

// Monotonic clock.
u64 clock_now_ns(void);

// Time since the OS created this process, or 0 where that is not available.
// Measured at call time, so call it first thing in main to get the cost of
// the loader and C runtime.
u64 clock_process_age_ns(void);

// Wall clock: milliseconds since 1970-01-01T00:00:00Z. It can go back when
// the system's time is set; measure intervals with clock_now_ns.
i64 clock_unix_ms(void);

#endif
