// Operating-system services for the layers above core/. platform/ is the
// only package that may include OS headers. It also implements the ports
// declared in port/ (virtual memory, clock, threads, standard directories).
#ifndef CELIX_PLATFORM_OS_H
#define CELIX_PLATFORM_OS_H

#include "base/base.h"
#include "mem/arena.h"

// Value of an environment variable as UTF-8, allocated in `a`.
// CX_ERR_NOT_FOUND if unset or empty.
MUST_CHECK Status os_env_get(Arena *a, Str name, Str *out);

// Sets an environment variable of this process (and so of the children
// started afterwards). Meant for tests, which put a stand-in program on
// PATH; a view returned earlier by os_env_get may no longer be valid.
// Uses `scratch` for conversions and leaves it as it found it.
MUST_CHECK Status os_env_set(Arena *scratch, Str name, Str value, Err *err);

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

// Finds each command in `names[0..count)` as os_find_command does, writing
// its full path (allocated in `perm`) to `out[i]`, or an empty view if not
// found. Walks PATH once, reading each unique directory once instead of
// probing every name against every directory. `perm` and `scratch` must be
// distinct arenas; `scratch` is left as it was found.
MUST_CHECK Status os_find_commands(Arena *perm, Arena *scratch, const Str *names, isize count,
                                   Str *out);

// The user's home directory: %USERPROFILE% on Windows, $HOME elsewhere.
// Allocated in `a`. CX_ERR_NOT_FOUND if the environment gives no answer.
MUST_CHECK Status os_home_dir(Arena *a, Str *out);

// The program's arguments as UTF-8, given what `main` received. Elsewhere
// they are what `main` got, left as they are. On Windows `main` gets them in
// the console's code page, which cannot hold every name, so they are made
// afresh in `a` from the wide command line; `*argc` and `*argv` are then
// replaced (`*argv` ends with a NULL). Fails with `err` saying why.
MUST_CHECK Status os_args(Arena *a, int *argc, char ***argv, Err *err);

// The number the system knows this process by. A language server is told
// it, so that it can end itself if the editor dies.
i64 os_process_id(void);

// The directory the process is working in, as a full path, allocated in
// `a`. CX_ERR_NOT_FOUND if the system will not say (it has been removed).
MUST_CHECK Status os_cwd(Arena *a, Str *out);

// Makes `path` the directory the process works in; a relative path is taken
// from the present one. Uses `scratch` for a conversion and leaves it as it
// found it. Fails, with the system's reason in `err`, if there is no such
// directory or it cannot be entered; the working directory is then as it was.
MUST_CHECK Status os_chdir(Arena *scratch, Str path, Err *err);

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
