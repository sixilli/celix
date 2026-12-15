#!/bin/bash
# Builds celix on Linux and runs the tests, printing where it builds, what
# went wrong and the totals. Meant for checking the POSIX side from a
# Windows machine through WSL:
#
#   wsl -- bash tools/linux_check.sh debug
#   wsl -- bash tools/linux_check.sh asan -DCELIX_SANITIZE=ON
#   wsl -- bash tools/linux_check.sh release -DCMAKE_BUILD_TYPE=Release
#   wsl -- bash tools/linux_check.sh tsan
#   wsl -- bash tools/linux_check.sh tidy -DCELIX_CLANG_TIDY_EXE=<path to clang-tidy>
#   wsl -- bash tools/linux_check.sh clean
#
# The first argument names the build directory (wsl-<name>); the rest go to
# CMake. The build type is Debug unless one is given.
#
# The build directory is not in the repository. Through WSL the repository
# is on a Windows drive, where every file operation costs several times
# what it does on Linux's own file system, and a build is mostly small file
# operations. It is under
#
#   ${XDG_CACHE_HOME:-$HOME/.cache}/celix-build/<checkout>/wsl-<name>
#
# where <checkout> is the repository directory's name and a checksum of its
# path, so that every worktree has its own. The sources stay where they
# are. To build somewhere else, set CELIX_CHECK_BUILD_ROOT to the directory
# that is to hold wsl-<name> (relative to the repository if it does not
# start with a slash), so for the place this script used before:
#
#   wsl -- env CELIX_CHECK_BUILD_ROOT=build bash tools/linux_check.sh debug
#
# "clean" removes this checkout's build directories from the cache, and
# those of every checkout that is no longer there (a deleted worktree),
# naming each.
#
# "tsan" is special: it builds everything with ThreadSanitizer and runs
# the unit tests only, with address-space randomisation off for them,
# which the sanitizer's runtime needs on recent kernels. Run it after
# changing anything that works on another thread.
#
# "tidy" is special too: it builds with clang-tidy on our own code
# (CELIX_CLANG_TIDY) and runs no tests.
#
# Ends with 0 if everything was built, every test passed and no sanitizer
# reported anything; with 1 otherwise, which is what continuous integration
# goes by (.github/workflows/ci.yml).
#
# Only the system's own toolchain is used: a second toolchain on PATH (a
# Homebrew linker, say) mixed with the system compiler fails to link the
# sanitizer runtimes.
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

name="${1:?usage: linux_check.sh <name>|clean [cmake arguments]}"
shift
root="$(cd "$(dirname "$0")/.." && pwd)"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/celix-build"

if [ "$name" = clean ]; then
    for source in "$cache"/*/source; do
        [ -f "$source" ] || continue
        from="$(cat "$source")"
        if [ "$from" = "$root" ] || [ ! -d "$from" ]; then
            echo "removing $(dirname "$source") (built from $from)"
            rm -rf "$(dirname "$source")" || exit 1
        fi
    done
    exit 0
fi

if [ -n "$CELIX_CHECK_BUILD_ROOT" ]; then
    case "$CELIX_CHECK_BUILD_ROOT" in
    /*) base="$CELIX_CHECK_BUILD_ROOT" ;;
    *) base="$root/$CELIX_CHECK_BUILD_ROOT" ;;
    esac
else
    base="$cache/$(basename "$root")-$(printf %s "$root" | cksum | cut -d' ' -f1)"
    mkdir -p "$base" && printf '%s\n' "$root" >"$base/source" || exit 1
fi
dir="$base/wsl-$name"
echo "build directory: $dir"

run=""
if [ "$name" = tsan ]; then
    set -- -DCMAKE_C_FLAGS=-fsanitize=thread -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread         -DCMAKE_MODULE_LINKER_FLAGS=-fsanitize=thread "$@"
    run="setarch $(uname -m) -R"
fi
[ "$name" = tidy ] && set -- -DCELIX_CLANG_TIDY=ON "$@"

# inotify does not report every change on a Windows drive mounted in WSL,
# where the build directory is when CELIX_CHECK_BUILD_ROOT puts it in the
# repository: the tests of file watching work in a directory on the Linux
# file system instead (tests/test.h, test_watch_dir), removed at the end.
CELIX_TEST_WATCH_DIR="$(mktemp -d)" || exit 1
export CELIX_TEST_WATCH_DIR
trap 'rm -rf "$CELIX_TEST_WATCH_DIR"' EXIT

cd "$root" || exit 1
cmake -S . -B "$dir" -G Ninja -DCMAKE_BUILD_TYPE=Debug "$@" 2>&1 | grep -E 'Error|incomplete'
cmake --build "$dir" -- -k 0 2>&1 |
    grep -E 'error|warning: |FAILED' | grep -v -e '^/usr/bin/cc' -e 'pcre2_error' |
    sed -e "s#$root/##g" | head -40
built="${PIPESTATUS[0]}"
if [ "$built" -ne 0 ]; then
    echo "the build failed: no tests were run"
    exit 1
fi
[ "$name" = tidy ] && exit 0
cd "$dir" || exit 1
# A sanitizer's report can come long before the end: its summary lines
# are shown wherever they were, then the last of the output.
$run ./celix_tests > unit.log 2>&1
failed=$?
grep -E '^SUMMARY: |Sanitizer: reported' unit.log | sort | uniq -c
grep -q -E '^SUMMARY: |Sanitizer: reported' unit.log && failed=1
grep -v -e '^[[:space:]]*$' -e '^SUMMARY: ' unit.log | tail -30
# The other tests run the editor itself, which the sanitizer's runtime
# will not start without the same treatment. CTest's "unit" test is the
# program that has just run, and most of the time of a check: it is left
# out, so CTest's total is one less than `ctest` alone gives.
if [ "$name" != tsan ]; then
    ctest -E '^unit$' 2>&1 | tail -4
    [ "${PIPESTATUS[0]}" -eq 0 ] || failed=1
fi
[ "$failed" -eq 0 ]
