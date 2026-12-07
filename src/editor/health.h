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
    bool probed;
    u32 present; // bit (1 << HealthTool) set when found
    Str path[HEALTH_TOOL_COUNT];
    char clipboard[96]; // how the system clipboard is reached, or why it cannot be
    u64 probe_ns;       // how long the probe took
} Health;

// Walks PATH once. Found paths are copied into `perm`; `scratch` is left as
// it was found. A missing tool is not an error.
MUST_CHECK Status health_probe(Health *h, Arena *perm, Arena *scratch);

static inline bool health_has(const Health *h, HealthTool tool) {
    return (h->present & (1U << tool)) != 0;
}

const char *health_tool_name(HealthTool tool);
// What the user loses without the tool; used in the "please install" popup.
const char *health_tool_purpose(HealthTool tool);

void health_print(const Health *h, FILE *f);

#endif
