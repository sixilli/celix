#include "platform/uv_status.h"

#include <uv.h>

Status status_from_uv(int rc) {
    if (rc >= 0) return CX_OK;
    switch (rc) {
    case UV_ENOMEM: return CX_ERR_OOM;
    case UV_EINVAL: return CX_ERR_INVALID_ARG;
    case UV_ENOENT:
    case UV_ENOTDIR:
    case UV_ESRCH: return CX_ERR_NOT_FOUND;
    case UV_EACCES:
    case UV_EPERM:
    case UV_EROFS: return CX_ERR_ACCESS;
    case UV_EEXIST: return CX_ERR_EXISTS;
    case UV_ECANCELED: return CX_ERR_CANCELLED;
    case UV_EBUSY:
    case UV_EAGAIN: return CX_ERR_BUSY;
    case UV_ENOSYS:
    case UV_ENOTSUP: return CX_ERR_UNSUPPORTED;
    case UV_EOVERFLOW:
    case UV_ENAMETOOLONG:
    case UV_E2BIG: return CX_ERR_OVERFLOW;
    default: return CX_ERR_IO;
    }
}

Status uv_fail(Err *err, int rc, const char *what) {
    Status st = status_from_uv(rc);
    if (st == CX_OK) return CX_OK;
    return ERR(err, st, "%s: %s", what, uv_strerror(rc));
}
