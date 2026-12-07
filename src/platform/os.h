// Operating-system services for the layers above core/. platform/ is the
// only package that may include OS headers. It also implements the ports
// declared in port/ (virtual memory, clock).
#ifndef CELIX_PLATFORM_OS_H
#define CELIX_PLATFORM_OS_H

#include "base/base.h"
#include "mem/arena.h"

// Value of an environment variable as UTF-8, allocated in `a`.
// CX_ERR_NOT_FOUND if unset or empty.
MUST_CHECK Status os_env_get(Arena *a, Str name, Str *out);

// True if `path` names an existing file that can be executed. Uses `scratch`
// for temporary conversions and leaves it as it found it.
bool os_is_executable_file(Arena *scratch, Str path);

// The full path of the program called `name`, found by looking through the
// directories of PATH in order. `name` is a file name as it is on disk:
// add CX_EXE_SUFFIX where the platform wants one. Allocated in `a`, where
// the value of PATH may be left behind too (it is copied on Windows).
// CX_ERR_NOT_FOUND if there is none.
MUST_CHECK Status os_find_program(Arena *a, Str name, Str *out);

// The full path of the command called `name`, found as a shell would find
// it: like os_find_program, except that on Windows each directory of PATH
// is tried in turn with the name followed by each ending in PATHEXT that
// celix can start (.exe, .com, .cmd, .bat; not .vbs, .js and the like),
// so that "clangd" finds clangd.exe and a tool installed as a .cmd file
// is found too. On Windows a name with no ending is not tried by itself:
// such a file is no program there. A name that is a path is tried where
// it stands. Allocated in `a`. CX_ERR_NOT_FOUND if there is none.
MUST_CHECK Status os_find_command(Arena *a, Str name, Str *out);

// The directory under which a program keeps its user's configuration:
// %APPDATA% on Windows; elsewhere $XDG_CONFIG_HOME, or ~/.config if that is
// not set. Allocated in `a`. CX_ERR_NOT_FOUND if the environment gives no
// answer.
MUST_CHECK Status os_config_dir(Arena *a, Str *out);

// The number the system knows this process by. A language server is told
// it, so that it can end itself if the editor dies.
i64 os_process_id(void);

// The directory the process is working in, as a full path, allocated in
// `a`. CX_ERR_NOT_FOUND if the system will not say (it has been removed).
MUST_CHECK Status os_cwd(Arena *a, Str *out);

// `path` as a full path, written plainly (core/path.h, path_normalize):
// a relative path is taken from the directory the process is working in.
// Allocated in `a`.
MUST_CHECK Status os_full_path(Arena *a, Str path, Str *out);

// The full path of the running program's own file, allocated in `a`: what
// is installed with celix is found from it. CX_ERR_NOT_FOUND if the system
// will not say.
MUST_CHECK Status os_exe_path(Arena *a, Str *out);

// Ends the process the way a memory-access crash would, for checking by
// hand that crash handling works. Does not return.
void os_crash_for_testing(void);

#endif
