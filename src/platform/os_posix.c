// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/os.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h> // _NSGetExecutablePath
#endif

#include "core/path.h"
#include "core/str.h"
#include "port/clock.h"
#include "port/std_dir.h"
#include "port/thread.h"
#include "port/vm.h"

_Static_assert(sizeof(pthread_mutex_t) <= sizeof(Mutex), "Mutex storage is too small");
_Static_assert(sizeof(pthread_t) <= sizeof(u64), "Thread handle storage is too small");

// With default attributes these calls fail only on misuse (an invalid or
// already-destroyed mutex), which is a programmer error.
void mutex_init(Mutex *m) {
    int rc = pthread_mutex_init((pthread_mutex_t *)m->storage, NULL);
    ASSERT(rc == 0);
    (void)rc;
}

void mutex_destroy(Mutex *m) {
    int rc = pthread_mutex_destroy((pthread_mutex_t *)m->storage);
    ASSERT(rc == 0);
    (void)rc;
}

void mutex_lock(Mutex *m) {
    int rc = pthread_mutex_lock((pthread_mutex_t *)m->storage);
    ASSERT(rc == 0);
    (void)rc;
}

void mutex_unlock(Mutex *m) {
    int rc = pthread_mutex_unlock((pthread_mutex_t *)m->storage);
    ASSERT(rc == 0);
    (void)rc;
}

static void *thread_entry(void *param) {
    Thread *t = param;
    t->fn(t->arg);
    return NULL;
}

Status thread_start(Thread *t, ThreadFn fn, void *arg) {
    pthread_t handle;
    t->fn = fn;
    t->arg = arg;
    t->handle = 0;
    if (pthread_create(&handle, NULL, thread_entry, t) != 0) return CX_ERR_OOM;
    memcpy(&t->handle, &handle, sizeof handle);
    return CX_OK;
}

void thread_join(Thread *t) {
    pthread_t handle;
    memcpy(&handle, &t->handle, sizeof handle);
    pthread_join(handle, NULL);
    t->handle = 0;
}

ThreadId thread_self(void) {
    pthread_t self = pthread_self();
    ThreadId id = {0};
    memcpy(&id.value, &self, sizeof self);
    return id;
}

bool thread_is_self(ThreadId id) {
    pthread_t other;
    memcpy(&other, &id.value, sizeof other);
    return pthread_equal(other, pthread_self()) != 0;
}

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

Status vm_reserve(usize size, void **out) {
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    *out = p == MAP_FAILED ? NULL : p;
    return *out ? CX_OK : CX_ERR_OOM;
}

Status vm_commit(void *ptr, usize size) {
    return mprotect(ptr, size, PROT_READ | PROT_WRITE) == 0 ? CX_OK : CX_ERR_OOM;
}

void vm_release(void *ptr, usize size) {
    munmap(ptr, size);
}

u64 clock_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ULL + (u64)ts.tv_nsec;
}

u64 clock_process_age_ns(void) {
    return 0; // no portable, precise source
}

i64 clock_unix_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (i64)ts.tv_sec * 1000 + (i64)ts.tv_nsec / 1000000;
}

Status os_env_get(Arena *a, Str name, Str *out) {
    char name_buf[64];
    const char *val;
    (void)a; // the environment block outlives every arena; return a view
    *out = (Str){0};
    if (name.len <= 0 || name.len >= (isize)sizeof name_buf) return CX_ERR_INVALID_ARG;
    memcpy(name_buf, name.ptr, (usize)name.len);
    name_buf[name.len] = 0;
    val = getenv(name_buf);
    if (!val || !val[0]) return CX_ERR_NOT_FOUND;
    *out = str_from_cstr(val);
    return CX_OK;
}

bool os_is_executable_file(Arena *scratch, Str path) {
    bool result = false;
    ArenaMark mark = arena_mark(scratch);
    char *cpath = NULL;
    if (path.len > 0 && str_to_cstr(scratch, path, &cpath) == CX_OK) {
        struct stat sb;
        result = stat(cpath, &sb) == 0 && S_ISREG(sb.st_mode) && access(cpath, X_OK) == 0;
    }
    arena_rewind(mark);
    return result;
}

i64 os_process_id(void) {
    return (i64)getpid();
}

Status os_args(Arena *a, int *argc, char ***argv, Err *err) {
    (void)a;
    (void)argc;
    (void)argv;
    (void)err;
    return CX_OK;
}

Status os_cwd(Arena *a, Str *out) {
    usize cap = 512;
    *out = (Str){0};
    // Twice the room each time until it fits; PATH_MAX is not a real limit.
    while (cap <= MB(1)) {
        ArenaMark mark = arena_mark(a);
        char *buf = arena_push(a, cap, 1);
        if (!buf) return CX_ERR_OOM;
        if (getcwd(buf, cap)) {
            *out = str_from_cstr(buf);
            return CX_OK;
        }
        arena_rewind(mark);
        if (errno != ERANGE) return CX_ERR_NOT_FOUND;
        cap *= 2;
    }
    return CX_ERR_NOT_FOUND;
}

// There is no POSIX call for this; each system has its own way. Where
// neither is known the answer is "not found", and what would have been
// found beside the program has to be pointed to by other means. Linux
// gives the file itself. macOS gives the path the program was started by,
// which may be a link to it (bin/celix of an installed celix is one), so
// the links are followed here; a path that cannot be followed is given as
// it came.
Status os_exe_path(Arena *a, Str *out) {
    usize cap = 512;
    *out = (Str){0};
    // Twice the room each time until it fits; PATH_MAX is not a real limit.
    while (cap <= MB(1)) {
        ArenaMark mark = arena_mark(a);
        char *buf = arena_push(a, cap, 1);
        if (!buf) return CX_ERR_OOM;
#ifdef __APPLE__
        {
            u32 size = (u32)cap;
            if (_NSGetExecutablePath(buf, &size) == 0) {
                char *real = arena_push(a, PATH_MAX, 1);
                if (!real) return CX_ERR_OOM;
                *out = str_from_cstr(realpath(buf, real) ? real : buf);
                return CX_OK;
            }
        }
#elif defined(__linux__)
        {
            ssize_t got = readlink("/proc/self/exe", buf, cap);
            if (got <= 0) {
                arena_rewind(mark);
                return CX_ERR_NOT_FOUND;
            }
            if ((usize)got < cap) { // not cut short
                *out = (Str){(const u8 *)buf, (isize)got};
                return CX_OK;
            }
        }
#else
        arena_rewind(mark);
        return CX_ERR_NOT_FOUND;
#endif
        arena_rewind(mark);
        cap *= 2;
    }
    return CX_ERR_NOT_FOUND;
}

void os_crash_for_testing(void) {
    // If the signal cannot be raised there is nothing else to try: the
    // caller is told nothing, and carries on.
    int failed = raise(SIGSEGV);
    (void)failed;
}

Status os_home_dir(Arena *a, Str *out) {
    return os_env_get(a, S("HOME"), out);
}

Status std_dir_get(Arena *a, StdDir which, Str *out) {
    static const struct {
        Str variable;
        Str under_home; // where it is when the variable does not say
    } PLACES[] = {
        [STD_DIR_CONFIG] = {S_INIT("XDG_CONFIG_HOME"), S_INIT(".config")},
        [STD_DIR_DATA] = {S_INIT("XDG_DATA_HOME"), S_INIT(".local/share")},
        [STD_DIR_CACHE] = {S_INIT("XDG_CACHE_HOME"), S_INIT(".cache")},
        [STD_DIR_LOG] = {S_INIT("XDG_STATE_HOME"), S_INIT(".local/state")},
        [STD_DIR_STATE] = {S_INIT("XDG_STATE_HOME"), S_INIT(".local/state")},
    };
    Str base;
    *out = (Str){0};
    if (os_env_get(a, PLACES[which].variable, &base) != CX_OK || !path_is_absolute(base)) {
        Str home;
        TRY(os_home_dir(a, &home));
        TRY(path_join(a, home, PLACES[which].under_home, &base));
    }
    return path_join(a, base, S("celix"), out);
}
