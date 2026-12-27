#include "lsp/settings.h"

#include <float.h>

#include "core/str.h"

static void *json_malloc(void *ctx, size_t size) {
    return arena_push(ctx, size, 16);
}

static void *json_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    void *fresh = arena_push(ctx, size, 16);
    if (fresh && ptr) memcpy(fresh, ptr, old_size < size ? old_size : size);
    return fresh;
}

static void json_free(void *ctx, void *ptr) {
    (void)ctx;
    (void)ptr;
}

yyjson_alc lsp_json_alc(Arena *a) {
    yyjson_alc alc = {json_malloc, json_realloc, json_free, a};
    return alc;
}

// `value` as a JSON value of `doc`, all the way down.
static Status json_from_toml(yyjson_mut_doc *doc, toml_datum_t value, yyjson_mut_val **out) {
    yyjson_mut_val *made = NULL;
    int k;
    *out = NULL;
    switch (value.type) {
    case TOML_STRING:
        made = yyjson_mut_strncpy(doc, value.u.str.ptr, (size_t)value.u.str.len);
        break;
    case TOML_INT64: made = yyjson_mut_sint(doc, value.u.int64); break;
    case TOML_FP64:
        if (!(value.u.fp64 >= -DBL_MAX && value.u.fp64 <= DBL_MAX)) return CX_ERR_UNSUPPORTED;
        made = yyjson_mut_real(doc, value.u.fp64);
        break;
    case TOML_BOOLEAN: made = yyjson_mut_bool(doc, value.u.boolean); break;
    case TOML_ARRAY:
        made = yyjson_mut_arr(doc);
        for (k = 0; made && k < value.u.arr.size; k++) {
            yyjson_mut_val *item;
            TRY(json_from_toml(doc, value.u.arr.elem[k], &item));
            if (!yyjson_mut_arr_add_val(made, item)) return CX_ERR_OOM;
        }
        break;
    case TOML_TABLE:
        made = yyjson_mut_obj(doc);
        for (k = 0; made && k < value.u.tab.size; k++) {
            yyjson_mut_val *item;
            yyjson_mut_val *key =
                yyjson_mut_strncpy(doc, value.u.tab.key[k], (size_t)value.u.tab.len[k]);
            TRY(json_from_toml(doc, value.u.tab.value[k], &item));
            if (!key || !yyjson_mut_obj_add(made, key, item)) return CX_ERR_OOM;
        }
        break;
    case TOML_UNKNOWN:
    case TOML_DATE:
    case TOML_TIME:
    case TOML_DATETIME:
    case TOML_DATETIMETZ: return CX_ERR_UNSUPPORTED;
    }
    if (!made) return CX_ERR_OOM;
    *out = made;
    return CX_OK;
}

// Lays the TOML table `table` over the JSON object `obj` of `doc`, key by
// key: a key that is a table in both is laid over in the same way; any
// other takes the place of what `obj` had under it, or is added.
static Status lay_over(yyjson_mut_doc *doc, yyjson_mut_val *obj, toml_datum_t table) {
    int k;
    for (k = 0; k < table.u.tab.size; k++) {
        toml_datum_t value = table.u.tab.value[k];
        size_t key_len = (size_t)table.u.tab.len[k];
        yyjson_mut_val *had = yyjson_mut_obj_getn(obj, table.u.tab.key[k], key_len);
        yyjson_mut_val *key, *item;
        bool put;
        if (value.type == TOML_TABLE && yyjson_mut_is_obj(had)) {
            TRY(lay_over(doc, had, value));
            continue;
        }
        key = yyjson_mut_strncpy(doc, table.u.tab.key[k], key_len);
        TRY(json_from_toml(doc, value, &item));
        put = key &&
              (had ? yyjson_mut_obj_replace(obj, key, item) : yyjson_mut_obj_add(obj, key, item));
        if (!put) return CX_ERR_OOM;
    }
    return CX_OK;
}

Status lsp_settings_from_toml(Arena *a, Str base, toml_datum_t table, Str *out) {
    yyjson_alc alc = lsp_json_alc(a);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(&alc);
    yyjson_mut_val *root;
    size_t len = 0;
    char *text;
    *out = (Str){0};
    if (!doc) return CX_ERR_OOM;
    if (base.len > 0) {
        yyjson_doc *read;
        TRY(str_to_cstr(a, base, &text));
        read = yyjson_read_opts(text, (size_t)base.len, 0, &alc, NULL);
        if (!read || !yyjson_is_obj(yyjson_doc_get_root(read))) return CX_ERR_INVALID_ARG;
        root = yyjson_val_mut_copy(doc, yyjson_doc_get_root(read));
        if (!root) return CX_ERR_OOM;
    } else {
        root = yyjson_mut_obj(doc);
        if (!root) return CX_ERR_OOM;
    }
    TRY(lay_over(doc, root, table));
    yyjson_mut_doc_set_root(doc, root);
    text = yyjson_mut_write_opts(doc, 0, &alc, &len, NULL);
    if (!text) return CX_ERR_OOM;
    *out = (Str){(const u8 *)text, (isize)len};
    return CX_OK;
}

Status lsp_settings_section(yyjson_mut_doc *doc, yyjson_val *settings, Str section,
                            yyjson_mut_val **out) {
    yyjson_val *at = settings;
    *out = NULL;
    while (at && section.len > 0) {
        const u8 *dot = memchr(section.ptr, '.', (usize)section.len);
        isize n = dot ? (isize)(dot - section.ptr) : section.len;
        at = yyjson_obj_getn(at, (const char *)section.ptr, (size_t)n);
        section = dot ? (Str){dot + 1, section.len - n - 1} : (Str){0};
    }
    *out = at ? yyjson_val_mut_copy(doc, at) : yyjson_mut_null(doc);
    return *out ? CX_OK : CX_ERR_OOM;
}
