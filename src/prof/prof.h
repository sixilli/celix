// Profiling hooks.
//
// 1. Startup trace: always compiled in. prof_mark() costs one clock read.
//    `celix --startup-time` prints the marks.
// 2. Zones: compile to nothing unless built with CELIX_TRACY (the "profile"
//    preset), in which case they feed the Tracy profiler.
#ifndef CELIX_PROF_PROF_H
#define CELIX_PROF_PROF_H

#include <stdio.h>

#include "base/base.h"

// `label` must be a string literal (the pointer is stored, not the text).
// The first call also records how long the process existed before it.
void prof_mark(const char *label);
void prof_startup_report(FILE *f);

#ifdef CELIX_TRACY
#include <tracy/TracyC.h>
// PROF_ZONE declares a variable: use it at block scope, once per block, and
// close it with PROF_ZONE_END on every path out of the block.
#define PROF_ZONE(name) TracyCZoneN(prof_zone_ctx_, name, 1)
#define PROF_ZONE_END() TracyCZoneEnd(prof_zone_ctx_)
#define PROF_FRAME() TracyCFrameMark
#else
#define PROF_ZONE(name) ((void)0)
#define PROF_ZONE_END() ((void)0)
#define PROF_FRAME() ((void)0)
#endif

#endif
