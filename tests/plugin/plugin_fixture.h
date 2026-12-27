// What the tests of plugins share, over the editor's fixture.
#ifndef CELIX_TESTS_PLUGIN_FIXTURE_H
#define CELIX_TESTS_PLUGIN_FIXTURE_H

#include "core/num.h"
#include "plugin/plugins.h"

#include "editor_fixture.h"
#include "test.h"

// True if the newest message said, on the message line or not, has `part`.
static inline bool last_said(const Fixture *f, const char *part) {
    const char *text = f->ed.messages_said > 0
                           ? f->ed.messages[(f->ed.messages_said - 1) % EDITOR_MESSAGES_KEPT].text
                           : "";
    bool ok = strstr(text, part) != NULL;
    if (!ok) fprintf(stderr, "  the last message is \"%s\"\n", text);
    return ok;
}

// True if any message kept has `part`.
static inline bool said(const Fixture *f, const char *part) {
    isize i, kept = num_min(f->ed.messages_said, EDITOR_MESSAGES_KEPT);
    for (i = 0; i < kept; i++) {
        if (strstr(f->ed.messages[i].text, part)) return true;
    }
    fprintf(stderr, "  no message has \"%s\"\n", part);
    return false;
}

// Runs the command called `name` with a count of `count`; CX_ERR_NOT_FOUND
// if there is none.
static inline Status run(Fixture *f, const char *name, isize count) {
    isize id = command_lookup(&f->ed, str_from_cstr(name));
    return id < 0 ? CX_ERR_NOT_FOUND : command_run_counted(&f->ed, id, count);
}

static inline const Plugin *plugin_called(const Plugins *p, const char *name) {
    isize i;
    for (i = 0; i < p->list.len; i++) {
        if (strcmp(p->list.items[i]->name, name) == 0) return p->list.items[i];
    }
    return NULL;
}

static inline bool state_is(const Plugins *p, const char *name, PluginState state) {
    const Plugin *plugin = plugin_called(p, name);
    return plugin && plugin->state == state;
}

// True if a frame drawn now has `part` on some row. Says what the rows are
// if it is not there and `want`; false if it is there and not `want`.
static inline bool screen_has(Fixture *f, const char *part, bool want) {
    Grid g;
    ViewCursor cursor;
    char row[512];
    i32 y;
    bool found = false;
    if (!draw(f, &g, &cursor)) return false;
    for (y = 0; y < g.height && !found; y++) {
        found = row_text(&g, y, row) && strstr(row, part) != NULL;
    }
    if (found != want) {
        fprintf(stderr, "  \"%s\" is%s on the screen:\n", part, found ? "" : " not");
        for (y = 0; y < g.height; y++) {
            if (row_text(&g, y, row)) fprintf(stderr, "  %2d|%s\n", (int)y, row);
        }
    }
    return found == want;
}

#endif
