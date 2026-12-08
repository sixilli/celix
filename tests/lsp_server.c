// A stand-in language server for the tests: it speaks just enough of the
// protocol to hold a conversation, and can be told to misbehave.
//
//   test_lsp_server [manner]
//
// Manners: "good" (the default), "utf16" (an older server: counts in
// UTF-16, wants whole texts, cannot find definitions), "refuse" (answers
// the greeting with an error), "crash" (complains and dies when greeted),
// "garbage" (answers with what is no message), "badjson" (a message that
// is no JSON), "silent" (never answers a question), "link" (answers a
// question with LocationLinks), "error" (answers a question with an error),
// "ask" (asks the editor things once greeted), "slow" (keeps the answer to
// a question back until the editor next says anything).
//
// What it reads it searches as text. That is enough because the editor
// writes its JSON without spaces, and nothing here needs more.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

// One message from the editor, and what is known of it.
typedef struct Message {
    const char *manner; // how this server behaves
    const char *body;   // the whole message, as text
    long id;            // -1 if it has none
    char method[96];    // empty for an answer
    char uri[1024];     // the first document named in it, if any
} Message;

static void send(const char *body) {
    printf("Content-Length: %d\r\n\r\n%s", (int)strlen(body), body);
    fflush(stdout);
}

// The answer a "slow" server is keeping back; empty if none.
static char held[4096];

// Sends the answer to a question: now, or for a "slow" server, when the
// next message comes.
static void answer(const Message *m, const char *reply) {
    if (strcmp(m->manner, "slow") == 0) {
        snprintf(held, sizeof held, "%s", reply);
    } else {
        send(reply);
    }
}

// The whole number at the start of `text`, after any blanks; -1 if there
// is none.
static long number_at(const char *text) {
    char *end = NULL;
    long value;
    errno = 0;
    value = strtol(text, &end, 10);
    return errno != 0 || end == text ? -1 : value;
}

// The next message's body, NUL-terminated, in memory the caller frees.
// NULL at the end of input.
static char *next_message(void) {
    char line[512], *body;
    long length = -1;
    for (;;) {
        if (!fgets(line, sizeof line, stdin)) return NULL;
        if (strncmp(line, "Content-Length:", 15) == 0) length = number_at(line + 15);
        if (strcmp(line, "\r\n") == 0) break;
    }
    if (length < 0) return NULL;
    body = malloc((size_t)length + 1);
    if (!body || fread(body, 1, (size_t)length, stdin) != (size_t)length) {
        free(body);
        return NULL;
    }
    body[length] = 0;
    return body;
}

// The number after `key` in `haystack`, or -1.
static long number_after(const char *haystack, const char *key) {
    const char *at = strstr(haystack, key);
    return at ? number_at(at + strlen(key)) : -1;
}

// The string after `key` in `haystack` (up to its closing quote), copied
// into `out`. Empty if there is none.
static void string_after(const char *haystack, const char *key, char *out, size_t cap) {
    const char *at = strstr(haystack, key);
    size_t n = 0;
    out[0] = 0;
    if (!at) return;
    at += strlen(key);
    while (at[n] && at[n] != '"' && n + 1 < cap) n++;
    memcpy(out, at, n);
    out[n] = 0;
}

static int is(const char *a, const char *b) {
    return strcmp(a, b) == 0;
}

// --- The greeting ---------------------------------------------------------------------

// Returns non-zero to end the program, with that exit code.
static int on_initialize(const Message *m) {
    char reply[4096];
    if (is(m->manner, "crash")) {
        fprintf(stderr, "first line\nI cannot go on\n");
        return 3;
    }
    if (is(m->manner, "garbage")) {
        printf("this is not the protocol at all\r\n\r\n");
        fflush(stdout);
    } else if (is(m->manner, "badjson")) {
        send("{\"jsonrpc\": oops");
    } else if (is(m->manner, "refuse")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32002,"
                 "\"message\":\"no licence\"}}",
                 m->id);
        send(reply);
    } else if (is(m->manner, "utf16")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"capabilities\":"
                 "{\"textDocumentSync\":1}}}",
                 m->id);
        send(reply);
    } else {
        // With spaces, as a real server might write it, and fields the
        // editor passes over.
        snprintf(reply, sizeof reply,
                 "{ \"jsonrpc\": \"2.0\", \"id\": %ld, \"result\": { \"capabilities\": {"
                 "\"positionEncoding\":\"utf-8\","
                 "\"textDocumentSync\":{\"openClose\":true,\"change\":2},"
                 "\"definitionProvider\":%s,\"declarationProvider\":true,"
                 "\"typeDefinitionProvider\":{},\"implementationProvider\":true,"
                 "\"referencesProvider\":true},"
                 "\"serverInfo\":{\"name\":\"stand-in\"} } }",
                 m->id, is(m->manner, "link") ? "{\"workDoneProgress\":false}" : "true");
        send(reply);
    }
    return 0;
}

static void on_initialized(const Message *m) {
    if (!is(m->manner, "ask")) return;
    send("{\"jsonrpc\":\"2.0\",\"id\":900,\"method\":\"workspace/configuration\","
         "\"params\":{\"items\":[{\"section\":\"a\"},{\"section\":\"b\"}]}}");
    send("{\"jsonrpc\":\"2.0\",\"id\":\"reg-1\",\"method\":\"client/registerCapability\","
         "\"params\":{\"registrations\":[]}}");
    send("{\"jsonrpc\":\"2.0\",\"id\":902,\"method\":\"workspace/applyEdit\","
         "\"params\":{}}");
    send("{\"jsonrpc\":\"2.0\",\"method\":\"window/logMessage\","
         "\"params\":{\"type\":3,\"message\":\"not shown\"}}");
}

// The editor's answer to something asked above, said back to it as a
// message so the test can see what it was. Quotes are turned to
// apostrophes to sit inside a string.
static void on_answer(const Message *m) {
    char said[512], reply[4096];
    size_t i, n = strlen(m->body) < sizeof said - 1 ? strlen(m->body) : sizeof said - 1;
    if (!is(m->manner, "ask")) return;
    for (i = 0; i < n; i++) said[i] = m->body[i] == '"' ? '\'' : m->body[i];
    said[n] = 0;
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
             "\"params\":{\"type\":3,\"message\":\"%s\"}}",
             said);
    send(reply);
}

// --- Documents ------------------------------------------------------------------------

static void on_did_open(const Message *m) {
    char language[64], reply[4096];
    string_after(m->body, "\"languageId\":\"", language, sizeof language);
    // Two things wrong, one with every field and one with few; and one
    // with no range, which is not a diagnostic at all.
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"version\":%ld,\"diagnostics\":["
             "{\"range\":{\"start\":{\"line\":1,\"character\":2},"
             "\"end\":{\"line\":1,\"character\":5}},\"severity\":2,"
             "\"source\":\"stand-in\",\"message\":\"opened as %s\",\"code\":\"W1\"},"
             "{\"message\":\"nowhere\"},"
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"message\":\"caf\\u00e9 \\\"q\\\"\"}]}}",
             m->uri, number_after(m->body, "\"version\":"), language);
    send(reply);
}

// Says what it was told: the version, whether it was a change or the
// whole text, and the text of the (first) change.
static void on_did_change(const Message *m) {
    char changed[256], reply[4096];
    string_after(m->body, "\"text\":\"", changed, sizeof changed);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"diagnostics\":["
             "{\"range\":{\"start\":{\"line\":%ld,\"character\":%ld},"
             "\"end\":{\"line\":0,\"character\":0}},\"severity\":1,"
             "\"message\":\"v%ld %s [%s]\"}]}}",
             m->uri, number_after(m->body, "\"start\":{\"line\":"),
             number_after(m->body, "\"character\":"), number_after(m->body, "\"version\":"),
             strstr(m->body, "\"range\":") ? "change" : "whole", changed);
    send(reply);
}

static void on_did_save(const Message *m) {
    (void)m;
    send("{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
         "\"params\":{\"type\":1,\"message\":\"saved badly\"}}");
}

static void on_did_close(const Message *m) {
    char reply[4096];
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"diagnostics\":[]}}",
             m->uri);
    send(reply);
}

// --- Questions ------------------------------------------------------------------------

static void on_definition(const Message *m) {
    long line = number_after(m->body, "\"line\":");
    long character = number_after(m->body, "\"character\":");
    char reply[4096];
    if (is(m->manner, "silent")) return; // never answers
    if (is(m->manner, "error")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32603,"
                 "\"message\":\"index not built\"}}",
                 m->id);
    } else if (is(m->manner, "link")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"targetUri\":\"%s.h\","
                 "\"targetRange\":{\"start\":{\"line\":0,\"character\":0},"
                 "\"end\":{\"line\":9,\"character\":0}},"
                 "\"targetSelectionRange\":{\"start\":{\"line\":%ld,\"character\":%ld},"
                 "\"end\":{\"line\":%ld,\"character\":%ld}}},{\"bogus\":1}]}",
                 m->id, m->uri, line + 10, character, line + 10, character + 3);
    } else if (line == 0) {
        // Nothing is defined on the first line.
        snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":null}", m->id);
    } else if (line == 1) {
        // One place, not in a list.
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"uri\":\"%s\","
                 "\"range\":{\"start\":{\"line\":7,\"character\":%ld},"
                 "\"end\":{\"line\":7,\"character\":9}}}}",
                 m->id, m->uri, character);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":%ld,\"character\":0},"
                 "\"end\":{\"line\":%ld,\"character\":4}}},"
                 "{\"uri\":\"file:///other.c\",\"range\":{\"start\":{\"line\":3,"
                 "\"character\":1},\"end\":{\"line\":3,\"character\":2}}}]}",
                 m->id, m->uri, line * 2, line * 2);
    }
    answer(m, reply);
}

// The other questions about one place: each is answered with a line of
// its own, at the column asked from.
static void on_other_place(const Message *m) {
    long line = 4;
    char reply[4096];
    if (is(m->method, "textDocument/declaration")) line = 2;
    if (is(m->method, "textDocument/typeDefinition")) line = 3;
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"uri\":\"%s\","
             "\"range\":{\"start\":{\"line\":%ld,\"character\":%ld},"
             "\"end\":{\"line\":%ld,\"character\":9}}}]}",
             m->id, m->uri, line, number_after(m->body, "\"character\":"), line);
    answer(m, reply);
}

// Uses: the first three lines of the file asked about; and, if the
// declaration was asked for too, one elsewhere.
static void on_references(const Message *m) {
    char reply[4096];
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
             "{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":0,\"character\":4},"
             "\"end\":{\"line\":0,\"character\":5}}},"
             "{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":1,\"character\":4},"
             "\"end\":{\"line\":1,\"character\":5}}},"
             "{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":2,\"character\":4},"
             "\"end\":{\"line\":2,\"character\":5}}}%s]}",
             m->id, m->uri, m->uri, m->uri,
             strstr(m->body, "\"includeDeclaration\":true")
                 ? ",{\"uri\":\"file:///other.c\",\"range\":{\"start\":{\"line\":3,"
                   "\"character\":1},\"end\":{\"line\":3,\"character\":2}}}"
                 : "");
    answer(m, reply);
}

static void on_shutdown(const Message *m) {
    char reply[256];
    snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":null}", m->id);
    send(reply);
}

typedef struct Handler {
    const char *method;
    void (*handle)(const Message *m);
} Handler;

static const Handler HANDLERS[] = {
    {"initialized", on_initialized},
    {"textDocument/didOpen", on_did_open},
    {"textDocument/didChange", on_did_change},
    {"textDocument/didSave", on_did_save},
    {"textDocument/didClose", on_did_close},
    {"textDocument/definition", on_definition},
    {"textDocument/declaration", on_other_place},
    {"textDocument/typeDefinition", on_other_place},
    {"textDocument/implementation", on_other_place},
    {"textDocument/references", on_references},
    {"shutdown", on_shutdown},
};

int main(int argc, char **argv) {
    char *body;
#ifdef _WIN32
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
#endif
    while ((body = next_message()) != NULL) {
        Message m;
        size_t i;
        int ends = 0;
        m.manner = argc > 1 ? argv[1] : "good";
        m.body = body;
        m.id = number_after(body, "\"id\":");
        string_after(body, "\"method\":\"", m.method, sizeof m.method);
        string_after(body, "\"uri\":\"", m.uri, sizeof m.uri);
        if (held[0]) {
            send(held);
            held[0] = 0;
        }

        if (is(m.method, "initialize")) {
            ends = on_initialize(&m);
        } else if (is(m.method, "exit")) {
            ends = -1;
        } else if (m.method[0] == 0) {
            on_answer(&m);
        } else {
            for (i = 0; i < sizeof HANDLERS / sizeof HANDLERS[0]; i++) {
                if (is(m.method, HANDLERS[i].method)) HANDLERS[i].handle(&m);
            }
        }
        free(body);
        if (ends) return ends < 0 ? 0 : ends;
    }
    return 1; // input ended without a goodbye
}
