#include "lsp/frame.h"

#include "core/str.h"

#include "test.h"

// The next message, as a string compared with `want`; with want NULL,
// that there is none yet.
static bool next_is(LspFrame *f, const char *want) {
    bool found = false;
    Str body;
    if (lsp_frame_next(f, &found, &body) != CX_OK) return false;
    if (!want) return !found;
    return found && str_eq(body, str_from_cstr(want));
}

static bool feed(LspFrame *f, const char *text) {
    return lsp_frame_feed(f, str_from_cstr(text)) == CX_OK;
}

void test_frame(void) {
    static const char STREAM[] =
        "Content-Length: 2\r\n\r\n{}"
        "Content-Length: 12\r\nContent-Type: application/vscode-jsonrpc\r\n\r\n"
        "{\"a\":\"\xC3\xA9\"}\r\n"
        "content-length:0\r\n\r\n"
        "CONTENT-LENGTH:   5  \r\n\r\nhello";
    LspFrame f;
    Arena a;
    StrBuf out;
    bool found = true;
    Str body;
    usize i;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    CHECK(lsp_frame_init(&f) == CX_OK);
    CHECK(next_is(&f, NULL)); // nothing has come

    // Several messages in one piece: each in turn, then no more. Other
    // headers are passed over; the header's name may be in any case; the
    // length is in bytes, not characters; a body may be empty.
    CHECK(feed(&f, STREAM));
    CHECK(next_is(&f, "{}"));
    CHECK(next_is(&f, "{\"a\":\"\xC3\xA9\"}\r\n"));
    CHECK(next_is(&f, ""));
    CHECK(next_is(&f, "hello"));
    CHECK(next_is(&f, NULL));
    // All taken: the memory is used again from its start.
    CHECK(feed(&f, "Content-Length: 1\r\n\r\nx") && f.start == 0);
    CHECK(next_is(&f, "x") && next_is(&f, NULL));

    // The same stream a byte at a time: a message is there exactly when
    // its last byte is.
    {
        int messages = 0;
        for (i = 0; i < sizeof STREAM - 1; i++) {
            CHECK(lsp_frame_feed(&f, (Str){(const u8 *)STREAM + i, 1}) == CX_OK);
            while (lsp_frame_next(&f, &found, &body) == CX_OK && found) messages++;
        }
        CHECK(messages == 4);
        CHECK(next_is(&f, NULL));
    }
    // A large body, in two pieces cut in the middle of it.
    {
        enum { BIG = 300000 };
        u8 *big = arena_push(&a, BIG, 1);
        CHECK(big != NULL);
        if (big) {
            for (i = 0; i < BIG; i++) big[i] = (u8)('a' + i % 26);
            CHECK(feed(&f, "Content-Length: 300000\r\n\r\n"));
            CHECK(lsp_frame_feed(&f, (Str){big, 1000}) == CX_OK && next_is(&f, NULL));
            CHECK(lsp_frame_feed(&f, (Str){big + 1000, BIG - 1000}) == CX_OK);
            CHECK(lsp_frame_next(&f, &found, &body) == CX_OK && found && body.len == BIG);
            CHECK(found && memcmp(body.ptr, big, BIG) == 0);
        }
    }

    // A stream that never runs dry, each piece ending partway into the
    // next message: what has been taken out is let go all the same, and
    // the memory held stays near what is still to be read.
    {
        static const char PIECE[] = "{}Content-Length: 2\r\n\r\n";
        bool each = feed(&f, "Content-Length: 2\r\n\r\n");
        for (i = 0; i < 200000 && each; i++) each = feed(&f, PIECE) && next_is(&f, "{}");
        CHECK(each && f.arena.used < MB(2));
        CHECK(feed(&f, "{}") && next_is(&f, "{}") && next_is(&f, NULL));
    }

    // Writing: what is written reads back.
    strbuf_init(&out, &a);
    CHECK(lsp_frame_write(&out, S("{\"x\":1}")) == CX_OK);
    CHECK(str_eq(strbuf_str(&out), S("Content-Length: 7\r\n\r\n{\"x\":1}")));
    CHECK(lsp_frame_write(&out, S("")) == CX_OK);
    CHECK(lsp_frame_feed(&f, strbuf_str(&out)) == CX_OK);
    CHECK(next_is(&f, "{\"x\":1}") && next_is(&f, "") && next_is(&f, NULL));
    lsp_frame_destroy(&f);

    // Streams that are not messages: broken, and broken for good.
    {
        static const char *const BAD[] = {
            "Content-Type: x\r\n\r\n{}",           // no length
            "Content-Length: abc\r\n\r\n{}",       // not a number
            "Content-Length: -4\r\n\r\n{}",        // nor this
            "Content-Length: \r\n\r\n{}",          // nor nothing
            "Content-Length: 99999999999\r\n\r\n", // too long to be a message
        };
        for (i = 0; i < ARRAY_COUNT(BAD); i++) {
            CHECK(lsp_frame_init(&f) == CX_OK);
            CHECK(feed(&f, BAD[i]));
            CHECK(lsp_frame_next(&f, &found, &body) == CX_ERR_INVALID_ARG && !found && f.broken);
            CHECK(feed(&f, "Content-Length: 2\r\n\r\n{}")); // taken and ignored
            CHECK(lsp_frame_next(&f, &found, &body) == CX_ERR_INVALID_ARG && !found);
            lsp_frame_destroy(&f);
        }
        // A header that never ends.
        CHECK(lsp_frame_init(&f) == CX_OK);
        for (i = 0; i < 1000; i++) CHECK(feed(&f, "X-Filler: 0123456789\r\n"));
        CHECK(lsp_frame_next(&f, &found, &body) == CX_ERR_INVALID_ARG && f.broken);
        lsp_frame_destroy(&f);
    }
    lsp_frame_destroy(&f); // harmless twice
    arena_destroy(&a);
}
