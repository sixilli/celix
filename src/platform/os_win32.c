#include "platform/os.h"

#include <process.h>

#include "platform/file.h"
#include "platform/win32_internal.h"

#include "port/clock.h"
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

Status os_env_get(Arena *a, Str name, Str *out) {
    wchar_t wname[64];
    wchar_t *wval;
    int wname_len;
    DWORD need, got;

    *out = (Str){0};
    if (name.len <= 0 || name.len >= (isize)ARRAY_COUNT(wname)) return CX_ERR_INVALID_ARG;
    wname_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)name.ptr,
                                    (int)name.len, wname, (int)ARRAY_COUNT(wname) - 1);
    if (wname_len <= 0) return CX_ERR_INVALID_ARG;
    wname[wname_len] = 0;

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

Status os_config_dir(Arena *a, Str *out) {
    return os_env_get(a, S("APPDATA"), out);
}
