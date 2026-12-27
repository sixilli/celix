#!/bin/sh
# C compiler wrapper targeting an older Linux glibc floor via `zig cc`.
exec zig cc -target "${CELIX_ZIG_TARGET:-x86_64-linux-gnu.2.28}" \
    -Wno-unknown-warning-option -Wno-gcc-install-dir-libstdcxx "$@"
