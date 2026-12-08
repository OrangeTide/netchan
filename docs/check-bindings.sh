#!/bin/sh
# check-bindings.sh : fail if a language binding does not cover the shim
#
# Usage: check-bindings.sh netchan_bind.h netchan.pas netchan_lua.c
#
# The bindings reference is generated from bindings/netchan_bind.h, so it lists
# every function the shim exports. The Lua module and the Free Pascal unit are
# hand-written and must keep up: a function added to the shim has to gain a
# Pascal external and a Lua call, or the reference promises something a binding
# does not deliver. This finds every exported shim function and fails if either
# binding never names it, so a half-finished addition breaks the build instead
# of shipping.

set -eu

HDR=${1:?usage: check-bindings.sh netchan_bind.h netchan.pas netchan_lua.c}
PAS=${2:?usage: check-bindings.sh netchan_bind.h netchan.pas netchan_lua.c}
LUA=${3:?usage: check-bindings.sh netchan_bind.h netchan.pas netchan_lua.c}

# The shim's exported functions: an ncb_ name immediately before "(". A type
# name like "ncb_conn *" is followed by a "*", not a "(", so it is not caught.
decls=$(grep -oE 'ncb_[A-Za-z0-9_]+ *\(' "$HDR" | sed 's/ *(//' | sort -u)

# Every ncb_ token each binding names. The Pascal unit names each function in
# its declaration and again in its external clause; the Lua module names each
# in the C call that forwards to it. Either way the set is a superset of what
# the binding reaches, which is all this check needs.
pas=$(grep -oE 'ncb_[A-Za-z0-9_]+' "$PAS" | sort -u)
lua=$(grep -oE 'ncb_[A-Za-z0-9_]+' "$LUA" | sort -u)

miss_pas=""
miss_lua=""
for sym in $decls; do
    printf '%s\n' "$pas" | grep -qx "$sym" || miss_pas="$miss_pas $sym"
    printf '%s\n' "$lua" | grep -qx "$sym" || miss_lua="$miss_lua $sym"
done

rc=0
if [ -n "$miss_pas" ]; then
    echo "check-bindings: the Pascal unit ($PAS) does not cover:" >&2
    for sym in $miss_pas; do echo "  $sym" >&2; done
    rc=1
fi
if [ -n "$miss_lua" ]; then
    echo "check-bindings: the Lua module ($LUA) does not cover:" >&2
    for sym in $miss_lua; do echo "  $sym" >&2; done
    rc=1
fi

[ "$rc" -eq 0 ] || exit 1
echo "check-bindings: every shim function is reached from Lua and Pascal"
