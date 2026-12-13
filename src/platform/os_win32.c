#include "platform/os.h"

#include <process.h>

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/win32_internal.h"

#include "port/clock.h"
#include "port/std_dir.h"
#include "port/thread.h"
#include "port/vm.h"

_Static_assert(sizeof(SRWLOCK) <= sizeof(Mutex), "Mutex storage is too small");
_Static_assert(sizeof(HANDLE) <= sizeof(u64), "Thread handle storage is too small");

void mutex_init(Mutex *m) {
    InitializeSRWLock((SRWLOCK *)m->storage);
}

void mutex_destroy(Mutex *m) {
    (void)m; // SRW locks hold no resources
}

void mutex_lock(Mutex *m) {
    AcquireSRWLockExclusive((SRWLOCK *)m->storage);
}

void mutex_unlock(Mutex *m) {
    ReleaseSRWLockExclusive((SRWLOCK *)m->storage);
}

static unsigned __stdcall thread_entry(void *param) {
    Thread *t = param;
    t->fn(t->arg);
    return 0;
}

Status thread_start(Thread *t, ThreadFn fn, void *arg) {
    uintptr_t handle;
    t->fn = fn;
    t->arg = arg;
    t->handle = 0;
    handle = _beginthreadex(NULL, 0, thread_entry, t, 0, NULL);
    if (handle == 0) return CX_ERR_OOM; // out of memory or thread quota
    t->handle = (u64)handle;
    return CX_OK;
}

void thread_join(Thread *t) {
    HANDLE handle = (HANDLE)(uintptr_t)t->handle;
    ASSERT(t->handle != 0);
    WaitForSingleObject(handle, INFINITE);
    CloseHandle(handle);
    t->handle = 0;
}

ThreadId thread_self(void) {
    return (ThreadId){(u64)GetCurrentThreadId()};
}

bool thread_is_self(ThreadId id) {
    return id.value == (u64)GetCurrentThreadId();
}

Status vm_reserve(usize size, void **out) {
    *out = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
    return *out ? CX_OK : CX_ERR_OOM;
}

Status vm_commit(void *ptr, usize size) {
    return VirtualAlloc(ptr, size, MEM_COMMIT, PAGE_READWRITE) ? CX_OK : CX_ERR_OOM;
}

void vm_release(void *ptr, usize size) {
    (void)size;
    VirtualFree(ptr, 0, MEM_RELEASE);
}

u64 clock_now_ns(void) {
    static u64 freq;
    LARGE_INTEGER counter;
    u64 ticks;
    if (freq == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = (u64)f.QuadPart;
    }
    QueryPerformanceCounter(&counter);
    ticks = (u64)counter.QuadPart;
    return (ticks / freq) * 1000000000ULL + (ticks % freq) * 1000000000ULL / freq;
}

u64 clock_process_age_ns(void) {
    FILETIME created, exited, kernel, user, now;
    u64 c, n;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    GetSystemTimePreciseAsFileTime(&now);
    c = ((u64)created.dwHighDateTime << 32) | created.dwLowDateTime;
    n = ((u64)now.dwHighDateTime << 32) | now.dwLowDateTime;
    return n > c ? (n - c) * 100 : 0; // FILETIME counts 100 ns units
}

i64 clock_unix_ms(void) {
    // FILETIME counts 100 ns units from 1601-01-01, 11644473600 s before 1970.
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    return (i64)((((u64)now.dwHighDateTime << 32) | now.dwLowDateTime) / 10000) -
           11644473600000LL;
}

Status os_env_get(Arena *a, Str name, Str *out) {
    wchar_t *wname, *wval;
    DWORD need, got;

    *out = (Str){0};
    TRY(win32_wide_path(a, name, &wname));

    need = GetEnvironmentVariableW(wname, NULL, 0); // counts the terminator
    if (need <= 1) return CX_ERR_NOT_FOUND;
    wval = ARENA_ARRAY(a, wchar_t, need);
    if (!wval) return CX_ERR_OOM;
    got = GetEnvironmentVariableW(wname, wval, need);
    if (got == 0 || got >= need) return CX_ERR_NOT_FOUND; // changed under us

    return win32_utf8(a, wval, (isize)got, out);
}

i64 os_process_id(void) {
    return (i64)GetCurrentProcessId();
}

Status win32_split_command_line(Arena *a, const wchar_t *line, int *out_argc, char ***out_argv,
                                Err *err) {
    isize len = (isize)wcslen(line);
    // Every word takes at least a character and a separator.
    char **argv = ARENA_ARRAY(a, char *, len / 2 + 2);
    wchar_t *word = ARENA_ARRAY(a, wchar_t, len + 1);
    const wchar_t *p = line;
    int argc = 0;

    *out_argc = 0;
    *out_argv = NULL;
    if (!argv || !word) return ERR(err, CX_ERR_OOM, "out of memory reading the command line");
    for (;;) {
        isize n = 0;
        Str utf8;
        Status st;
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        if (argc == 0) {
            bool quoted = *p == L'"';
            if (quoted) p++;
            while (*p && (quoted ? *p != L'"' : (*p != L' ' && *p != L'\t'))) word[n++] = *p++;
            if (quoted && *p) p++;
        } else {
            bool quoted = false;
            while (*p && (quoted || (*p != L' ' && *p != L'\t'))) {
                isize slashes = 0, i;
                while (*p == L'\\') {
                    slashes++;
                    p++;
                }
                if (*p != L'"') {
                    for (i = 0; i < slashes; i++) word[n++] = L'\\';
                    if (*p && (quoted || (*p != L' ' && *p != L'\t'))) word[n++] = *p++;
                    continue;
                }
                for (i = 0; i < slashes / 2; i++) word[n++] = L'\\';
                if (slashes & 1) {
                    word[n++] = *p++;
                } else if (quoted && p[1] == L'"') {
                    word[n++] = L'"';
                    p += 2;
                } else {
                    quoted = !quoted;
                    p++;
                }
            }
        }
        st = win32_utf8(a, word, n, &utf8);
        if (st == CX_OK) st = str_to_cstr(a, utf8, &argv[argc]);
        if (st != CX_OK) return ERR(err, st, "cannot read argument %d of the command line", argc);
        argc++;
    }
    argv[argc] = NULL;
    *out_argc = argc;
    *out_argv = argv;
    return CX_OK;
}

Status os_args(Arena *a, int *argc, char ***argv, Err *err) {
    return win32_split_command_line(a, GetCommandLineW(), argc, argv, err);
}

Status os_cwd(Arena *a, Str *out) {
    wchar_t *wide;
    DWORD need, got;
    *out = (Str){0};
    need = GetCurrentDirectoryW(0, NULL); // counts the terminator
    if (need == 0) return CX_ERR_NOT_FOUND;
    wide = ARENA_ARRAY(a, wchar_t, need);
    if (!wide) return CX_ERR_OOM;
    got = GetCurrentDirectoryW(need, wide);
    if (got == 0 || got >= need) return CX_ERR_NOT_FOUND; // changed under us
    return win32_utf8(a, wide, (isize)got, out);
}

Status os_exe_path(Arena *a, Str *out) {
    // Room for any ordinary path; one longer gets the most Windows allows,
    // which is then left behind in `a`.
    enum { USUAL = 512, MOST = 32768 };
    wchar_t usual[USUAL];
    wchar_t *wide = usual;
    DWORD cap = USUAL, got;
    Status st;

    *out = (Str){0};
    got = GetModuleFileNameW(NULL, wide, cap);
    if (got >= cap) { // cut short
        cap = MOST;
        wide = ARENA_ARRAY(a, wchar_t, cap);
        if (!wide) return CX_ERR_OOM;
        got = GetModuleFileNameW(NULL, wide, cap);
    }
    if (got == 0 || got >= cap) return CX_ERR_NOT_FOUND;
    st = win32_utf8(a, wide, (isize)got, out);
    return st == CX_ERR_IO ? CX_ERR_NOT_FOUND : st;
}

bool os_is_executable_file(Arena *scratch, Str path) {
    // Windows has no execute permission: a file that exists can be run.
    return file_exists(scratch, path);
}

void os_crash_for_testing(void) {
    RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, NULL);
}

Status os_home_dir(Arena *a, Str *out) {
    return os_env_get(a, S("USERPROFILE"), out);
}

// The configuration roams with the user's profile; the rest stays on the
// machine, under one directory.
Status std_dir_get(Arena *a, StdDir which, Str *out) {
    static const Str KINDS[] = {
        [STD_DIR_DATA] = S_INIT("data"),
        [STD_DIR_CACHE] = S_INIT("cache"),
        [STD_DIR_LOG] = S_INIT("log"),
        [STD_DIR_STATE] = S_INIT("state"),
    };
    Str base, ours;
    *out = (Str){0};
    TRY(os_env_get(a, which == STD_DIR_CONFIG ? S("APPDATA") : S("LOCALAPPDATA"), &base));
    TRY(path_join(a, base, S("celix"), &ours));
    if (which == STD_DIR_CONFIG) {
        *out = ours;
        return CX_OK;
    }
    return path_join(a, ours, KINDS[which], out);
}
