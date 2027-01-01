#!/bin/sh
# Downloads, verifies and installs a celix release archive on Linux or macOS.
#
#   curl -fsSL https://raw.githubusercontent.com/sixilli/celix/main/tools/install.sh | sh
#
# Options (also via CELIX_VERSION, CELIX_PREFIX, CELIX_REPO):
#   --version <ver>   Install a specific release (e.g. 0.0.1); defaults to latest
#   --prefix <dir>    Install prefix (default: ~/.local)
#   --repo <o/r>      GitHub repository (default: sixilli/celix)
#   --help            Show this message
set -eu

REPO="${CELIX_REPO:-sixilli/celix}"
PREFIX="${CELIX_PREFIX:-$HOME/.local}"
VERSION="${CELIX_VERSION:-}"

usage() {
    cat <<'EOF'
Usage: install.sh [--version <ver>] [--prefix <dir>] [--repo <owner/name>]

Downloads a celix release archive (with all 41 prebuilt grammars), verifies
its SHA-256 checksum, and installs it under <prefix> (default: ~/.local).
EOF
}

die() {
    printf 'celix install: %s\n' "$*" >&2
    exit 1
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --version)
            [ "$#" -ge 2 ] || die "--version requires a value"
            VERSION="$2"
            shift 2
            ;;
        --prefix)
            [ "$#" -ge 2 ] || die "--prefix requires a value"
            PREFIX="$2"
            shift 2
            ;;
        --repo)
            [ "$#" -ge 2 ] || die "--repo requires a value"
            REPO="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown option: $1 (try --help)"
            ;;
    esac
done

case "$(uname -s)" in
    Linux)  OS="linux" ;;
    Darwin) OS="macos" ;;
    *)      die "unsupported OS: $(uname -s) (use tools/install.ps1 on Windows)" ;;
esac

case "$(uname -m)" in
    x86_64|amd64)  ARCH="x86_64" ;;
    aarch64|arm64) ARCH="arm64" ;;
    *)             die "unsupported architecture: $(uname -m)" ;;
esac

if [ "$OS" = "macos" ] && [ "$ARCH" != "arm64" ]; then
    die "prebuilt macOS archives are published for Apple Silicon (arm64); build from source on $ARCH"
fi

if command -v curl >/dev/null 2>&1; then
    FETCHER="curl"
elif command -v wget >/dev/null 2>&1; then
    FETCHER="wget"
else
    die "curl or wget is required"
fi

download() {
    url="$1"
    dest="$2"
    if [ "$FETCHER" = "curl" ]; then
        curl -fsSL -o "$dest" "$url"
    else
        wget -q -O "$dest" "$url"
    fi
}

resolve_latest() {
    latest_url="https://github.com/$REPO/releases/latest"
    if [ "$FETCHER" = "curl" ]; then
        final="$(curl -fsSL -o /dev/null -w '%{url_effective}' "$latest_url")"
    else
        final="$(wget -qS --spider "$latest_url" 2>&1 | sed -n 's/^[[:space:]]*[Ll]ocation:[[:space:]]*//p' | tail -n 1 | tr -d '\r')"
    fi
    tag="${final##*/}"
    case "$tag" in
        v?*) printf '%s\n' "${tag#v}" ;;
        *)   die "could not determine latest release from $latest_url (pass --version <ver>)" ;;
    esac
}

if [ -z "$VERSION" ]; then
    VERSION="$(resolve_latest)"
else
    VERSION="${VERSION#v}"
fi

ARCHIVE="celix-${VERSION}-${OS}-${ARCH}.tar.gz"
BASE_URL="https://github.com/${REPO}/releases/download/v${VERSION}"

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT INT TERM

printf 'Downloading %s...\n' "$ARCHIVE"
download "${BASE_URL}/${ARCHIVE}" "${TMPDIR}/${ARCHIVE}"
download "${BASE_URL}/${ARCHIVE}.sha256" "${TMPDIR}/${ARCHIVE}.sha256"

printf 'Verifying SHA-256 checksum...\n'
if command -v sha256sum >/dev/null 2>&1; then
    (cd "$TMPDIR" && sha256sum -c "${ARCHIVE}.sha256")
elif command -v shasum >/dev/null 2>&1; then
    (cd "$TMPDIR" && shasum -a 256 -c "${ARCHIVE}.sha256")
else
    die "sha256sum or shasum is required to verify the download"
fi

if [ "$OS" = "macos" ] && command -v xattr >/dev/null 2>&1; then
    xattr -d com.apple.quarantine "${TMPDIR}/${ARCHIVE}" 2>/dev/null || true
fi

printf 'Installing into %s...\n' "$PREFIX"
mkdir -p "$PREFIX"
# Clear an earlier bundled runtime/grammars tree so stale files do not linger;
# user configuration in ~/.config/celix is untouched.
rm -rf "${PREFIX}/lib/celix"
tar xzf "${TMPDIR}/${ARCHIVE}" -C "$PREFIX" --strip-components=1

"${PREFIX}/bin/cx" --version

case ":${PATH}:" in
    *":${PREFIX}/bin:"*)
        printf 'Installed! Run "cx --health" to check optional tools.\n'
        ;;
    *)
        printf '\nAdd %s/bin to your PATH to run "cx" directly:\n' "$PREFIX"
        printf '  export PATH="%s/bin:$PATH"\n' "$PREFIX"
        ;;
esac
