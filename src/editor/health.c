#include "editor/health.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/clipboard.h"
#include "platform/os.h"
#include "port/clock.h"
#include "prof/prof.h"

typedef struct HealthToolInfo {
    Str exe;
    const char *name;
    const char *purpose;
} HealthToolInfo;

static const HealthToolInfo TOOLS[HEALTH_TOOL_COUNT] = {
    [HEALTH_RG] = {S_INIT("rg" CX_EXE_SUFFIX), "ripgrep", "global search"},
    [HEALTH_GIT] = {S_INIT("git" CX_EXE_SUFFIX), "git", "installing grammars"},
};

const char *health_tool_name(HealthTool tool) {
    return TOOLS[tool].name;
}

const char *health_tool_purpose(HealthTool tool) {
    return TOOLS[tool].purpose;
}

Status health_probe(Health *h, Arena *perm, Arena *scratch) {
    const u32 all = (1U << HEALTH_TOOL_COUNT) - 1;
    u64 start_ns = clock_now_ns();
    ArenaMark mark = arena_mark(scratch);
    Str path_var = {0};
    Str dir;
    isize cursor = 0;
    Status st;

    PROF_ZONE("health_probe");
    memset(h, 0, sizeof *h);

    st = os_env_get(scratch, S("PATH"), &path_var);
    if (st == CX_ERR_NOT_FOUND) st = CX_OK; // no PATH: nothing is installed

    while (st == CX_OK && h->present != all && path_list_next(path_var, &cursor, &dir)) {
        u32 t;
        for (t = 0; t < HEALTH_TOOL_COUNT && st == CX_OK; t++) {
            ArenaMark tool_mark;
            Str candidate;
            if (h->present & (1U << t)) continue;
            tool_mark = arena_mark(scratch);
            st = path_join(scratch, dir, TOOLS[t].exe, &candidate);
            if (st == CX_OK && os_is_executable_file(scratch, candidate)) {
                st = str_copy(perm, candidate, &h->path[t]);
                if (st == CX_OK) h->present |= 1U << t;
            }
            arena_rewind(tool_mark);
        }
    }

    arena_rewind(mark);
    clipboard_describe(scratch, h->clipboard, (isize)sizeof h->clipboard);
    h->probed = true;
    h->probe_ns = clock_now_ns() - start_ns;
    PROF_ZONE_END();
    return st;
}

void health_print(const Health *h, FILE *f) {
    u32 t;
    fprintf(f, "celix health\n");
    for (t = 0; t < HEALTH_TOOL_COUNT; t++) {
        if (h->present & (1U << t)) {
            fprintf(f, "  %-9s ok       %.*s\n", TOOLS[t].name, (int)h->path[t].len,
                    (const char *)h->path[t].ptr);
        } else {
            fprintf(f, "  %-9s MISSING  %s is unavailable until it is installed and on PATH\n",
                    TOOLS[t].name, TOOLS[t].purpose);
        }
    }
    fprintf(f, "  %-9s %s%s\n", "clipboard",
            strncmp(h->clipboard, "MISSING", 7) == 0 ? "" : "ok       ", h->clipboard);
    fprintf(f, "probe took %.3f ms\n", (double)h->probe_ns / 1e6);
}
