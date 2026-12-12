#include "core/nvim_parsers.h"

#include "test.h"

void test_nvim_parsers(void) {
    static const char LIST[] =
        "---@type nvim-ts.parsers\r\n"
        "return {\r\n"
        "  c = {\r\n"
        "    install_info = {\r\n"
        "      revision = 'aaaa',\r\n"
        "      url = 'https://example.invalid/c',\r\n"
        "    },\r\n"
        "    tier = 1,\r\n"
        "  },\r\n"
        "  c_sharp = {\r\n"
        "    install_info = {\r\n"
        "      generate = true,\r\n"
        "      location = 'inner/dir',\r\n"
        "      revision = \"bbbb\",\r\n"
        "      url = 'https://example.invalid/sharp',\r\n"
        "    },\r\n"
        "    requires = { 'c' },\r\n"
        "  },\r\n"
        "  bare = {\r\n"
        "    tier = 3,\r\n"
        "  },\r\n"
        "}\r\n";
    Str text = {(const u8 *)LIST, (isize)sizeof LIST - 1};
    NvimParser p;

    CHECK(nvim_parsers_find(text, S("c"), &p));
    CHECK(str_eq(p.url, S("https://example.invalid/c")) && str_eq(p.revision, S("aaaa")));
    CHECK(p.location.len == 0 && !p.generate);

    CHECK(nvim_parsers_find(text, S("c_sharp"), &p));
    CHECK(str_eq(p.url, S("https://example.invalid/sharp")) && str_eq(p.revision, S("bbbb")));
    CHECK(str_eq(p.location, S("inner/dir")) && p.generate);

    // No entry, an entry with no install_info, and a name that is the
    // start of another's, are none of them found.
    CHECK(!nvim_parsers_find(text, S("cpp"), &p) && p.url.len == 0);
    CHECK(!nvim_parsers_find(text, S("bare"), &p));
    CHECK(!nvim_parsers_find(text, S("c_"), &p));
    CHECK(!nvim_parsers_find((Str){0}, S("c"), &p));
}
