#!/bin/sh
# idl-portable.sh : prove the microser IDL compiler is awk-dialect independent.
#
# The generator is two awk programs run by idl/microser-gen.sh. It is meant to
# run under any POSIX awk, so this builds a reference .idl under every awk that
# is installed (gawk, mawk, busybox awk) and requires byte-identical output. A
# gawk-only builtin, or any reliance on associative-array iteration order,
# would make the outputs diverge and fail this check. It also parses a field
# written without spaces around "=", which the positional parser must accept.
#
#   sh tools/idl-portable.sh      (or: make check-idl-portable)

set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
gen="$root/idl/microser-gen.sh"
idl="$root/tests/microser_proto.idl"

tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT INT TERM

# The include guard and Pascal unit name come from the output base, so use one
# base for every awk and copy the results aside, keeping the base identical.
run_one() {
    AWK="$1" "$gen" -l c      "$idl" "$tmp/out"
    AWK="$1" "$gen" -l pascal "$idl" "$tmp/out"
}

first=""
tried=""
for awkbin in gawk mawk "busybox awk"; do
    command -v "${awkbin%% *}" >/dev/null 2>&1 || continue
    safe=$(printf '%s' "$awkbin" | tr ' ' '_')
    run_one "$awkbin"
    for ext in h c pas; do
        cp "$tmp/out.$ext" "$tmp/$safe.$ext"
    done
    tried="$tried $awkbin"
    if [ -z "$first" ]; then
        first=$safe
        firstname=$awkbin
    else
        for ext in h c pas; do
            if ! cmp -s "$tmp/$first.$ext" "$tmp/$safe.$ext"; then
                echo "idl-portable: $awkbin output differs from $firstname (.$ext)" >&2
                exit 1
            fi
        done
    fi
done

if [ -z "$first" ]; then
    echo "idl-portable: no awk found (need gawk, mawk, or busybox awk)" >&2
    exit 1
fi

# The "=" without surrounding spaces must parse (regression for the positional
# field parser). Pre-fix this exited non-zero with "has number 0".
printf 'message M\n    uint32 id=1\nend\n' > "$tmp/nospace.idl"
if ! "$gen" -l c "$tmp/nospace.idl" "$tmp/nospace" >/dev/null 2>&1; then
    echo "idl-portable: a field written \"id=1\" failed to parse" >&2
    exit 1
fi

echo "idl-portable: generator output identical across:$tried"
