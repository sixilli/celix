#include "core/git.h"

#include "core/number.h"
#include "core/str.h"

#define GIT_SHORT_ID 7

// The bytes of `data` from `from` up to the next NUL, which must be there.
static Status field_at(Str data, isize from, Str *out) {
    const u8 *nul = from < data.len ? memchr(data.ptr + from, 0, (usize)(data.len - from)) : NULL;
    if (!nul) {
        *out = (Str){0};
        return CX_ERR_INVALID_ARG;
    }
    *out = (Str){data.ptr + from, nul - (data.ptr + from)};
    return CX_OK;
}

Status git_status_next(Str data, isize *at, GitChange *out) {
    Str path, original;
    u8 x, y;
    isize next;

    *out = (GitChange){0};
    if (*at >= data.len) return CX_OK;
    if (data.len - *at < 4 || data.ptr[*at + 2] != ' ') return CX_ERR_INVALID_ARG;
    x = data.ptr[*at];
    y = data.ptr[*at + 1];
    TRY(field_at(data, *at + 3, &path));
    if (path.len == 0) return CX_ERR_INVALID_ARG;
    next = (path.ptr - data.ptr) + path.len + 1;
    if (x == 'R' || x == 'C' || y == 'R' || y == 'C') {
        TRY(field_at(data, next, &original));
        next += original.len + 1;
    }

    if ((x == 'U' || y == 'U') || (x == 'A' && y == 'A') || (x == 'D' && y == 'D')) {
        out->kind = GIT_CHANGE_CONFLICTED;
    } else if (x == '?') {
        out->kind = GIT_CHANGE_UNTRACKED;
    } else if (x == 'R' || y == 'R') {
        out->kind = GIT_CHANGE_RENAMED;
    } else if (x == 'D' || y == 'D') {
        out->kind = GIT_CHANGE_DELETED;
    } else if (x == 'A' || x == 'C' || y == 'A') {
        out->kind = GIT_CHANGE_ADDED;
    } else {
        out->kind = GIT_CHANGE_MODIFIED;
    }
    out->path = path;
    *at = next;
    return CX_OK;
}

// True if `s` is a full object id: 40 (SHA-1) or 64 (SHA-256) hex digits.
static bool is_object_id(Str s) {
    isize i;
    if (s.len != 40 && s.len != 64) return false;
    for (i = 0; i < s.len; i++) {
        u8 c = s.ptr[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

Status git_ref_read(Str contents, Str *out_ref, Str *out_id) {
    static const Str REF = S_INIT("ref:");
    *out_ref = (Str){0};
    *out_id = (Str){0};
    contents = str_trim(contents);
    if (str_starts_with(contents, REF)) {
        Str ref = str_trim((Str){contents.ptr + REF.len, contents.len - REF.len});
        if (ref.len == 0) return CX_ERR_INVALID_ARG;
        *out_ref = ref;
        return CX_OK;
    }
    if (!is_object_id(contents)) return CX_ERR_INVALID_ARG;
    *out_id = contents;
    return CX_OK;
}

Status git_packed_ref(Str packed, Str ref, Str *out_id) {
    isize at = 0;
    *out_id = (Str){0};
    while (at < packed.len) {
        const u8 *nl = memchr(packed.ptr + at, '\n', (usize)(packed.len - at));
        isize end = nl ? nl - packed.ptr : packed.len;
        Str line = str_trim((Str){packed.ptr + at, end - at});
        const u8 *space = line.len > 0 ? memchr(line.ptr, ' ', (usize)line.len) : NULL;
        at = end + 1;
        if (!space || line.ptr[0] == '#' || line.ptr[0] == '^') continue;
        if (str_eq((Str){space + 1, line.ptr + line.len - (space + 1)}, ref)) {
            Str id = {line.ptr, space - line.ptr};
            if (!is_object_id(id)) return CX_ERR_INVALID_ARG;
            *out_id = id;
            return CX_OK;
        }
    }
    return CX_ERR_NOT_FOUND;
}

Status git_blame_parse(Str data, GitBlame *out) {
    enum { HAS_AUTHOR = 1, HAS_TIME = 2, HAS_ZONE = 4, HAS_SUMMARY = 8, HAS_ALL = 15 };
    const u8 *space = data.len > 0 ? memchr(data.ptr, ' ', (usize)data.len) : NULL;
    isize at = space ? space - data.ptr : 0, i;
    int has = 0;

    *out = (GitBlame){0};
    out->id = (Str){data.ptr, at};
    if (!is_object_id(out->id)) {
        *out = (GitBlame){0};
        return CX_ERR_INVALID_ARG;
    }
    while (at < data.len) {
        const u8 *nl = memchr(data.ptr + at, '\n', (usize)(data.len - at));
        isize end = nl ? nl - data.ptr : data.len;
        Str line = {data.ptr + at, end - at}, key, value;
        at = end + 1;
        if (line.len > 0 && line.ptr[0] == '\t') break;
        space = memchr(line.ptr, ' ', (usize)line.len);
        if (!space) continue;
        key = (Str){line.ptr, space - line.ptr};
        value = (Str){space + 1, line.ptr + line.len - (space + 1)};
        if (str_eq(key, S("author"))) {
            out->author = value;
            has |= HAS_AUTHOR;
        } else if (str_eq(key, S("summary"))) {
            out->summary = value;
            has |= HAS_SUMMARY;
        } else if (str_eq(key, S("author-time")) && number_parse_i64(value, &out->time) == CX_OK) {
            has |= HAS_TIME;
        } else if (str_eq(key, S("author-tz")) && value.len == 5 &&
                   (value.ptr[0] == '+' || value.ptr[0] == '-')) {
            for (i = 1; i < 5 && value.ptr[i] >= '0' && value.ptr[i] <= '9'; i++) {}
            if (i == 5) {
                out->offset = ((value.ptr[1] - '0') * 10 + (value.ptr[2] - '0')) * 3600 +
                              ((value.ptr[3] - '0') * 10 + (value.ptr[4] - '0')) * 60;
                if (value.ptr[0] == '-') out->offset = -out->offset;
                has |= HAS_ZONE;
            }
        }
    }
    if (has != HAS_ALL) {
        *out = (GitBlame){0};
        return CX_ERR_INVALID_ARG;
    }
    return CX_OK;
}

Status git_head_parse(Str head, Str *out_name, bool *out_detached) {
    static const Str HEADS = S_INIT("refs/heads/");
    static const Str REFS = S_INIT("refs/");
    Str name, id;

    *out_name = (Str){0};
    *out_detached = false;
    TRY(git_ref_read(head, &name, &id));
    if (name.len == 0) {
        *out_name = (Str){id.ptr, GIT_SHORT_ID};
        *out_detached = true;
        return CX_OK;
    }
    if (str_starts_with(name, HEADS)) {
        name = (Str){name.ptr + HEADS.len, name.len - HEADS.len};
    } else if (str_starts_with(name, REFS)) {
        name = (Str){name.ptr + REFS.len, name.len - REFS.len};
    }
    if (name.len == 0) return CX_ERR_INVALID_ARG;
    *out_name = name;
    return CX_OK;
}

Status git_dir_pointer(Str file, Str *out) {
    static const Str KEY = S_INIT("gitdir:");
    Str path;
    const u8 *end;

    *out = (Str){0};
    if (!str_starts_with(file, KEY)) return CX_ERR_INVALID_ARG;
    path = (Str){file.ptr + KEY.len, file.len - KEY.len};
    end = memchr(path.ptr, '\n', (usize)path.len);
    if (end) path.len = end - path.ptr;
    path = str_trim(path);
    if (path.len == 0) return CX_ERR_INVALID_ARG;
    *out = path;
    return CX_OK;
}
