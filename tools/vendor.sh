#!/bin/sh
# vendor.sh : copy a release of netchan into another project's tree
#
# Vendoring is the supported way to use netchan, so this does the copying:
# it fetches the source snapshot GitHub serves for a tag, takes the layers
# asked for and the ones they depend on, and records what it took so the
# next upgrade knows where it started.
#
# Fetch the script from the release you want, read it, then run it. Do not pipe
# it straight into a shell: that runs whatever the server sends with no chance
# to look first. A tag is a stable name as long as the maintainer does not move
# it, and this script verifies the source tarball it downloads against the
# sha256 the release publishes, so a moved tag or a tampered asset is caught.
#
#   TAG=v0.5.0    # whichever release you want
#   curl -fsSLO "https://raw.githubusercontent.com/OrangeTide/netchan/$TAG/tools/vendor.sh"
#   less vendor.sh && sh vendor.sh --version "$TAG"

set -eu

# Overridable so a fork, a mirror, or an offline copy can be used in place of
# the canonical repository. The defaults are what anyone piping this from the
# network wants.
REPO=${NETCHAN_VENDOR_REPO:-OrangeTide/netchan}
BASE_URL=${NETCHAN_VENDOR_BASE_URL:-https://github.com}
API_URL=${NETCHAN_VENDOR_API_URL:-https://api.github.com}

VERSION=latest
DEST=third_party/netchan
LAYERS=
FORCE=0
LIST=0

usage() {
    cat <<'EOF'
Usage: vendor.sh [options]

  --version <tag>   release to take, e.g. v0.5.0, or "latest" (default)
  --layer <name>    what to copy; repeatable, defaults to core
  --dest <dir>      where to put it (default: third_party/netchan)
  --force           overwrite an existing destination
  --list            print what each layer copies, then exit
  --help            this

Layers, each of which pulls in what it needs:

  core     the protocol            src/
  udp      core + UDP addresses    transport/nc_udp.*
  ws       core + WebSocket codec  transport/nc_ws.*
  crypto   core + encryption       crypto/, third_party/
  idl      microser, the encoder   idl/
  auth     crypto + idl + a login  auth/
  disco    finding servers         discovery/
  micro    the microchan variant   microchan/src/, microchan/transport/mc_udp.*
  all      everything above

Examples:

  vendor.sh --layer auth --layer udp --dest vendor/netchan
  vendor.sh --version v0.5.0 --layer core
EOF
}

# Each layer names its own files. Dependencies are resolved separately, so
# these lists stay honest about what the layer itself is.
layer_paths() {
    case "$1" in
    core)   echo "src" ;;
    udp)    echo "transport/nc_udp.c transport/nc_udp.h" ;;
    ws)     echo "transport/nc_ws.c transport/nc_ws.h" ;;
    crypto) echo "crypto third_party" ;;
    idl)    echo "idl" ;;
    auth)   echo "auth" ;;
    disco)  echo "discovery" ;;
    micro)  echo "microchan/src microchan/transport/mc_udp.c microchan/transport/mc_udp.h" ;;
    *)      echo "" ;;
    esac
}

# A layer is useless without the ones below it, and someone asking for auth
# should not have to know that it needs crypto, which needs monocypher.
layer_deps() {
    case "$1" in
    core)   echo "" ;;
    udp)    echo "core" ;;
    ws)     echo "core" ;;
    crypto) echo "core" ;;
    idl)    echo "" ;;
    auth)   echo "core crypto idl" ;;
    disco)  echo "idl" ;;
    micro)  echo "" ;;
    *)      echo "" ;;
    esac
}

die() {
    echo "vendor.sh: $*" >&2
    exit 1
}

have() {
    command -v "$1" >/dev/null 2>&1
}

# curl and wget are both common and neither is guaranteed.
fetch() {
    url=$1
    out=$2
    if have curl; then
        curl -fsSL "$url" -o "$out"
    elif have wget; then
        wget -qO "$out" "$url"
    else
        die "need curl or wget"
    fi
}

fetch_stdout() {
    if have curl; then
        curl -fsSL "$1"
    elif have wget; then
        wget -qO- "$1"
    else
        die "need curl or wget"
    fi
}

# Print the sha256 of a file as a bare hex digest, using whichever tool is
# present. These three cover coreutils, macOS and BSD, and anything with
# openssl, which is the same spread fetch() covers for curl and wget.
sha256_of() {
    if have sha256sum; then
        sha256sum "$1" | cut -d' ' -f1
    elif have shasum; then
        shasum -a 256 "$1" | cut -d' ' -f1
    elif have openssl; then
        openssl dgst -sha256 "$1" | sed 's/.*= *//'
    else
        die "need sha256sum, shasum, or openssl to verify the download"
    fi
}

while [ $# -gt 0 ]; do
    case "$1" in
    --version) [ $# -ge 2 ] || die "--version needs a value"; VERSION=$2; shift 2 ;;
    --dest)    [ $# -ge 2 ] || die "--dest needs a value";    DEST=$2;    shift 2 ;;
    --layer)   [ $# -ge 2 ] || die "--layer needs a value"
               LAYERS="$LAYERS $2"; shift 2 ;;
    --force)   FORCE=1; shift ;;
    --list)    LIST=1; shift ;;
    --help|-h) usage; exit 0 ;;
    *)         usage >&2; die "unknown option: $1" ;;
    esac
done

if [ "$LIST" -eq 1 ]; then
    for l in core udp ws crypto idl auth disco micro; do
        printf '%-8s %s\n' "$l" "$(layer_paths "$l")"
    done
    exit 0
fi

[ -n "$LAYERS" ] || LAYERS=core

case " $LAYERS " in
*" all "*) LAYERS="core udp ws crypto idl auth disco micro" ;;
esac

# Expand dependencies and drop duplicates, so --layer auth --layer core does
# not copy src/ twice.
WANTED=
for l in $LAYERS; do
    [ -n "$(layer_paths "$l")" ] || die "unknown layer: $l (try --list)"
    for d in $(layer_deps "$l") "$l"; do
        case " $WANTED " in
        *" $d "*) ;;
        *) WANTED="$WANTED $d" ;;
        esac
    done
done

if [ "$VERSION" = latest ]; then
    echo "vendor.sh: asking for the latest release of $REPO"
    VERSION=$(fetch_stdout "$API_URL/repos/$REPO/releases/latest" \
              | sed -n 's/.*"tag_name" *: *"\([^"]*\)".*/\1/p' | head -n 1) || true
    [ -n "$VERSION" ] || die "could not determine the latest release; pass --version"
fi

case "$VERSION" in
v*) ;;
*)  VERSION="v$VERSION" ;;
esac

if [ -e "$DEST" ] && [ "$FORCE" -ne 1 ]; then
    die "$DEST already exists (use --force to overwrite, after checking what is in it)"
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/netchan-vendor.XXXXXX") ||
    die "cannot make a temporary directory"
trap 'rm -rf "$TMP"' EXIT INT TERM

# A release publishes the source as an attached asset with a sibling .sha256,
# not GitHub's on-demand archive: the asset is a fixed set of bytes once
# uploaded, so a digest taken then stays valid, which the on-demand archive
# does not promise. Fetch both and refuse to go on without a matching hash.
ASSET="netchan-${VERSION#v}.tar.gz"
URL="$BASE_URL/$REPO/releases/download/$VERSION/$ASSET"
echo "vendor.sh: fetching $URL"
fetch "$URL" "$TMP/src.tar.gz" ||
    die "cannot fetch $ASSET for $VERSION (does the release exist?)"
fetch "$URL.sha256" "$TMP/src.tar.gz.sha256" ||
    die "cannot fetch $ASSET.sha256; refusing an unverified download"

EXPECT=$(cut -d' ' -f1 "$TMP/src.tar.gz.sha256" | tr -d '\r\n ')
[ -n "$EXPECT" ] || die "the published checksum for $ASSET is empty"
ACTUAL=$(sha256_of "$TMP/src.tar.gz")
[ "$EXPECT" = "$ACTUAL" ] ||
    die "sha256 mismatch for $ASSET: published $EXPECT, got $ACTUAL"
echo "vendor.sh: verified $ASSET sha256 $ACTUAL"

have tar || die "need tar"
tar -xzf "$TMP/src.tar.gz" -C "$TMP" || die "cannot unpack the snapshot"

# GitHub names the directory <repo>-<tag without the v>, but that is its
# convention rather than a promise, so find it instead of assuming it.
SRC=
for d in "$TMP"/*/; do
    [ -d "$d" ] || continue
    [ -f "$d/src/netchan.h" ] || continue
    SRC=${d%/}
    break
done
[ -n "$SRC" ] || die "the snapshot does not look like netchan"

mkdir -p "$DEST"

# Overwriting with a different set of layers would otherwise leave the ones
# no longer asked for sitting there, stale and still compiling. Take out what
# the last run recorded before writing what this one wants.
if [ "$FORCE" -eq 1 ] && [ -f "$DEST/VENDORED.md" ]; then
    prev=$(sed -n 's/^| Layers | \(.*\) |$/\1/p' "$DEST/VENDORED.md")
    for l in $prev; do
        for p in $(layer_paths "$l"); do
            rm -rf "${DEST:?}/$p"
        done
    done
fi

copied=
for l in $WANTED; do
    for p in $(layer_paths "$l"); do
        [ -e "$SRC/$p" ] || die "$p is missing from $VERSION"
        mkdir -p "$DEST/$(dirname "$p")"
        rm -rf "${DEST:?}/$p"
        cp -R "$SRC/$p" "$DEST/$p"
        copied="$copied $p"
    done
done

# The licence travels with the code, always.
cp "$SRC/LICENSE" "$DEST/LICENSE"

# What a later upgrade needs to know, and what a reader needs to answer
# "where did this come from and is it current".
cat > "$DEST/VENDORED.md" <<EOF
# Vendored netchan

| | |
| --- | --- |
| Version | \`$VERSION\` |
| Source | <$URL> |
| sha256 | \`$ACTUAL\` |
| Layers | ${WANTED# } |

Copied by \`tools/vendor.sh\` from the release snapshot. Do not edit these
files in place: local changes are lost on the next upgrade and make it
impossible to tell what version this is. Upgrade by re-running the script
with a newer \`--version\`, then read the upstream CHANGELOG for wire breaks.

Wire compatibility holds within a minor version and no further.
EOF

echo "vendor.sh: copied into $DEST"
for p in $copied; do
    echo "  $p"
done

echo
echo "Add the include paths your build needs, one per directory taken:"
printf ' '
for l in $WANTED; do
    case "$l" in
    core)   printf ' -I%s/src' "$DEST" ;;
    udp|ws) printf ' -I%s/transport' "$DEST" ;;
    crypto) printf ' -I%s/crypto -I%s/third_party' "$DEST" "$DEST" ;;
    idl)    printf ' -I%s/idl' "$DEST" ;;
    auth)   printf ' -I%s/auth' "$DEST" ;;
    disco)  printf ' -I%s/discovery' "$DEST" ;;
    micro)  printf ' -I%s/microchan/src -I%s/microchan/transport' "$DEST" "$DEST" ;;
    esac
done
echo
echo
echo "Details are in $DEST/VENDORED.md."
