// Health: which optional external tools are installed. Probed once per
// session and never refreshed; `celix --health` shows the result.
#ifndef CELIX_EDITOR_HEALTH_H
#define CELIX_EDITOR_HEALTH_H

#include <stdio.h>

#include "mem/arena.h"
#include "base/base.h"

typedef enum HealthTool {
    HEALTH_RG,
    HEALTH_GIT,
    HEALTH_TOOL_COUNT
} HealthTool;

typedef struct Health {
    Str path[HEALTH_TOOL_COUNT]; // empty when the tool is missing
    char clipboard[96]; // how the system clipboard is reached, or why it cannot be
    u64 probe_ns;       // how long the probe took
} Health;

// Looks each tool up on PATH. Found paths are allocated in `perm`; `scratch` is left as
// it was found. A missing tool is not an error.
MUST_CHECK Status health_probe(Health *h, Arena *perm, Arena *scratch);

void health_print(const Health *h, FILE *f);

#endif
