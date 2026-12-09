// Base64 (RFC 4648, standard alphabet, with padding).
#ifndef CELIX_CORE_BASE64_H
#define CELIX_CORE_BASE64_H

#include "base/base.h"
#include "core/strbuf.h"

// Appends `in` encoded to `out`: four characters for every three bytes,
// padded with `=`.
MUST_CHECK Status base64_encode(Str in, StrBuf *out);

#endif
