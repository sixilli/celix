// A stand-in language server for the tests: it speaks just enough of the
// protocol to hold a conversation, and can be told to misbehave.
//
//   test_lsp_server [manner]
//
// Manners: "good" (the default), "utf16" (an older server: counts in
// UTF-16, wants whole texts, cannot find definitions), "refuse" (answers
// the greeting with an error), "crash" (complains and dies when greeted),
// "garbage" (answers with what is no message), "badjson" (a message that
// is no JSON), "silent" (never answers a question, nor the request to shut
// down; says so when a question is called off), "mute" (never answers
// anything, the greeting included), "link" (answers a question with
// LocationLinks, and wants to hear of saves without the text), "error"
// (answers a question with an error), "ask" (asks the editor things once
// greeted), "slow" (keeps the answer to a question back until the editor
// next says anything), "fragile" (dies when told a document was saved),
// "format" (formats documents and stretches of them, and is slow), "formatfast" (formats them at
// once), "formatfail" (refuses to format), "formatmute" (refuses the first
// stretch it is asked to format and never answers the others), "signature" (says what call a place is in, and by what characters
// being typed it is worth asking), "respell" (names
// documents in its reports as another writer of the same names would: a
// lower-case drive, escapes), "stale" (follows a report for a change with
// one for the version before it), "marked" (answers hover questions in the
// protocol's older forms), "rename" (renames, in two files, and when a
// document is saved asks the editor to make edits of its own), "settings" (says
// what it was given as initialisation options, asks for four sections of
// the configuration and says what it was answered), "progress" (begins and
// reports on some work once greeted and ends it when a document is saved;
// logs a line and writes one to its error stream), "complete" (offers
// completions, and says more of them when asked; see on_completion; and
// signatures as "signature" does), "actions" (offers code actions, resolves
// them and runs their commands; see on_code_action), "hints" (gives inlay
// hints; see on_inlay_hint), "hintslow" (gives them as "slow" answers),
// "related" (reports three diagnostics, with related information that is two
// places, one, and a list that cannot be read), "workspace" (reports on a
// file that is not open when the first document is opened, and says what is
// wrong across the project when asked; see on_workspace_diagnostic), "pull"
// (does not report unasked but says what is wrong with a document when asked,
// and asks for every one to be asked again when one is saved; see
// on_diagnostic), "pullslow" (as "pull" with the answer kept back as "slow"
// does), "pullretry" (as "pull", but asks to be asked again the first time),
// "pullerror" (answers every such question with an error), "tokens" (gives
// semantic tokens, and changes to its last answer; see on_semantic_tokens),
// "tokensbad" (answers with changes to an answer it never gave), "tokensslow"
// (gives them as "slow" answers), "tokensmany" (gives them as "tokens" does,
// but with enough tokens of no length after them that the editor decodes the
// answer on a worker), "lens" (gives code lenses, resolves them and runs their
// command; see on_code_lens), "lensplain" (gives the same lenses and does not
// offer to resolve them), "calls"
// (says who calls what; see on_call_hierarchy).
// Only "utf16" does not want to hear of saves; the rest want the text too.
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
    if (strcmp(m->manner, "slow") == 0 || strcmp(m->manner, "format") == 0 ||
        strcmp(m->manner, "hintslow") == 0 || strcmp(m->manner, "pullslow") == 0 ||
        strcmp(m->manner, "tokensslow") == 0) {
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

// Whether the manner is one of those that is asked what is wrong with a
// document, and does not say unasked.
static int pulls(const char *manner) {
    return is(manner, "pull") || is(manner, "pullslow") || is(manner, "pullretry") ||
           is(manner, "pullerror");
}

// --- The greeting ---------------------------------------------------------------------

// What a "settings" server was given as initialisation options, quotes
// turned to apostrophes to sit inside a string.
static char told[400];

// Returns non-zero to end the program, with that exit code.
static int on_initialize(const Message *m) {
    char reply[4096];
    if (is(m->manner, "settings")) {
        const char *key = "\"initializationOptions\":";
        const char *from = strstr(m->body, key);
        const char *to;
        size_t i, n = 0;
        if (from) {
            from += strlen(key);
            to = strstr(from, ",\"workspaceFolders\"");
            n = to ? (size_t)(to - from) : strlen(from);
        }
        for (i = 0; i < n && i + 1 < sizeof told; i++) told[i] = from[i] == '"' ? '\'' : from[i];
        told[i] = 0;
    }
    if (is(m->manner, "crash")) {
        fprintf(stderr, "first line\nI cannot go on\n");
        return 3;
    }
    if (is(m->manner, "mute")) return 0;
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
                 "\"textDocumentSync\":{\"openClose\":true,\"change\":2,\"save\":%s},"
                 "\"definitionProvider\":%s,\"declarationProvider\":true,"
                 "\"typeDefinitionProvider\":{},\"implementationProvider\":true,"
                 "\"referencesProvider\":true,\"hoverProvider\":true,"
                 "\"documentHighlightProvider\":true,"
                 "\"documentSymbolProvider\":true,\"workspaceSymbolProvider\":{}%s%s%s%s},"
                 "\"serverInfo\":{\"name\":\"stand-in\"} } }",
                 m->id, is(m->manner, "link") ? "true" : "{\"includeText\":true}",
                 is(m->manner, "link") ? "{\"workDoneProgress\":false}" : "true",
                 is(m->manner, "format") || is(m->manner, "formatfast") ||
                         is(m->manner, "formatfail") || is(m->manner, "formatmute")
                     ? ",\"documentFormattingProvider\":{},\"documentRangeFormattingProvider\":true"
                 : is(m->manner, "rename") ? ",\"renameProvider\":{\"prepareProvider\":true}"
                 : is(m->manner, "signature") || is(m->manner, "complete")
                     ? ",\"signatureHelpProvider\":{"
                       "\"triggerCharacters\":[\"(\",\",\",\"<>\",\"«\"],"
                       "\"retriggerCharacters\":[\")\"]}"
                     : "",
                 is(m->manner, "complete")
                     ? ",\"completionProvider\":{\"triggerCharacters\":[\".\",\"->\"],"
                       "\"resolveProvider\":true}"
                     : "",
                 is(m->manner, "actions")
                     ? ",\"codeActionProvider\":{\"resolveProvider\":true},"
                       "\"executeCommandProvider\":{\"commands\":[\"celix.run\"]}"
                 : is(m->manner, "lens")
                     ? ",\"codeLensProvider\":{\"resolveProvider\":true},"
                       "\"executeCommandProvider\":{\"commands\":[\"celix.run\"]}"
                 : is(m->manner, "lensplain")
                     ? ",\"codeLensProvider\":{}"
                 : is(m->manner, "hints") || is(m->manner, "hintslow")
                     ? ",\"inlayHintProvider\":{\"resolveProvider\":false}"
                 : is(m->manner, "workspace")
                     ? ",\"diagnosticProvider\":{\"interFileDependencies\":true,"
                       "\"workspaceDiagnostics\":true}"
                 : pulls(m->manner)
                     ? ",\"diagnosticProvider\":{\"interFileDependencies\":false,"
                       "\"workspaceDiagnostics\":false}"
                     : "",
                 is(m->manner, "tokens") || is(m->manner, "tokensbad") ||
                         is(m->manner, "tokensslow") || is(m->manner, "tokensmany")
                     ? ",\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":"
                       "[\"variable\",\"function\",\"type\",\"keyword\"],"
                       "\"tokenModifiers\":[\"declaration\",\"defaultLibrary\"]},"
                       "\"full\":{\"delta\":true}}"
                 : is(m->manner, "calls") ? ",\"callHierarchyProvider\":true"
                                          : "");
        send(reply);
    }
    return 0;
}

static void on_initialized(const Message *m) {
    char reply[1024];
    if (is(m->manner, "settings")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
                 "\"params\":{\"type\":3,\"message\":\"options %s\"}}",
                 told);
        send(reply);
        send("{\"jsonrpc\":\"2.0\",\"id\":900,\"method\":\"workspace/configuration\","
             "\"params\":{\"items\":[{\"section\":\"alpha.beta\"},{\"section\":\"nothing\"},"
             "{\"section\":\"list\"},{\"scopeUri\":\"file:///x\"}]}}");
        return;
    }
    if (is(m->manner, "progress")) {
        send("{\"jsonrpc\":\"2.0\",\"id\":910,\"method\":\"window/workDoneProgress/create\","
             "\"params\":{\"token\":\"t1\"}}");
        send("{\"jsonrpc\":\"2.0\",\"method\":\"$/progress\",\"params\":{\"token\":\"t1\","
             "\"value\":{\"kind\":\"begin\",\"title\":\"indexing\",\"percentage\":0}}}");
        send("{\"jsonrpc\":\"2.0\",\"method\":\"$/progress\",\"params\":{\"token\":\"t1\","
             "\"value\":{\"kind\":\"report\",\"message\":\"3/7\",\"percentage\":42}}}");
        send("{\"jsonrpc\":\"2.0\",\"method\":\"window/logMessage\","
             "\"params\":{\"type\":3,\"message\":\"indexed 3 files\"}}");
        fprintf(stderr, "cache is cold\n");
        fflush(stderr);
        return;
    }
    if (!is(m->manner, "ask")) return;
    send("{\"jsonrpc\":\"2.0\",\"id\":900,\"method\":\"workspace/configuration\","
         "\"params\":{\"items\":[{\"section\":\"a\"},{\"section\":\"b\"}]}}");
    send("{\"jsonrpc\":\"2.0\",\"id\":\"reg-1\",\"method\":\"client/registerCapability\","
         "\"params\":{\"registrations\":[]}}");
    send("{\"jsonrpc\":\"2.0\",\"id\":902,\"method\":\"workspace/applyEdit\","
         "\"params\":{}}");
    send("{\"jsonrpc\":\"2.0\",\"id\":903,\"method\":\"workspace/workspaceFolders\"}");
    send("{\"jsonrpc\":\"2.0\",\"method\":\"window/logMessage\","
         "\"params\":{\"type\":3,\"message\":\"not shown\"}}");
}

// The editor's answer to something asked above, said back to it as a
// message so the test can see what it was. Quotes are turned to
// apostrophes to sit inside a string.
static void on_answer(const Message *m) {
    char said[512], reply[4096];
    size_t i, n = strlen(m->body) < sizeof said - 1 ? strlen(m->body) : sizeof said - 1;
    if (!is(m->manner, "ask") && !is(m->manner, "settings") && !is(m->manner, "rename")) return;
    for (i = 0; i < n; i++) said[i] = m->body[i] == '"' ? '\'' : m->body[i];
    said[n] = 0;
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
             "\"params\":{\"type\":3,\"message\":\"%s\"}}",
             said);
    send(reply);
}

// --- Documents ------------------------------------------------------------------------

// The name of a document as the server writes it in a report: as it was
// given, unless it is a "respell" server, which writes a drive in lower case
// with its colon escaped, and escapes the first letter of the file's name;
// or an "alias" server, which writes the name with ".alias" after it, a name
// that a test has made a second name for the same file.
static void spell_uri(const Message *m, char *out, size_t cap) {
    const char *name = strrchr(m->uri, '/');
    size_t n = 0;
    const char *at;
    if (is(m->manner, "alias")) {
        snprintf(out, cap, "%s.alias", m->uri);
        return;
    }
    if (!is(m->manner, "respell") || !name) {
        snprintf(out, cap, "%s", m->uri);
        return;
    }
    for (at = m->uri; *at && n + 4 < cap; at++) {
        if (at == name + 1) {
            n += (size_t)snprintf(out + n, cap - n, "%%%02X", (unsigned char)*at);
        } else if (at == m->uri + 8 && at[1] == ':') {
            n += (size_t)snprintf(out + n, cap - n, "%c%%3A", *at | 0x20);
            at++;
        } else {
            out[n++] = *at;
        }
    }
    out[n] = 0;
}

// The first document opened, which the symbols of the whole project are in.
static char opened[1024];
// The last version of each document it was told of, by name.
static struct {
    char uri[1024];
    long version;
} known[8];

static long *version_of(const char *uri) {
    size_t i;
    for (i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (known[i].uri[0] == 0) snprintf(known[i].uri, sizeof known[i].uri, "%s", uri);
        if (is(known[i].uri, uri)) return &known[i].version;
    }
    return &known[0].version; // more documents than a test opens
}

// The name of the file called `name` in the directory of the document `uri`.
static void sibling(const char *uri, const char *name, char *out, size_t cap) {
    const char *slash = strrchr(uri, '/');
    snprintf(out, cap, "%.*s/%s", slash ? (int)(slash - uri) : 0, uri, name);
}

// A report on a file beside the document `m` names, which the editor has not
// opened: an error on its second line.
static void report_far(const Message *m) {
    char reply[4096], uri[1100];
    sibling(m->uri, "celix_lsp_far.stand", uri, sizeof uri);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"diagnostics\":["
             "{\"range\":{\"start\":{\"line\":1,\"character\":4},"
             "\"end\":{\"line\":1,\"character\":5}},\"severity\":1,"
             "\"message\":\"far\\naway\",\"code\":\"F1\"}]}}",
             uri);
    send(reply);
}

static void on_did_open(const Message *m) {
    char language[64], reply[8192], uri[1100];
    *version_of(m->uri) = number_after(m->body, "\"version\":");
    string_after(m->body, "\"languageId\":\"", language, sizeof language);
    spell_uri(m, uri, sizeof uri);
    if (pulls(m->manner)) return;
    if (is(m->manner, "workspace") && !opened[0]) report_far(m);
    if (!opened[0]) snprintf(opened, sizeof opened, "%s", m->uri);
    if (is(m->manner, "related")) {
        // Three things wrong, with two related places, with one, and with a
        // list that is none (an entry with no place).
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                 "\"params\":{\"uri\":\"%s\",\"diagnostics\":["
                 "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                 "\"end\":{\"line\":0,\"character\":1}},\"severity\":1,\"message\":\"first\","
                 "\"relatedInformation\":["
                 "{\"location\":{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":1,\"character\":2},"
                 "\"end\":{\"line\":1,\"character\":3}}},\"message\":\"declared here\"},"
                 "{\"location\":{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":2,\"character\":0},"
                 "\"end\":{\"line\":2,\"character\":1}}},\"message\":\"and here\"}]},"
                 "{\"range\":{\"start\":{\"line\":1,\"character\":0},"
                 "\"end\":{\"line\":1,\"character\":1}},\"severity\":2,\"message\":\"second\","
                 "\"relatedInformation\":["
                 "{\"location\":{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":2,\"character\":1},"
                 "\"end\":{\"line\":2,\"character\":2}}},\"message\":\"only here\"}]},"
                 "{\"range\":{\"start\":{\"line\":2,\"character\":0},"
                 "\"end\":{\"line\":2,\"character\":1}},\"severity\":4,\"message\":\"third\","
                 "\"relatedInformation\":[{\"message\":\"no place\"}]}]}}",
                 uri, uri, uri, uri);
        send(reply);
        return;
    }
    // Two things wrong, one with every field and one with few; and one
    // with no range, which is not a diagnostic at all.
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"version\":%ld,\"diagnostics\":["
             "{\"range\":{\"start\":{\"line\":1,\"character\":2},"
             "\"end\":{\"line\":1,\"character\":5}},\"severity\":2,"
             "\"source\":\"stand-in\",\"message\":\"opened as %s\",\"code\":\"W1\","
             "\"tags\":[1,2],\"data\":{\"fix\":[1,\"x\"]}},"
             "{\"message\":\"nowhere\"},"
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"message\":\"caf\\u00e9 \\\"q\\\"\","
             "\"code\":7}]}}",
             uri, number_after(m->body, "\"version\":"), language);
    send(reply);
}

// A "stale" server's reports on a change: one for the version it was just
// told of, one for the version before, and a message for the editor to see
// that both have been read.
static void report_stale(const Message *m) {
    char reply[4096];
    long version = number_after(m->body, "\"version\":");
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"version\":%ld,\"diagnostics\":["
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"message\":\"fresh\"}]}}",
             m->uri, version);
    send(reply);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
             "\"params\":{\"uri\":\"%s\",\"version\":%ld,\"diagnostics\":["
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"message\":\"stale\"}]}}",
             m->uri, version - 1);
    send(reply);
    send("{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
         "\"params\":{\"type\":3,\"message\":\"reported\"}}");
}

// Says what it was told: the version, whether it was a change or the
// whole text, and the text of the (first) change.
static void on_did_change(const Message *m) {
    char changed[256], reply[4096];
    *version_of(m->uri) = number_after(m->body, "\"version\":");
    if (pulls(m->manner)) return;
    if (is(m->manner, "stale")) {
        report_stale(m);
        return;
    }
    if (!strstr(m->body, "\"text\":\"")) {
        snprintf(changed, sizeof changed, "missing-text");
    } else {
        string_after(m->body, "\"text\":\"", changed, sizeof changed);
    }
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

// Says it was told, and the text if it was given (to its first quote).
static void on_did_save(const Message *m) {
    char text[256], reply[4096];
    if (is(m->manner, "fragile")) exit(4);
    if (pulls(m->manner)) {
        // What it said may no longer hold: every document is to be asked again.
        send("{\"jsonrpc\":\"2.0\",\"id\":960,\"method\":\"workspace/diagnostic/refresh\"}");
        return;
    }
    if (is(m->manner, "rename")) {
        // Edits of its own: a line put before the first, and a file deleted.
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":950,\"method\":\"workspace/applyEdit\","
                 "\"params\":{\"edit\":{\"changes\":{\"%s\":[{\"range\":{\"start\":{\"line\":0,"
                 "\"character\":0},\"end\":{\"line\":0,\"character\":0}},"
                 "\"newText\":\"// saved\\n\"}]}}}}",
                 m->uri);
        send(reply);
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":951,\"method\":\"workspace/applyEdit\","
                 "\"params\":{\"edit\":{\"documentChanges\":[{\"kind\":\"delete\","
                 "\"uri\":\"%s\"}]}}}",
                 m->uri);
        send(reply);
        return;
    }
    if (is(m->manner, "progress")) {
        send("{\"jsonrpc\":\"2.0\",\"method\":\"$/progress\",\"params\":{\"token\":\"t1\","
             "\"value\":{\"kind\":\"end\"}}}");
        return;
    }
    string_after(m->body, "\"text\":\"", text, sizeof text);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
             "\"params\":{\"type\":1,\"message\":\"saved badly%s%s%s\"}}",
             strstr(m->body, "\"text\":") ? " [" : "", text,
             strstr(m->body, "\"text\":") ? "]" : "");
    send(reply);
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

// Formatting, out of order: "int" becomes "long" on the first two lines,
// "seven" is shouted from past the end of its line, and a comment with the
// options asked for goes before the fourth line.
static void on_formatting(const Message *m) {
    char reply[4096];
    if (is(m->manner, "formatfail") || is(m->manner, "formatmute")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32603,"
                 "\"message\":\"syntax error\"}}",
                 m->id);
        answer(m, reply);
        return;
    }
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
             "{\"range\":{\"start\":{\"line\":1,\"character\":0},"
             "\"end\":{\"line\":1,\"character\":3}},\"newText\":\"long\"},"
             "{\"range\":{\"start\":{\"line\":6,\"character\":2},"
             "\"end\":{\"line\":6,\"character\":99}},\"newText\":\"SEVEN\"},"
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":3}},\"newText\":\"long\"},"
             "{\"range\":{\"start\":{\"line\":3,\"character\":0},"
             "\"end\":{\"line\":3,\"character\":0}},\"newText\":\"// %ld %s\\n\"}]}",
             m->id, number_after(m->body, "\"tabSize\":"),
             strstr(m->body, "\"insertSpaces\":true") ? "spaces" : "tabs");
    answer(m, reply);
}

// Formatting a stretch: the stretch asked about becomes where it is,
// "[line:character-line:character]". Asked from the seventh line, the edit
// reaches from the sixth line into the eighth, past the stretch.
static void on_range_formatting(const Message *m) {
    const char *range = strstr(m->body, "\"range\":");
    const char *end = range ? strstr(range, "\"end\":") : NULL;
    long line, character, end_line, end_character;
    char reply[4096];
    static int muted;
    if (is(m->manner, "formatmute") && muted++ > 0) return;
    if (!end || is(m->manner, "formatfail") || is(m->manner, "formatmute")) {
        on_formatting(m); // its refusal
        return;
    }
    line = number_after(range, "\"line\":");
    character = number_after(range, "\"character\":");
    end_line = number_after(end, "\"line\":");
    end_character = number_after(end, "\"character\":");
    if (line == 6) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"range\":{\"start\":{\"line\":5,"
                 "\"character\":0},\"end\":{\"line\":7,\"character\":1}},\"newText\":\"x\"}]}",
                 m->id);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"range\":{\"start\":{\"line\":%ld,"
                 "\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}},"
                 "\"newText\":\"[%ld:%ld-%ld:%ld]\"}]}",
                 m->id, line, character, end_line, end_character, line, character, end_line,
                 end_character);
    }
    answer(m, reply);
}

// Where the thing asked about is named: nowhere when asked from the first
// line; otherwise the fifth character of each of the first three lines, said
// with each kind there is, and once with no range, which is no place.
static void on_document_highlight(const Message *m) {
    char reply[4096];
    if (number_after(m->body, "\"line\":") == 0) {
        snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[]}", m->id);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"range\":{\"start\":{\"line\":0,\"character\":4},"
                 "\"end\":{\"line\":0,\"character\":5}}},"
                 "{\"range\":{\"start\":{\"line\":1,\"character\":4},"
                 "\"end\":{\"line\":1,\"character\":5}},\"kind\":3},"
                 "{\"kind\":1},"
                 "{\"range\":{\"start\":{\"line\":2,\"character\":4},"
                 "\"end\":{\"line\":2,\"character\":5}},\"kind\":2}]}",
                 m->id);
    }
    answer(m, reply);
}

// The inlay hints of the probe text, out of order: a parameter's name in two
// parts before the first line's "a", a type after the second line's "b", one
// past the end of the third line, the number of this question at the start
// of the fourth, one with no position, and one on a line past the end. A
// "hints" server adds 3000 more at the start of the sixth line.
#define FLOOD_HINTS 3000

static void on_inlay_hint(const Message *m) {
    static int asked;
    static const char FLOOD[] = ",{\"position\":{\"line\":5,\"character\":0},\"label\":\"x\"}";
    size_t cap = 2048 + (is(m->manner, "hints") ? FLOOD_HINTS * sizeof FLOOD : 0), len;
    char *reply = malloc(cap);
    int i;
    if (!reply) exit(5);
    asked++;
    len = (size_t)snprintf(
        reply, cap,
        "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
        "{\"position\":{\"line\":1,\"character\":5},\"label\":\": int\",\"kind\":1},"
        "{\"position\":{\"line\":0,\"character\":4},\"label\":[{\"value\":\"na\"},"
        "{\"value\":\"me:\",\"tooltip\":\"the name\"}],\"kind\":2,\"paddingRight\":true},"
        "{\"position\":{\"line\":2,\"character\":40},\"label\":\"= 3\",\"paddingLeft\":true},"
        "{\"position\":{\"line\":3,\"character\":0},\"label\":\"#%d\",\"paddingRight\":true},"
        "{\"label\":\"nowhere\"},"
        "{\"position\":{\"line\":99,\"character\":0},\"label\":\"end\"}",
        m->id, asked);
    for (i = 0; is(m->manner, "hints") && i < FLOOD_HINTS; i++) {
        memcpy(reply + len, FLOOD, sizeof FLOOD - 1);
        len += sizeof FLOOD - 1;
    }
    memcpy(reply + len, "]}", 3);
    answer(m, reply);
    free(reply);
}

// What the thing asked about is, by the line asked from. Ordinarily
// MarkupContent: nothing on the first line, plain text on the second, and
// Markdown with a code block and a paragraph too long for one row on the
// third and after. A "marked" server answers in the older forms instead: a
// string, a MarkedString with a language, and a list of both.
static void on_hover(const Message *m) {
    static const char *const ANSWERS[2][3] = {
        {"null", "{\"contents\":{\"kind\":\"plaintext\",\"value\":\"plain words\"}}",
         "{\"contents\":{\"kind\":\"markdown\",\"value\":\"```c\\nint c;\\n```\\n\\nThe "
         "**third** line, which is said of at such length that no popup of eighty columns "
         "or fewer holds it in one row.\\n\"}}"},
        {"{\"contents\":\"a `string`\"}",
         "{\"contents\":{\"language\":\"c\",\"value\":\"int b;\"}}",
         "{\"contents\":[\"first\",{\"language\":\"c\",\"value\":\"int c;\"}]}"},
    };
    long line = number_after(m->body, "\"line\":");
    char reply[4096];
    snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":%s}", m->id,
             ANSWERS[is(m->manner, "marked")][line < 0 ? 0 : line > 2 ? 2 : line]);
    answer(m, reply);
}

// The symbols of the document. Ordinarily nested, as DocumentSymbols: a
// class on the second line holding a method on the fourth, and a function on
// the seventh. A "flat" server gives the same as SymbolInformation.
static void on_document_symbol(const Message *m) {
    char reply[4096];
    if (is(m->manner, "silent")) return;
    if (is(m->manner, "flat")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"name\":\"Outer\",\"kind\":5,\"location\":{\"uri\":\"%s\","
                 "\"range\":{\"start\":{\"line\":1,\"character\":4},"
                 "\"end\":{\"line\":1,\"character\":9}}}},"
                 "{\"name\":\"inner\",\"kind\":6,\"containerName\":\"Outer\","
                 "\"location\":{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":3,"
                 "\"character\":0},\"end\":{\"line\":3,\"character\":1}}}},"
                 "{\"name\":\"top\",\"kind\":12,\"location\":{\"uri\":\"%s\","
                 "\"range\":{\"start\":{\"line\":6,\"character\":2},"
                 "\"end\":{\"line\":6,\"character\":5}}}}]}",
                 m->id, m->uri, m->uri, m->uri);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"name\":\"Outer\",\"kind\":5,"
                 "\"range\":{\"start\":{\"line\":1,\"character\":0},"
                 "\"end\":{\"line\":5,\"character\":0}},"
                 "\"selectionRange\":{\"start\":{\"line\":1,\"character\":4},"
                 "\"end\":{\"line\":1,\"character\":9}},\"children\":["
                 "{\"name\":\"inner\",\"kind\":6,"
                 "\"range\":{\"start\":{\"line\":3,\"character\":0},"
                 "\"end\":{\"line\":4,\"character\":0}},"
                 "\"selectionRange\":{\"start\":{\"line\":3,\"character\":0},"
                 "\"end\":{\"line\":3,\"character\":1}}}]},"
                 "{\"name\":\"top\",\"kind\":12,"
                 "\"range\":{\"start\":{\"line\":6,\"character\":0},"
                 "\"end\":{\"line\":7,\"character\":0}},"
                 "\"selectionRange\":{\"start\":{\"line\":6,\"character\":2},"
                 "\"end\":{\"line\":6,\"character\":5}}}]}",
                 m->id);
    }
    answer(m, reply);
}

// The symbols of the project whose names hold the query: one, named for the
// query, in the first document opened, on the seventh line. An empty query
// is every symbol there is, the second of them with no range, as a
// WorkspaceSymbol may be.
static void on_workspace_symbol(const Message *m) {
    char query[128], reply[4096];
    if (is(m->manner, "silent")) return;
    string_after(m->body, "\"query\":\"", query, sizeof query);
    if (query[0] == 0) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"name\":\"alpha\",\"kind\":12,\"location\":{\"uri\":\"%s\","
                 "\"range\":{\"start\":{\"line\":1,\"character\":0},"
                 "\"end\":{\"line\":1,\"character\":3}}}},"
                 "{\"name\":\"omega\",\"kind\":23,\"containerName\":\"lib\","
                 "\"location\":{\"uri\":\"%s\"}}]}",
                 m->id, opened, opened);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"name\":\"hit_%s\",\"kind\":13,"
                 "\"location\":{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":6,\"character\":2},"
                 "\"end\":{\"line\":6,\"character\":5}}}}]}",
                 m->id, query, opened);
    }
    answer(m, reply);
}

// The call asked about, by the line asked from: on the fifth, a signature
// whose parameters are said as offsets into its label, the second of them
// active when asked from the fourth unit along; on the sixth, parameters
// said as text, in the second of two signatures; nothing on the seventh;
// an error on the eighth; and on the others nothing is answered, for the
// editor to give up on.
static void on_signature_help(const Message *m) {
    long line = number_after(m->body, "\"line\":");
    long character = number_after(m->body, "\"character\":");
    char reply[4096];
    if (line == 4) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"signatures\":["
                 "{\"label\":\"f(int a, int b)\",\"parameters\":[{\"label\":[2,7]},"
                 "{\"label\":[9,14]}]}],\"activeSignature\":0,\"activeParameter\":%d}}",
                 m->id, character >= 4 ? 1 : 0);
    } else if (line == 5) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"signatures\":["
                 "{\"label\":\"g()\"},{\"label\":\"g(char c, long d)\","
                 "\"parameters\":[{\"label\":\"char c\"},{\"label\":\"long d\"}],"
                 "\"activeParameter\":1}],\"activeSignature\":1}}",
                 m->id);
    } else if (line == 6) {
        snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":null}", m->id);
    } else if (line == 7) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32603,"
                 "\"message\":\"not a call\"}}",
                 m->id);
    } else {
        return;
    }
    answer(m, reply);
}

// Completions, by where they are asked from; the word typed is taken to start
// its line. Asked by typing ".": a member, numbered by how many times
// completions have been asked for, in a list that is incomplete. On the tenth
// line: never answered. Otherwise one of each kind there is: plain; with
// insertText, sorted first by its sortText; with a TextEdit, and an import put
// on the first line; with an InsertReplaceEdit whose replacing would take
// three more characters than inserting; a snippet; and one that says what it
// is without being asked.
static void on_completion(const Message *m) {
    static int asked;
    long line = number_after(m->body, "\"line\":");
    long character = number_after(m->body, "\"character\":");
    char reply[4096];
    asked++;
    if (line == 9) return;
    if (strstr(m->body, "\"triggerKind\":2")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"isIncomplete\":true,\"items\":["
                 "{\"label\":\"member%d\",\"detail\":\"int member\"}]}}",
                 m->id, asked);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"isIncomplete\":false,\"items\":["
                 "{\"label\":\"alpha\",\"sortText\":\"2\"},"
                 "{\"label\":\"alphabet\",\"insertText\":\"alphabet_soup\",\"sortText\":\"1\"},"
                 "{\"label\":\"gamma\",\"sortText\":\"3\",\"textEdit\":{\"range\":{"
                 "\"start\":{\"line\":%ld,\"character\":0},"
                 "\"end\":{\"line\":%ld,\"character\":%ld}},\"newText\":\"gamma_ray\"},"
                 "\"additionalTextEdits\":[{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                 "\"end\":{\"line\":0,\"character\":0}},\"newText\":\"#include <gamma>\\n\"}]},"
                 "{\"label\":\"delta\",\"sortText\":\"4\",\"textEdit\":{"
                 "\"insert\":{\"start\":{\"line\":%ld,\"character\":0},"
                 "\"end\":{\"line\":%ld,\"character\":%ld}},"
                 "\"replace\":{\"start\":{\"line\":%ld,\"character\":0},"
                 "\"end\":{\"line\":%ld,\"character\":%ld}},\"newText\":\"delta\"}},"
                 "{\"label\":\"snip\",\"sortText\":\"5\",\"insertTextFormat\":2,"
                 "\"insertText\":\"snip(${1:first},\\n$2)$0\"},"
                 "{\"label\":\"docs\",\"sortText\":\"6\",\"detail\":\"int docs\","
                 "\"documentation\":{\"kind\":\"markdown\",\"value\":\"```c\\nint docs;\\n```\"}}"
                 "]}}",
                 m->id, line, line, character, line, line, character, line, line, character + 3);
    }
    answer(m, reply);
}

// Whether there is something to rename, by the line asked from: on the
// first line it is left to the editor, on the fifth there is nothing, on the
// seventh a bare range (characters 2 to 7) is the answer, and elsewhere the
// name offered is "old".
static void on_prepare_rename(const Message *m) {
    long line = number_after(m->body, "\"line\":");
    char reply[4096];
    snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":%s}", m->id,
             line == 0   ? "{\"defaultBehavior\":true}"
             : line == 4 ? "null"
             : line == 6 ? "{\"start\":{\"line\":6,\"character\":2},"
                           "\"end\":{\"line\":6,\"character\":7}}"
                         : "{\"range\":{\"start\":{\"line\":0,\"character\":4},"
                           "\"end\":{\"line\":0,\"character\":5}},\"placeholder\":\"old\"}");
    send(reply);
}

// A rename, by the line asked from. From the first, the name on the first
// two lines of the document asked about (at the version it was last told
// of), and in "celix_lsp_other.stand" beside it, which says no version.
// From the second, the same said the older way, but with edits to the other
// file that overlap. From the third, a file is created first. From the
// fourth, the document's edits are for the version before the last. The new
// name "hang" is never answered.
static void on_rename(const Message *m) {
    long line = number_after(m->body, "\"line\":");
    long version = *version_of(m->uri);
    char name[128], other[1024], reply[4096];
    const char *dir = strrchr(m->uri, '/');
    string_after(m->body, "\"newName\":\"", name, sizeof name);
    if (strcmp(name, "hang") == 0) return;
    snprintf(other, sizeof other, "%.*scelix_lsp_other.stand",
             dir ? (int)(dir + 1 - m->uri) : 0, m->uri);
    if (line == 0) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"documentChanges\":["
                 "{\"textDocument\":{\"uri\":\"%s\",\"version\":%ld},\"edits\":["
                 "{\"range\":{\"start\":{\"line\":1,\"character\":4},\"end\":{\"line\":1,"
                 "\"character\":5}},\"newText\":\"%s\"},"
                 "{\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,"
                 "\"character\":5}},\"newText\":\"%s\"}]},"
                 "{\"textDocument\":{\"uri\":\"%s\",\"version\":null},\"edits\":["
                 "{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,"
                 "\"character\":1}},\"newText\":\"%s\"},"
                 "{\"range\":{\"start\":{\"line\":1,\"character\":4},\"end\":{\"line\":1,"
                 "\"character\":5}},\"newText\":\"%s\"}]}]}}",
                 m->id, m->uri, version, name, name, other, name, name);
    } else if (line == 1) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"changes\":{"
                 "\"%s\":[{\"range\":{\"start\":{\"line\":1,\"character\":4},\"end\":{\"line\":1,"
                 "\"character\":5}},\"newText\":\"%s\"}],"
                 "\"%s\":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,"
                 "\"character\":3}},\"newText\":\"%s\"},"
                 "{\"range\":{\"start\":{\"line\":0,\"character\":2},\"end\":{\"line\":0,"
                 "\"character\":4}},\"newText\":\"%s\"}]}}}",
                 m->id, m->uri, name, other, name, name);
    } else if (line == 2) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"documentChanges\":["
                 "{\"kind\":\"create\",\"uri\":\"%s\"},"
                 "{\"textDocument\":{\"uri\":\"%s\",\"version\":%ld},\"edits\":[]}]}}",
                 m->id, other, m->uri, version);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"documentChanges\":["
                 "{\"textDocument\":{\"uri\":\"%s\",\"version\":%ld},\"edits\":["
                 "{\"range\":{\"start\":{\"line\":3,\"character\":0},\"end\":{\"line\":3,"
                 "\"character\":1}},\"newText\":\"%s\"}]}]}}",
                 m->id, m->uri, version - 1, name);
    }
    send(reply);
}

// More of an item: what it is, named after its label.
static void on_resolve(const Message *m) {
    char label[64], reply[4096];
    string_after(m->body, "\"label\":\"", label, sizeof label);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"label\":\"%s\","
             "\"documentation\":\"resolved %s\"}}",
             m->id, label, label);
    answer(m, reply);
}

// Code actions, by the line the range asked about starts on. First each
// diagnostic sent with the question is said back, from its severity on (its
// range left out), quotes as apostrophes and escapes dropped. From the first
// line: an action with edits ("int" becomes "long" on the first line), a bare
// command (see on_execute_command), an action without either that resolving
// gives edits (on_resolve_action), a disabled one and one with no title. From
// the fourth: none. From the fifth: the answer is kept back until the editor
// next says something. From the ninth: never answered.
static void on_code_action(const Message *m) {
    long line = number_after(m->body, "\"line\":");
    const char *at = strstr(m->body, "\"diagnostics\":[");
    char said[1024], reply[4096];
    while (at && (at = strstr(at, "},\"severity\":")) != NULL) {
        size_t n = 0;
        int depth = 1;
        for (at += 2; *at && depth > 0 && n + 1 < sizeof said; at++) {
            if (*at == '{') depth++;
            if (*at == '}') depth--;
            if (depth > 0 && *at != '\\') said[n++] = *at == '"' ? '\'' : *at;
        }
        said[n] = 0;
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
                 "\"params\":{\"type\":3,\"message\":\"diagnostic {%s}\"}}",
                 said);
        send(reply);
    }
    if (line == 8) return;
    if (line == 3) {
        snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[]}", m->id);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"title\":\"Make it long\",\"kind\":\"quickfix\",\"edit\":{\"changes\":{"
                 "\"%s\":[{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                 "\"end\":{\"line\":0,\"character\":3}},\"newText\":\"long\"}]}}},"
                 "{\"title\":\"Run a command\",\"command\":\"celix.run\","
                 "\"arguments\":[{\"uri\":\"%s\"},1]},"
                 "{\"title\":\"Resolve me\",\"kind\":\"refactor\",\"data\":{\"uri\":\"%s\"}},"
                 "{\"title\":\"Not now\",\"disabled\":{\"reason\":\"not now\"}},"
                 "{\"kind\":\"quickfix\"}]}",
                 m->id, m->uri, m->uri, m->uri);
    }
    if (line == 4) {
        snprintf(held, sizeof held, "%s", reply);
    } else {
        send(reply);
    }
}

// The action to resolve, with its edits: "int" becomes "long" on the second
// line of the document its data names.
static void on_resolve_action(const Message *m) {
    char reply[4096];
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"title\":\"Resolve me\","
             "\"edit\":{\"changes\":{\"%s\":[{\"range\":{\"start\":{\"line\":1,\"character\":0},"
             "\"end\":{\"line\":1,\"character\":3}},\"newText\":\"long\"}]}}}}",
             m->id, m->uri);
    send(reply);
}

// The command: it asks the editor to put a line before the first of the
// document its arguments name, then answers.
static void on_execute_command(const Message *m) {
    char reply[4096];
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":960,\"method\":\"workspace/applyEdit\","
             "\"params\":{\"edit\":{\"changes\":{\"%s\":[{\"range\":{\"start\":{\"line\":0,"
             "\"character\":0},\"end\":{\"line\":0,\"character\":0}},"
             "\"newText\":\"// ran\\n\"}]}}}}",
             m->uri);
    send(reply);
    snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":null}", m->id);
    send(reply);
}

// What is wrong across the project: the first time an error; after that, a
// report on a file beside the first document opened, one on that document,
// and one that says nothing has changed.
static void on_workspace_diagnostic(const Message *m) {
    static int asked;
    char reply[4096], pulled[1100];
    if (asked++ == 0) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32603,"
                 "\"message\":\"not yet\"}}",
                 m->id);
        send(reply);
        return;
    }
    sibling(opened, "celix_lsp_pulled.stand", pulled, sizeof pulled);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"items\":["
             "{\"kind\":\"full\",\"uri\":\"%s\",\"version\":null,\"items\":["
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"severity\":2,\"message\":\"pulled\"}]},"
             "{\"kind\":\"full\",\"uri\":\"%s\",\"version\":1,\"items\":["
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"message\":\"open already\"}]},"
             "{\"kind\":\"unchanged\",\"uri\":\"%s\",\"resultId\":\"r1\"}]}}",
             m->id, pulled, opened, pulled);
    send(reply);
}

// What is wrong with one document, by the version it was last told of: an
// error for "pullerror"; a request to be asked again, the first time, for
// "pullretry"; for "workspace" (which also pushes) that nothing has changed;
// otherwise one thing wrong, "pulled v<version>", with a result id, and a
// report on a file beside the document that is not open. Asked again with
// that id, it says nothing has changed, and says so.
static void on_diagnostic(const Message *m) {
    static int asked;
    char reply[4096], previous[64], id[32], beside[1100];
    long version = *version_of(m->uri);
    string_after(m->body, "\"previousResultId\":\"", previous, sizeof previous);
    snprintf(id, sizeof id, "r%ld", version);
    if (is(m->manner, "pullerror") || (is(m->manner, "pullretry") && asked++ == 0)) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":%s,"
                 "\"message\":\"not now\",\"data\":{\"retriggerRequest\":true}}}",
                 m->id, is(m->manner, "pullerror") ? "-32603" : "-32802");
        send(reply);
        return;
    }
    if (is(m->manner, "workspace") || is(previous, id)) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"kind\":\"unchanged\","
                 "\"resultId\":\"%s\"}}",
                 m->id, is(m->manner, "workspace") ? "w" : id);
        answer(m, reply);
        if (!is(m->manner, "workspace")) {
            send("{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
                 "\"params\":{\"type\":3,\"message\":\"unchanged\"}}");
        }
        return;
    }
    sibling(m->uri, "celix_lsp_far.stand", beside, sizeof beside);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"kind\":\"full\",\"resultId\":\"%s\","
             "\"items\":[{\"range\":{\"start\":{\"line\":1,\"character\":0},"
             "\"end\":{\"line\":1,\"character\":3}},\"severity\":2,\"message\":\"pulled v%ld\"}],"
             "\"relatedDocuments\":{\"%s\":{\"kind\":\"full\",\"items\":["
             "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
             "\"end\":{\"line\":0,\"character\":1}},\"message\":\"related\"}]},"
             "\"%s.same\":{\"kind\":\"unchanged\",\"resultId\":\"x\"}}}}",
             m->id, id, version, beside, beside);
    answer(m, reply);
}

static void on_shutdown(const Message *m) {
    char reply[256];
    if (is(m->manner, "silent")) return;
    snprintf(reply, sizeof reply, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":null}", m->id);
    send(reply);
}

// A question called off: answered as the protocol asks, with an error,
// which the editor no longer waits for; and said, for the test to see.
static void on_cancel(const Message *m) {
    char reply[256];
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32800,"
             "\"message\":\"cancelled\"}}",
             m->id);
    send(reply);
    snprintf(reply, sizeof reply,
             "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\","
             "\"params\":{\"type\":3,\"message\":\"cancelled %ld\"}}",
             m->id);
    send(reply);
}

// The semantic tokens of a "tokens" server, whatever the text: "int" on the
// first line a keyword, and the third character of the seventh on, five long,
// a function of the default library. Asked for changes to its last answer, it
// changes the second token's type to "type". Each answer is named after the
// version of the text it was asked about. A "tokensbad" server answers with
// changes when asked for all of them. A "tokensmany" server answers each time
// with all of them, and MANY_TOKENS tokens of no length after.
static void on_semantic_tokens(const Message *m) {
    enum { MANY_TOKENS = 5000 };
    char reply[1024];
    long version = *version_of(m->uri);
    if (is(m->manner, "tokensmany")) {
        static const char TOKEN[] = ",0,0,0,0,0";
        size_t cap = 256 + MANY_TOKENS * sizeof TOKEN, len;
        char *many = malloc(cap);
        int i;
        if (!many) exit(5);
        len = (size_t)snprintf(many, cap,
                               "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"resultId\":\"r%ld\","
                               "\"data\":[0,0,3,3,0,6,2,5,1,2",
                               m->id, version);
        for (i = 0; i < MANY_TOKENS; i++) {
            memcpy(many + len, TOKEN, sizeof TOKEN - 1);
            len += sizeof TOKEN - 1;
        }
        memcpy(many + len, "]}}", 4);
        send(many);
        free(many);
        return;
    }
    if (is(m->manner, "tokensbad") || strstr(m->method, "/delta")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"resultId\":\"r%ld\","
                 "\"edits\":[{\"start\":8,\"deleteCount\":1,\"data\":[2]}]}}",
                 m->id, version);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"resultId\":\"r%ld\","
                 "\"data\":[0,0,3,3,0,6,2,5,1,2]}}",
                 m->id, version);
    }
    answer(m, reply);
}

// The code lenses of a "lens" server, whatever the text: on the first line,
// "Run", whose command (see on_execute_command) names the document; on the
// third, one without a command, which resolving gives "2 references" and the
// same command; and one at a place that cannot be, which the editor skips.
static void on_code_lens(const Message *m) {
    char reply[4096];
    if (is(m->method, "codeLens/resolve")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":{\"range\":{\"start\":{\"line\":2,"
                 "\"character\":0},\"end\":{\"line\":2,\"character\":3}},\"command\":{\"title\":"
                 "\"2 references\",\"command\":\"celix.run\",\"arguments\":[{\"uri\":\"%s\"}]}}}",
                 m->id, m->uri);
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":["
                 "{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,"
                 "\"character\":3}},\"command\":{\"title\":\"Run\",\"command\":\"celix.run\","
                 "\"arguments\":[{\"uri\":\"%s\"}]}},"
                 "{\"range\":{\"start\":{\"line\":2,\"character\":0},\"end\":{\"line\":2,"
                 "\"character\":3}},\"data\":{\"uri\":\"%s\"}},"
                 "{\"range\":{\"start\":{\"line\":-1,\"character\":0},\"end\":{\"line\":0,"
                 "\"character\":0}}}]}",
                 m->id, m->uri, m->uri);
    }
    send(reply);
}

// A "calls" server's call hierarchy: at any place, "main" in this document;
// it is called twice from "caller", on the fourth and fifth lines, and calls
// "callee", on the sixth. Asked about calls of an item that does not carry
// the data it gave it, it answers with an error.
static void on_call_hierarchy(const Message *m) {
    char reply[2048];
    const char *range = "\"range\":{\"start\":{\"line\":0,\"character\":0},"
                        "\"end\":{\"line\":0,\"character\":3}}";
    if (is(m->method, "textDocument/prepareCallHierarchy")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"name\":\"main\",\"kind\":12,"
                 "\"detail\":\"int main(void)\",\"uri\":\"%s\",%s,"
                 "\"selectionRange\":{\"start\":{\"line\":1,\"character\":4},"
                 "\"end\":{\"line\":1,\"character\":5}},\"data\":{\"secret\":7}}]}",
                 m->id, m->uri, range);
    } else if (!strstr(m->body, "\"secret\":7")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"error\":{\"code\":-32602,"
                 "\"message\":\"lost the data\"}}",
                 m->id);
    } else if (is(m->method, "callHierarchy/incomingCalls")) {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"from\":{\"name\":\"caller\","
                 "\"kind\":12,\"detail\":\"void caller(void)\",\"uri\":\"%s\",%s,"
                 "\"selectionRange\":%s},\"fromRanges\":["
                 "{\"start\":{\"line\":3,\"character\":0},\"end\":{\"line\":3,\"character\":1}},"
                 "{\"start\":{\"line\":4,\"character\":0},\"end\":{\"line\":4,\"character\":1}}"
                 "]}]}",
                 m->id, m->uri, range, range + strlen("\"range\":"));
    } else {
        snprintf(reply, sizeof reply,
                 "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":[{\"to\":{\"name\":\"callee\","
                 "\"kind\":6,\"uri\":\"%s\",%s,"
                 "\"selectionRange\":{\"start\":{\"line\":5,\"character\":0},"
                 "\"end\":{\"line\":5,\"character\":1}}},\"fromRanges\":[]}]}",
                 m->id, m->uri, range);
    }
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
    {"textDocument/formatting", on_formatting},
    {"textDocument/rangeFormatting", on_range_formatting},
    {"textDocument/documentHighlight", on_document_highlight},
    {"textDocument/hover", on_hover},
    {"textDocument/inlayHint", on_inlay_hint},
    {"textDocument/semanticTokens/full", on_semantic_tokens},
    {"textDocument/semanticTokens/full/delta", on_semantic_tokens},
    {"textDocument/prepareCallHierarchy", on_call_hierarchy},
    {"callHierarchy/incomingCalls", on_call_hierarchy},
    {"callHierarchy/outgoingCalls", on_call_hierarchy},
    {"textDocument/documentSymbol", on_document_symbol},
    {"workspace/symbol", on_workspace_symbol},
    {"textDocument/prepareRename", on_prepare_rename},
    {"textDocument/rename", on_rename},
    {"textDocument/signatureHelp", on_signature_help},
    {"textDocument/completion", on_completion},
    {"completionItem/resolve", on_resolve},
    {"textDocument/codeAction", on_code_action},
    {"codeAction/resolve", on_resolve_action},
    {"workspace/executeCommand", on_execute_command},
    {"textDocument/codeLens", on_code_lens},
    {"codeLens/resolve", on_code_lens},
    {"workspace/diagnostic", on_workspace_diagnostic},
    {"textDocument/diagnostic", on_diagnostic},
    {"shutdown", on_shutdown},
    {"$/cancelRequest", on_cancel},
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
