// Frame: cutting the stream of bytes a language server sends into
// messages, and putting the header on the ones sent to it.
//
// A message is a few header lines, an empty line, and a body of exactly
// as many bytes as the Content-Length header says:
//
//   Content-Length: 52\r\n
//   \r\n
//   {"jsonrpc":"2.0","method":"initialized","params":{}}
//
// The bytes arrive in pieces cut anywhere. They are fed in as they come,
// and whole messages are taken out as they become whole.
//
// This knows nothing of what is in a body.
#ifndef CELIX_LSP_FRAME_H
#define CELIX_LSP_FRAME_H

#include "base/base.h"
#include "core/strbuf.h"
#include "mem/arena.h"

// A header that has not ended after this many bytes is not a header, and a
// body longer than this is not a message: either makes the stream broken.
#define LSP_FRAME_HEADER_MAX KB(8)
#define LSP_FRAME_BODY_MAX MB(512)

typedef struct LspFrame {
    Arena arena; // the bytes fed in and not yet taken out; nothing else
    isize start; // where the first byte not yet taken out is
    bool broken; // the stream stopped making sense, and is not read further
} LspFrame;

MUST_CHECK Status lsp_frame_init(LspFrame *f);
// Safe on a zeroed LspFrame.
void lsp_frame_destroy(LspFrame *f);

// Adds bytes that have arrived.
MUST_CHECK Status lsp_frame_feed(LspFrame *f, Str bytes);

// The next whole message's body, if one has arrived whole: `*out_found`
// says so. The body is a view that is good until the next call to this or
// to lsp_frame_feed. CX_ERR_INVALID_ARG if what has arrived cannot be the
// start of a message (no Content-Length, or one out of range): the frame
// is then broken, and says the same from then on.
MUST_CHECK Status lsp_frame_next(LspFrame *f, bool *out_found, Str *out_body);

// Appends `body` to `out` as a message: its header, then it.
MUST_CHECK Status lsp_frame_write(StrBuf *out, Str body);

#endif
