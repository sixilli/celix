#!/bin/bash
# Builds celix on Linux and runs the tests, printing only what went wrong
# and the totals. Meant for checking the POSIX side from a Windows machine
# through WSL:
#
#   wsl -- bash tools/linux_check.sh debug
#   wsl -- bash tools/linux_check.sh asan -DCELIX_SANITIZE=ON
#   wsl -- bash tools/linux_check.sh release -DCMAKE_BUILD_TYPE=Release
#   wsl -- bash tools/linux_check.sh tsan
#
# The first argument names the build directory (build/wsl-<name>); the rest
# go to CMake. The build type is Debug unless one is given.
#
# "tsan" is special: it builds everything with ThreadSanitizer and runs
# the unit tests only, with address-space randomisation off for them,
# which the sanitizer's runtime needs on recent kernels. Run it after
# changing anything that works on another thread.
#
# Only the system's own toolchain is used: a second toolchain on PATH (a
# Homebrew linker, say) mixed with the system compiler fails to link the
# sanitizer runtimes.
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

name="${1:?usage: linux_check.sh <name> [cmake arguments]}"
shift
root="$(cd "$(dirname "$0")/.." && pwd)"
dir="$root/build/wsl-$name"

run=""
if [ "$name" = tsan ]; then
    set -- -DCMAKE_C_FLAGS=-fsanitize=thread -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread         -DCMAKE_MODULE_LINKER_FLAGS=-fsanitize=thread "$@"
    run="setarch $(uname -m) -R"
fi

# inotify does not report every change on a Windows drive mounted in WSL,
# where the build directory usually is: the tests of file watching work in
# a directory on the Linux file system instead (tests/test.h,
# test_watch_dir), removed at the end.
CELIX_TEST_WATCH_DIR="$(mktemp -d)" || exit 1
export CELIX_TEST_WATCH_DIR
trap 'rm -rf "$CELIX_TEST_WATCH_DIR"' EXIT

cd "$root" || exit 1
cmake -S . -B "$dir" -G Ninja -DCMAKE_BUILD_TYPE=Debug "$@" 2>&1 | grep -E 'Error|incomplete'
cmake --build "$dir" -- -k 0 2>&1 |
    grep -E 'error|warning: |FAILED' | grep -v -e '^/usr/bin/cc' -e 'pcre2_error' |
    sed -e "s#$root/##g" | head -40
cd "$dir" || exit 1
$run ./celix_tests 2>&1 | grep -v '^[[:space:]]*$' | tail -30
# The other tests run the editor itself, which the sanitizer's runtime
# will not start without the same treatment.
[ "$name" = tsan ] || ctest 2>&1 | tail -4
