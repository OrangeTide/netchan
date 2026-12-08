#!/bin/sh
# microser_pascal.sh : prove the C and Pascal microser codecs agree on the wire.
#
# The microser IDL compiles one .idl to both C and Pascal. This script checks
# that the two results are interchangeable:
#
#   1. It generates C and Pascal codecs from microser_proto.idl.
#   2. It builds microser_golden (C and Pascal), which encode an identical set
#      of messages and print the frames as hex, and diffs their output. Equal
#      output means the two codecs produce identical bytes for identical values.
#   3. It builds and runs microser_pascal_test, the Pascal round-trip and edge
#      suite, the twin of microser_test.c.
#
# All of that runs on the host. When an ARM32 toolchain is configured it also
# cross-builds each program for arm-linux, runs it under qemu, and folds those
# outputs into the same diff, so the format is shown to be independent of both
# language and CPU.
#
# Configuration, all through the environment so nothing machine specific is
# baked in:
#
#   FPC        Free Pascal compiler              (default: fpc)
#   CC         host C compiler                   (default: cc)
#   QEMU_ARM   qemu user-mode arm runner. Set it to turn on ARM32 testing.
#   CC_ARM     arm32 C cross compiler            (default: arm-linux-gnueabihf-gcc)
#   FPC_ARM    "1" to also cross-build the Pascal side for arm with $FPC
#              -Parm -Tlinux. Needs an FPC that has the arm-linux RTL.
#
# Exit status is 0 only if every build, every run, and every diff succeeds.

set -e

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
idl="$root/idl"

FPC=${FPC:-fpc}
CC=${CC:-cc}
CC_ARM=${CC_ARM:-arm-linux-gnueabihf-gcc}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

echo "microser C/Pascal wire-compatibility check"
echo "  work dir: $work"

# --- 1. generate both languages from the one .idl ---
"$idl/microser-gen.sh" -l c      "$here/microser_proto.idl" "$work/microser_proto"
"$idl/microser-gen.sh" -l pascal "$here/microser_proto.idl" "$work/proto"
cp "$idl/microser.h" "$idl/microser.pas" "$work/"
cp "$here/microser_golden.c" "$here/microser_golden.pas" "$here/microser_pascal_test.pas" "$work/"

cd "$work"

fail=0
goldens=""

run_golden() {
    # run_golden <label> <command...> ; appends its output file to $goldens
    label=$1
    shift
    if "$@" > "golden_$label.txt" 2>"golden_$label.err"; then
        echo "  [ok]   golden $label"
        goldens="$goldens golden_$label.txt"
    else
        echo "  [FAIL] golden $label did not run"
        sed 's/^/         /' "golden_$label.err" || true
        fail=1
    fi
}

run_suite() {
    # run_suite <label> <command...>
    label=$1
    shift
    if "$@" > "suite_$label.txt" 2>&1; then
        echo "  [ok]   round-trip suite $label"
    else
        echo "  [FAIL] round-trip suite $label"
        sed 's/^/         /' "suite_$label.txt" || true
        fail=1
    fi
}

# --- 2. host builds ---
echo "building for the host"
$CC -I. -std=c11 -O2 microser_golden.c microser_proto.c -o golden_c_host
$FPC -Fu. -FE. microser_golden.pas >/dev/null
mv microser_golden golden_pas_host
$FPC -Fu. -FE. microser_pascal_test.pas >/dev/null
mv microser_pascal_test suite_pas_host

echo "running on the host"
run_golden c_host   ./golden_c_host
run_golden pas_host ./golden_pas_host
run_suite  pas_host ./suite_pas_host

# --- 3. arm32 builds, only when a qemu runner is configured ---
if [ -n "$QEMU_ARM" ]; then
    echo "building for arm32 (cross)"
    $CC_ARM -I. -std=c11 -O2 -static microser_golden.c microser_proto.c -o golden_c_arm
    run_golden c_arm $QEMU_ARM ./golden_c_arm

    if [ "$FPC_ARM" = 1 ]; then
        $FPC -Parm -Tlinux -Fu. -FE. microser_golden.pas >/dev/null
        mv microser_golden golden_pas_arm
        $FPC -Parm -Tlinux -Fu. -FE. microser_pascal_test.pas >/dev/null
        mv microser_pascal_test suite_pas_arm
        run_golden pas_arm $QEMU_ARM ./golden_pas_arm
        run_suite  pas_arm $QEMU_ARM ./suite_pas_arm
    else
        echo "  [skip] Pascal arm32 (set FPC_ARM=1 with an arm-capable FPC)"
    fi
else
    echo "  [skip] arm32 (set QEMU_ARM to a qemu-arm runner to enable)"
fi

# --- 4. every golden output must be byte-identical ---
echo "comparing golden vectors"
set -- $goldens
first=$1
for g in $goldens; do
    if ! diff -q "$first" "$g" >/dev/null; then
        echo "  [FAIL] $g differs from $first:"
        diff "$first" "$g" | sed 's/^/         /'
        fail=1
    fi
done
if [ "$fail" = 0 ]; then
    n=$#
    echo "  [ok]   all $n golden vector sets identical"
    echo
    echo "canonical frames:"
    sed 's/^/  /' "$first"
fi

echo
if [ "$fail" = 0 ]; then
    echo "PASS: C and Pascal microser codecs are wire-compatible"
else
    echo "FAIL: see messages above"
fi
exit $fail
