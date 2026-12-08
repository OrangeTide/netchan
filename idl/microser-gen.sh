#!/bin/sh
# microser-gen.sh : compile a microser .idl into a language's structs and codecs
#
# Usage: microser-gen.sh [-l c|pascal] input.idl output_basename
#
# With -l c (the default) it writes output_basename.h and output_basename.c.
# With -l pascal it writes output_basename.pas, a unit of the same name as the
# file. The basename may carry a directory, which the generated include does
# not repeat: C includes its header by bare name, and the Pascal unit names
# only its runtime unit "microser", so a build that generates into its own
# directory compiles with that directory on the search path.
#
# The IDL:
#
#   enum Kind          # names for a discriminant, each a uint8
#       Ping = 1
#   end
#
#   message Hello      # a struct plus encode and decode functions
#       uint32 id = 1  # <type> <name> = <field number, 1 to 31>
#       string who = 2
#       case Kind kind = 3    # a tagged union, on a discriminant field
#           Ping:
#               uint16 seq = 4
#           end
#       end
#   end
#
# The compiler is two awk files: microser-parse.awk parses and validates the
# .idl into a model, and a per-language backend turns that model into source.
# POSIX awk concatenates multiple -f files into one program and runs their END
# blocks in order, so the parser's validation runs first and stops on error
# before a backend generates anything. This wrapper checks the arguments,
# picks the backend, and finds the awk beside itself.

set -e

lang=c
while [ $# -gt 0 ]; do
    case "$1" in
        -l) lang="$2"; shift 2 ;;
        -l*) lang="${1#-l}"; shift ;;
        --) shift; break ;;
        -*) echo "$0: unknown option $1" >&2; exit 1 ;;
        *) break ;;
    esac
done

INPUT="$1"
BASE="$2"

if [ -z "$INPUT" ] || [ -z "$BASE" ]; then
    echo "usage: $0 [-l c|pascal] input.idl output_basename" >&2
    exit 1
fi

case "$lang" in
    c)      backend=microser-gen-c.awk ;;
    pascal) backend=microser-gen-pascal.awk ;;
    *)      echo "$0: unknown language \"$lang\" (use c or pascal)" >&2; exit 1 ;;
esac

dir=$(dirname "$0")
# AWK selects the interpreter, so a build or a portability check can run this
# under a specific dialect (mawk, busybox awk). Any POSIX awk works; the
# default is whatever is named awk. Left unquoted so a two-word command such
# as "busybox awk" splits into the command and its argument.
# shellcheck disable=SC2086
exec ${AWK:-awk} -v base="$BASE" -f "$dir/microser-parse.awk" -f "$dir/$backend" "$INPUT"
