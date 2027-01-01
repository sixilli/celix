// Health: which optional external tools are installed. Probed once per
// session and never refreshed; `celix --health` shows the result.
#ifndef CELIX_EDITOR_HEALTH_H
#define CELIX_EDITOR_HEALTH_H

#include "base/base.h"
#include "core/strbuf.h"
#include "mem/arena.h"
#include "platform/clipboard.h"

typedef enum HealthTool {
    HEALTH_RG,
    HEALTH_GIT,
    HEALTH_TOOL_COUNT
} HealthTool;

typedef struct Health {
    Str path[HEALTH_TOOL_COUNT]; // empty when the tool is missing
    Clipboard clipboard_tools;   // resolved clipboard helpers, kept in `perm`
    char clipboard[96]; // how the system clipboard is reached, or why it cannot be
    u64 probe_ns;       // how long the probe took
} Health;

// Looks each tool up on PATH. Found paths are allocated in `perm`; `scratch` is left as
// it was found. A missing tool is not an error.
MUST_CHECK Status health_probe(Health *h, Arena *perm, Arena *scratch);

// Copies `src` into `dst`, duplicating any found tool paths into `perm`.
MUST_CHECK Status health_copy(Health *dst, const Health *src, Arena *perm);

// Appends the health summary (optional tools, clipboard, probe time) to `out`.
MUST_CHECK Status health_append(const Health *h, StrBuf *out);

// Appends to `out`, for a person, that `tool` is not installed, what is
// unavailable without it, and where to get it: a few lines, for a popup.
MUST_CHECK Status health_missing_text(HealthTool tool, StrBuf *out);

#endif
