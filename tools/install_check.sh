#!/bin/bash
# Checks that an installed celix runs from where it was installed, with
# nothing from a build directory or from the person's own configuration:
#
#   cmake --install build/release --prefix /tmp/celix
#   bash tools/install_check.sh /tmp/celix
#
# or, for a release archive, the directory it unpacks to:
#
#   tar xzf build/release/package/celix-*.tar.gz -C /tmp
#   bash tools/install_check.sh /tmp/celix-*
#
# The installed tree is copied to a new place first and run from there, so
# that a path to the build directory or the prefix left in it would show.
# Home and the configuration directories are an empty directory, and
# CELIX_RUNTIME is unset: the only runtime directory with anything in it is
# the installed one. Then:
#
#   celix --version                     runs at all (what it links is there)
#   celix --health                      loads the C grammar, which is the
#                                       installed one, and reports no
#                                       grammar, query or languages.toml
#                                       that does not load
#   celix --exit-when-ready <a C file>  draws a first frame of a file whose
#                                       language has a grammar
#
# On Windows this runs under Git Bash. Prints what failed and ends with 1,
# or "installed celix runs from <where>" and 0.
# With --all-grammars, also requires every built-in language in languages.toml
# to load (no `missing` line in `celix --health`) and grammar licences to be
# present under licenses/grammars/.
all_grammars=0
if [ "${1:-}" = "--all-grammars" ]; then
    all_grammars=1
    shift
fi
prefix="${1:?usage: install_check.sh [--all-grammars] <prefix or unpacked archive>}"

work="$(mktemp -d)" || exit 1
trap 'rm -rf "$work"' EXIT
cp -R "$prefix" "$work/moved" || exit 1
mkdir "$work/home" || exit 1

if [ -f "$work/moved/celix.exe" ]; then
    celix="$work/moved/celix.exe"
else
    celix="$work/moved/bin/celix"
fi
if [ ! -x "$celix" ]; then
    echo "install_check: no celix in $prefix (looked for celix.exe and bin/celix)"
    exit 1
fi

unset CELIX_RUNTIME XDG_CONFIG_HOME XDG_DATA_HOME XDG_STATE_HOME XDG_CACHE_HOME
if command -v cygpath >/dev/null 2>&1; then
    home="$(cygpath -w "$work/home")"
else
    home="$work/home"
fi
export HOME="$home" USERPROFILE="$home" APPDATA="$home" LOCALAPPDATA="$home"

cd "$work" || exit 1
printf 'int main(void) { return 0; }\n' >check.c

if ! "$celix" --version; then
    echo "install_check: celix --version failed"
    exit 1
fi
if ! "$celix" --health >health.txt 2>&1; then
    cat health.txt
    echo "install_check: celix --health failed"
    exit 1
fi
if ! grep -E '^ +grammars +(.*, )?c(,|$)' health.txt >/dev/null; then
    cat health.txt
    echo "install_check: the installed C grammar was not found (see the syntax section above)"
    exit 1
fi
if grep -E '^ +(broken|queries) |languages\.toml:' health.txt; then
    echo "install_check: something installed does not load (the lines above, from celix --health)"
    exit 1
fi
if [ "$all_grammars" -eq 1 ]; then
    if grep -E '^ +missing ' health.txt; then
        cat health.txt
        echo "install_check: expected all built-in grammars to be bundled"
        exit 1
    fi
    if [ -z "$(find "$work/moved" -path '*licenses/grammars/*' -type f -print -quit)" ]; then
        echo "install_check: licenses/grammars is missing from the archive"
        exit 1
    fi
fi
if ! "$celix" --exit-when-ready check.c; then
    echo "install_check: celix --exit-when-ready failed on a C file"
    exit 1
fi
for needed in LICENSE licenses/README.md INSTALL.md; do
    if [ -z "$(find "$work/moved" -path "*$needed" -print -quit)" ]; then
        echo "install_check: $needed is not in what was installed"
        exit 1
    fi
done
echo "installed celix runs from $prefix"
