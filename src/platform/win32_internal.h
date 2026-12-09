// Shared by the Windows files of platform/ only.
#ifndef CELIX_PLATFORM_WIN32_INTERNAL_H
#define CELIX_PLATFORM_WIN32_INTERNAL_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "base/base.h"
#include "mem/arena.h"

// A UTF-8 path as the NUL-terminated UTF-16 the Windows API takes, in `a`.
// CX_ERR_INVALID_ARG if the path is empty, too long, or not valid UTF-8.
MUST_CHECK Status win32_wide_path(Arena *a, Str path, wchar_t **out);

// `len` UTF-16 units from Windows as UTF-8, in `a`. CX_ERR_IO if they will
// not convert.
MUST_CHECK Status win32_utf8(Arena *a, const wchar_t *wide, isize len, Str *out);

// The words of a Windows command line, as UTF-8 strings in `a` with a NULL
// after the last: the way the C runtime splits it (a program name in quotes
// has no escapes; elsewhere backslashes count only before a quote, and a
// doubled quote inside quotes is a quote). `*out_argc` words in `*out_argv`.
// CX_ERR_OOM, or CX_ERR_IO if a word will not convert.
MUST_CHECK Status win32_split_command_line(Arena *a, const wchar_t *line, int *out_argc,
                                           char ***out_argv, Err *err);

// The Status that best describes a Windows error code (GetLastError()).
Status win32_status(DWORD error);

#endif
