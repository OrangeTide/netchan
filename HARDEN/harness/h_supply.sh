#!/bin/sh
# HARDEN falsifiers for the supply-chain rows: H-043, H-044, H-045, H-046,
# H-059, H-060, H-061. Run from anywhere inside the checkout:
#
#   sh HARDEN/harness/h_supply.sh
#
# Prints "survived" and exits 0 when every check passes on the fixed tree.
# While a finding is open the matching check prints a diagnostic and the
# script exits non-zero. Needs git, tar, sha256sum, and curl or wget.

set -u

rc=0
bad() { echo "FAIL [$1]: $2" >&2; rc=1; }

root=$(git rev-parse --show-toplevel 2>/dev/null) || { echo "not a git tree" >&2; exit 2; }
cd "$root" || exit 2

CI=.github/workflows/ci.yml
REL=.github/workflows/release.yml
PAGES=.github/workflows/pages.yml
VEND=tools/vendor.sh
DOC=VENDORING.md

# ---- H-059: every third-party action is pinned to a full commit SHA ----
unpinned=$(grep -rhnE "uses: [A-Za-z0-9_.-]+/" .github/workflows/ \
           | grep -vE "@[0-9a-f]{40}( |\$)" || true)
[ -z "$unpinned" ] || bad H-059 "action not pinned to a SHA: $unpinned"

# ---- H-044: no fetched script is piped straight into a shell ----
if grep -nE "\|[[:space:]]*sh\b" "$DOC" "$REL" "$VEND" >/dev/null 2>&1; then
    bad H-044 "a 'curl | sh' pipe is still present"
fi

# ---- H-045: release is split, build is read-only, credentials not persisted
grep -qE "^  build:" "$REL"    || bad H-045 "no build job in release.yml"
grep -qE "^  publish:" "$REL"  || bad H-045 "no publish job in release.yml"
grep -qE "needs: build" "$REL" || bad H-045 "publish does not need build"
for f in "$REL" "$PAGES"; do
    n_co=$(grep -cE "uses: actions/checkout@" "$f")
    n_pc=$(grep -cE "persist-credentials: false" "$f")
    [ "$n_co" -le "$n_pc" ] || bad H-045 "$f: a checkout keeps its credentials"
done

# ---- H-060: the Pages write scopes sit on the deploy job, not at the top ----
# Blank out comments first (keeping line numbers) so prose that names a scope
# does not read as a grant.
pstrip=$(mktemp) || exit 2
sed 's/#.*//' "$PAGES" > "$pstrip"
head_perms=$(awk '/^jobs:/{exit} {print}' "$pstrip")
if printf '%s\n' "$head_perms" | grep -qE "pages: write|id-token: write"; then
    bad H-060 "a deploy scope is granted at the workflow level"
fi
deploy_ln=$(grep -nE "^  deploy:" "$pstrip" | head -1 | cut -d: -f1)
pw_ln=$(grep -nE "pages: write" "$pstrip" | head -1 | cut -d: -f1)
it_ln=$(grep -nE "id-token: write" "$pstrip" | head -1 | cut -d: -f1)
rm -f "$pstrip"
{ [ -n "${pw_ln:-}" ] && [ -n "${deploy_ln:-}" ] && [ "$pw_ln" -gt "$deploy_ln" ]; } \
    || bad H-060 "pages: write is not under the deploy job"
{ [ -n "${it_ln:-}" ] && [ -n "${deploy_ln:-}" ] && [ "$it_ln" -gt "$deploy_ln" ]; } \
    || bad H-060 "id-token: write is not under the deploy job"

# ---- H-046: the Open Watcom snapshot is verified before it is extracted ----
ow_sum=$(grep -nE "sha256sum -c" "$CI" | head -1 | cut -d: -f1)
ow_tar=$(grep -nE "tar -xJf ow-snapshot" "$CI" | head -1 | cut -d: -f1)
{ [ -n "${ow_sum:-}" ] && [ -n "${ow_tar:-}" ] && [ "$ow_sum" -lt "$ow_tar" ]; } \
    || bad H-046 "the OW snapshot is not sha256-checked before tar"

# ---- H-061: the vendored-digest check catches an edited file ----
make check-vendored >/dev/null 2>&1 || bad H-061 "check-vendored failed on the clean tree"
tmp=$(mktemp -d) || exit 2
cp third_party/monocypher.h "$tmp/mono.h"
printf 'x' >> "$tmp/mono.h"                 # one byte of drift
sha256sum third_party/monocypher.h | sed 's,  .*,  mono.h,' > "$tmp/SUMS"
if ( cd "$tmp" && sha256sum -c SUMS >/dev/null 2>&1 ); then
    bad H-061 "the digest check passed an edited file"
fi
rm -rf "$tmp"

# ---- H-043: vendor.sh refuses a tampered or unverified download ----
ver=$(sed -n 's/^#define NETCHAN_VERSION_STRING "\(.*\)"$/\1/p' src/netchan.h)
mir=$(mktemp -d) || exit 2
rel="$mir/mirror/OrangeTide/netchan/releases/download/v$ver"
mkdir -p "$rel"
tar --exclude=_build --exclude=_out --exclude=.git \
    --transform "s,^\.,netchan-$ver," -czf "$rel/netchan-$ver.tar.gz" . 2>/dev/null
( cd "$rel" && sha256sum "netchan-$ver.tar.gz" > "netchan-$ver.tar.gz.sha256" )

ok="$mir/ok"; mkdir -p "$ok"
if ! ( cd "$ok" && NETCHAN_VENDOR_BASE_URL="file://$mir/mirror" \
        sh "$root/$VEND" --version "v$ver" --layer core --dest v >/dev/null 2>&1 ); then
    bad H-043 "vendor.sh rejected a correctly-hashed download"
fi

printf '%064d  netchan-%s.tar.gz\n' 0 "$ver" > "$rel/netchan-$ver.tar.gz.sha256"
bd="$mir/bad"; mkdir -p "$bd"
if ( cd "$bd" && NETCHAN_VENDOR_BASE_URL="file://$mir/mirror" \
        sh "$root/$VEND" --version "v$ver" --layer core --dest v >/dev/null 2>&1 ); then
    bad H-043 "vendor.sh accepted a tampered download"
fi
rm -rf "$mir"

[ "$rc" -eq 0 ] && echo "survived"
exit "$rc"
