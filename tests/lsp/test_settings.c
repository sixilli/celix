#include "lsp/settings.h"

#include "core/str.h"

#include "test.h"

// The JSON a TOML text makes, or "" if it cannot.
static Status convert(Arena *a, const char *toml, Str *out) {
    toml_result_t parsed = toml_parse(toml, (int)strlen(toml));
    Status st;
    *out = (Str){0};
    if (!parsed.ok) return CX_ERR_INVALID_ARG;
    st = lsp_settings_from_toml(a, parsed.toptab, out);
    toml_free(parsed);
    return st;
}

void test_settings(void) {
    Arena a;
    Str json;
    yyjson_alc alc;
    yyjson_doc *read;
    yyjson_mut_doc *doc;
    yyjson_mut_val *section;
    char settings[] = "{\"a\":{\"b\":{\"c\":1}},\"d\":[true],\"e.f\":2}";
    char *text;
    size_t len;

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(convert(&a, "name = \"x\\ny\"\nratio = 0.5\non = false\nn = -3\n[t]\nl = [[1], {k = 2}]\n",
                  &json) == CX_OK);
    CHECK(str_eq(json, S("{\"name\":\"x\\ny\",\"ratio\":0.5,\"on\":false,\"n\":-3,"
                         "\"t\":{\"l\":[[1],{\"k\":2}]}}")));
    CHECK(convert(&a, "", &json) == CX_OK && str_eq(json, S("{}")));
    CHECK(convert(&a, "when = 2024-01-02\n", &json) == CX_ERR_UNSUPPORTED && json.len == 0);
    CHECK(convert(&a, "x = [1, 2024-01-02T10:00:00]\n", &json) == CX_ERR_UNSUPPORTED);
    CHECK(convert(&a, "x = inf\n", &json) == CX_ERR_UNSUPPORTED);

    // Sections: a key, a path through objects, none there, all of it.
    alc = lsp_json_alc(&a);
    read = yyjson_read_opts(settings, strlen(settings), 0, &alc, NULL);
    doc = yyjson_mut_doc_new(&alc);
    CHECK(read && doc);
    if (!read || !doc) {
        arena_destroy(&a);
        return;
    }
    {
        static const struct {
            const char *section;
            const char *want;
        } CASES[] = {
            {"d", "[true]"},          {"a.b", "{\"c\":1}"}, {"a.b.c", "1"},
            {"a.x", "null"},          {"a.b.c.d", "null"},  {"x", "null"},
            {"d.0", "null"},          {"e.f", "null"},
            {"", "{\"a\":{\"b\":{\"c\":1}},\"d\":[true],\"e.f\":2}"},
        };
        size_t i;
        for (i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
            len = 0;
            CHECK(lsp_settings_section(doc, yyjson_doc_get_root(read), str_from_cstr(CASES[i].section),
                                       &section) == CX_OK);
            yyjson_mut_doc_set_root(doc, section);
            text = yyjson_mut_write_opts(doc, 0, &alc, &len, NULL);
            CHECK(text && strcmp(text, CASES[i].want) == 0);
        }
    }
    // No settings at all: null for anything.
    CHECK(lsp_settings_section(doc, NULL, S("a"), &section) == CX_OK && yyjson_mut_is_null(section));
    arena_destroy(&a);
}
