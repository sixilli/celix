#include "platform/clipboard.h"

#include <limits.h>
#include <stdio.h>

#include "platform/win32_internal.h"

// Only one program can have the clipboard open at a time, and clipboard
// managers open it whenever it changes. Try for a short while.
static bool clipboard_open(void) {
    int attempt;
    for (attempt = 0; attempt < 20; attempt++) {
        if (OpenClipboard(NULL)) return true;
        Sleep(5);
    }
    return false;
}

Status clipboard_probe(Clipboard *cb, Arena *perm, Arena *scratch) {
    (void)perm;
    (void)scratch;
    cb->probed = true;
    return CX_OK;
}

Status clipboard_copy(Clipboard *dst, const Clipboard *src, Arena *perm) {
    (void)perm;
    *dst = *src;
    return CX_OK;
}

Status clipboard_set(Clipboard *cb, Arena *perm, Arena *scratch, ClipboardKind kind, Str text,
                     Err *err) {
    HGLOBAL block;
    wchar_t *wide;
    int wide_len = 0;
    Status st = CX_OK;

    (void)perm;
    (void)scratch;
    cb->probed = true;
    if (kind != CLIPBOARD_SYSTEM) {
        return ERR(err, CX_ERR_UNSUPPORTED, "Windows has no primary selection");
    }
    if (text.len > INT_MAX) return ERR(err, CX_ERR_OVERFLOW, "too much text for the clipboard");
    if (text.len > 0) {
        // Bytes that are not UTF-8 become U+FFFD rather than failing.
        wide_len = MultiByteToWideChar(CP_UTF8, 0, (const char *)text.ptr, (int)text.len, NULL, 0);
        if (wide_len <= 0) return ERR(err, CX_ERR_IO, "cannot convert the text for the clipboard");
    }
    // The clipboard takes ownership of a block from the system's own heap;
    // there is no other way to hand it text.
    block = GlobalAlloc(GMEM_MOVEABLE, ((usize)wide_len + 1) * sizeof(wchar_t));
    wide = block ? GlobalLock(block) : NULL;
    if (!wide) {
        if (block) GlobalFree(block);
        return ERR(err, CX_ERR_OOM, "out of memory copying to the clipboard");
    }
    if (wide_len > 0) {
        MultiByteToWideChar(CP_UTF8, 0, (const char *)text.ptr, (int)text.len, wide, wide_len);
    }
    wide[wide_len] = 0;
    GlobalUnlock(block);

    if (!clipboard_open()) {
        GlobalFree(block);
        return ERR(err, CX_ERR_BUSY, "the clipboard is in use by another program");
    }
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, block)) {
        st = ERR(err, win32_status(GetLastError()), "cannot write to the clipboard");
        GlobalFree(block); // still ours: the clipboard did not take it
    }
    CloseClipboard();
    return st;
}

Status clipboard_get(Clipboard *cb, Arena *perm, Arena *a, ClipboardKind kind, Str *out, Err *err) {
    HANDLE block;
    const wchar_t *wide;
    Status st = CX_OK;

    (void)perm;
    cb->probed = true;
    *out = (Str){0};
    if (kind != CLIPBOARD_SYSTEM) {
        return ERR(err, CX_ERR_UNSUPPORTED, "Windows has no primary selection");
    }
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return CX_OK; // empty, or not text
    if (!clipboard_open()) {
        return ERR(err, CX_ERR_BUSY, "the clipboard is in use by another program");
    }
    block = GetClipboardData(CF_UNICODETEXT);
    wide = block ? GlobalLock(block) : NULL;
    if (wide) {
        st = win32_utf8(a, wide, (isize)wcslen(wide), out);
        if (st != CX_OK) st = ERR(err, st, "cannot read the clipboard");
        GlobalUnlock(block);
    }
    CloseClipboard();
    return st;
}

void clipboard_describe(Clipboard *cb, Arena *perm, Arena *scratch, char *buf, isize cap) {
    (void)perm;
    (void)scratch;
    cb->probed = true;
    snprintf(buf, (usize)cap, "the Windows clipboard");
}
