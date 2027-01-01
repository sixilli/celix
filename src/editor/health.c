#include "editor/health.h"

#include "core/str.h"
#include "platform/clipboard.h"
#include "platform/os.h"
#include "port/clock.h"
#include "prof/prof.h"

typedef struct HealthToolInfo {
    Str exe;
    const char *name;
    const char *purpose;
    const char *home; // where to read how to install it
} HealthToolInfo;

static const HealthToolInfo TOOLS[HEALTH_TOOL_COUNT] = {
    [HEALTH_RG] = {S_INIT("rg" CX_EXE_SUFFIX), "ripgrep", "global search",
                   "https://github.com/BurntSushi/ripgrep#installation"},
    [HEALTH_GIT] = {S_INIT("git" CX_EXE_SUFFIX), "git", "installing grammars and the diff gutter",
                    "https://git-scm.com/downloads"},
};

Status health_probe(Health *h, Arena *perm, Arena *scratch) {
    u64 start_ns = clock_now_ns();
    Str exes[HEALTH_TOOL_COUNT];
    Status st;
    u32 t;

    PROF_ZONE("health_probe");
    memset(h, 0, sizeof *h);
    for (t = 0; t < HEALTH_TOOL_COUNT; t++) exes[t] = TOOLS[t].exe;
    st = os_find_commands(perm, scratch, exes, HEALTH_TOOL_COUNT, h->path);
    if (st == CX_OK) st = clipboard_probe(&h->clipboard_tools, perm, scratch);
    if (st != CX_OK) {
        PROF_ZONE_END();
        return st;
    }
    clipboard_describe(&h->clipboard_tools, perm, scratch, h->clipboard, (isize)sizeof h->clipboard);
    h->probe_ns = clock_now_ns() - start_ns;
    PROF_ZONE_END();
    return CX_OK;
}

Status health_copy(Health *dst, const Health *src, Arena *perm) {
    Health copy = *src;
    u32 t;
    for (t = 0; t < HEALTH_TOOL_COUNT; t++) copy.path[t] = (Str){0};
    copy.clipboard_tools = (Clipboard){0};
    for (t = 0; t < HEALTH_TOOL_COUNT; t++) {
        if (src->path[t].len > 0) TRY(str_copy(perm, src->path[t], &copy.path[t]));
    }
    TRY(clipboard_copy(&copy.clipboard_tools, &src->clipboard_tools, perm));
    *dst = copy;
    return CX_OK;
}

Status health_append(const Health *h, StrBuf *out) {
    u32 t;
    TRY(strbuf_append(out, S("celix health\n")));
    for (t = 0; t < HEALTH_TOOL_COUNT; t++) {
        if (h->path[t].len > 0) {
            TRY(strbuf_appendf(out, "  %-9s ok       %.*s\n", TOOLS[t].name, (int)h->path[t].len,
                               (const char *)h->path[t].ptr));
        } else {
            TRY(strbuf_appendf(out,
                               "  %-9s MISSING  %s is unavailable until it is installed and on PATH\n",
                               TOOLS[t].name, TOOLS[t].purpose));
        }
    }
    if (strncmp(h->clipboard, "MISSING", 7) == 0) {
        TRY(strbuf_appendf(
            out,
            "  %-9s ok       terminal only (OSC 52): yanks reach the clipboard if the\n"
            "                     terminal allows it; nothing can be pasted from it.\n"
            "                     For both, %s\n",
            "clipboard", h->clipboard + 9));
    } else {
        TRY(strbuf_appendf(out, "  %-9s ok       %s\n", "clipboard", h->clipboard));
    }
    return strbuf_appendf(out, "probe took %.3f ms\n", (double)h->probe_ns / 1e6);
}

Status health_missing_text(HealthTool tool, StrBuf *out) {
    const HealthToolInfo *t = &TOOLS[tool];
    return strbuf_appendf(out,
                          "%s (%.*s) is not installed.\n"
                          "Without it, %s is unavailable. Install it and put it on PATH:\n%s",
                          t->name, (int)t->exe.len, (const char *)t->exe.ptr, t->purpose,
                          t->home);
}
