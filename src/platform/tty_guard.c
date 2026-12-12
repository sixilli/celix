// The emergency restore half of platform/tty.h: what is common to every
// platform.
#include "platform/tty_internal.h"

#include "base/atomic.h"
#include "platform/crash.h"

// Process-wide by nature: there is one terminal, and a crash handler has no
// argument through which to be handed anything. Written only by the main
// thread while disarmed; read by whoever wins the race to disarm.
static struct {
    AtomicI32 armed;
    AtomicI32 hooked;
    TtyState saved;
    u8 exit_sequence[TTY_EXIT_SEQUENCE_MAX];
    isize exit_len;
} g_guard;

static void restore_on_panic(void *user, const char *expr, const char *file, int line) {
    (void)user;
    (void)expr;
    (void)file;
    (void)line;
    tty_emergency_restore();
}

void tty_guard_arm(const TtyState *saved) {
    g_guard.saved = *saved;
    crash_install();
    if (atomic_i32_exchange(&g_guard.hooked, 1) == 0) panic_add_hook(restore_on_panic, NULL);
    atomic_i32_store(&g_guard.armed, 1);
}

void tty_guard_disarm(void) {
    atomic_i32_store(&g_guard.armed, 0);
    g_guard.exit_len = 0;
}

void tty_raw_leave(TtyState *state) {
    if (!state->saved) return;
    tty_guard_disarm();
    tty_platform_restore(state);
    state->saved = false;
}

Status tty_set_exit_sequence(Str bytes) {
    i32 was_armed;
    if (bytes.len < 0 || bytes.len > TTY_EXIT_SEQUENCE_MAX) return CX_ERR_OVERFLOW;
    // Disarm while the bytes change, so that a handler never sees half of
    // the old sequence and half of the new.
    was_armed = atomic_i32_exchange(&g_guard.armed, 0);
    if (bytes.len > 0) memcpy(g_guard.exit_sequence, bytes.ptr, (usize)bytes.len);
    g_guard.exit_len = bytes.len;
    atomic_i32_store(&g_guard.armed, was_armed);
    return CX_OK;
}

void tty_emergency_restore(void) {
    // Whoever gets here first does it; anyone after finds it disarmed.
    if (atomic_i32_exchange(&g_guard.armed, 0) == 0) return;
    if (g_guard.exit_len > 0) tty_platform_write_raw(g_guard.exit_sequence, g_guard.exit_len);
    tty_platform_restore(&g_guard.saved);
}
