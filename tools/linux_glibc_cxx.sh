#!/bin/sh
# C++ compiler wrapper targeting an older Linux glibc floor via `zig c++`.
exec zig c++ -target "${CELIX_ZIG_TARGET:-x86_64-linux-gnu.2.28}" \
    -Wno-unknown-warning-option -Wno-gcc-install-dir-libstdcxx "$@"
