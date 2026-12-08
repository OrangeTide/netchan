# microser-parse.awk : the microser IDL parser and validator, shared by every
# backend.
#
# This file reads a .idl into a set of arrays and checks it, but emits no code.
# A backend file supplies a second END block that turns those arrays into a
# language. The two are combined on one awk command line:
#
#   awk -v base=<output> -f microser-parse.awk -f microser-gen-<lang>.awk <in>
#
# POSIX awk concatenates multiple -f files into one program, and runs multiple
# END blocks in the order their files were given. This file is first, so its
# END validates and stops on error before any backend END generates output.
# microser-gen.sh assembles that command line; see it for the language flag.
#
# Parse-check this file together with a backend:
#   awk -f microser-parse.awk -f microser-gen-c.awk /dev/null
# and lint with `gawk --lint`.

function is_bytes(ty) {
    return (ty == "bytes" || ty == "string")
}

function is_enum(ty,    ei) {
    for (ei = 1; ei <= ne; ei++)
        if (ty == en[ei]) return 1
    return 0
}

# The read/write helper suffix for a type. An enum is a uint8, which is what
# the typedef the header emits for it says too. Both backends name their wire
# helpers with this suffix, so it lives here rather than in either one.
function rw_suffix(ty) {
    if (ty == "uint8")  return "u8"
    if (ty == "int8")   return "i8"
    if (ty == "uint16") return "u16"
    if (ty == "int16")  return "i16"
    if (ty == "uint32") return "u32"
    if (ty == "int32")  return "i32"
    if (ty == "uint64") return "u64"
    if (ty == "int64")  return "i64"
    if (is_enum(ty))    return "u8"
    return ""
}

function fail(msg) {
    printf "%s: %s\n", FILENAME, msg > "/dev/stderr"
    errors++
}

# Declare the running counts so every later reference is to a variable this
# program has set. The base check lives in END, not here: an exit in BEGIN
# still runs END, which would generate empty files, so the guard has to be
# where a failed check can stop before any output.
BEGIN {
    nm = 0; ne = 0; nd = 0; errors = 0
    state = ""
}

# strip comments and whitespace
{
    sub(/#.*/, "")
    gsub(/^[ \t]+|[ \t]+$/, "")
    if ($0 == "") next
    # Put exactly one space on each side of "=" so a field written "id=1" or
    # "id =1" splits into the same fields as "id = 1". The positional parse
    # below reads the field number from $4 (and $5 for a case line), so the
    # "=" has to stand as its own field. Enum lines already tolerate any
    # spacing through their own split; this makes field lines match. The only
    # "=" in the grammar is a field or enum assignment, so this is safe.
    gsub(/[ \t]*=[ \t]*/, " = ")
}

# --- enum ---
$1 == "enum" {
    ne++
    en[ne] = $2
    enc[ne] = 0
    state = "enum"
    next
}
state == "enum" && $1 == "end" { state = ""; next }
state == "enum" {
    split($0, p, /[ \t]*=[ \t]*/)
    enc[ne]++
    j = enc[ne]
    ee_name[ne, j] = p[1]
    ee_val[ne, j] = p[2] + 0
    enum_lookup[p[1]] = p[2] + 0
    next
}

# --- message ---
$1 == "message" {
    nm++
    mn[nm] = $2
    mrf[nm] = 0
    maf[nm] = 0
    mcase[nm] = 0
    state = "msg"
    next
}
state == "msg" && $1 == "end" { state = ""; next }

# case block start
state == "msg" && $1 == "case" {
    mcase[nm] = 1
    mdt[nm] = $2; mdn[nm] = $3; mdtag[nm] = $5 + 0
    mnv[nm] = 0
    # add discriminant to all-fields list
    maf[nm]++; j = maf[nm]
    af_type[nm, j] = $2; af_name[nm, j] = $3; af_tag[nm, j] = $5 + 0
    state = "case"
    next
}

# regular field
state == "msg" {
    mrf[nm]++; j = mrf[nm]
    rf_type[nm, j] = $1; rf_name[nm, j] = $2; rf_tag[nm, j] = $4 + 0
    maf[nm]++; k = maf[nm]
    af_type[nm, k] = $1; af_name[nm, k] = $2; af_tag[nm, k] = $4 + 0
    next
}

# --- case variants ---
state == "case" && $1 == "end" { state = "msg"; next }

# variant label
(state == "case" || state == "var") && $0 ~ /:$/ {
    label = $1; sub(/:$/, "", label)
    mnv[nm]++; vi = mnv[nm]
    # A bare number is a legitimate label. A name is only legitimate if some
    # enum declared it: awk would otherwise turn the typo into 0, and several
    # such labels in one message would collide on "case 0:" in the generated
    # C. Record the failure and let END report it against the .idl.
    if (label in enum_lookup)
        vv[nm, vi] = enum_lookup[label]
    else if (label ~ /^-?[0-9]+$/)
        vv[nm, vi] = label + 0
    else {
        vv[nm, vi] = 0
        vunknown[nm, vi] = 1
    }
    vlabel[nm, vi] = label
    vnf[nm, vi] = 0
    state = "var"
    next
}

state == "var" && $1 == "end" { state = "msg"; next }

# variant field
#
# Every variant field becomes its own struct member and its own decode case.
# The struct is flat, not a union of per-variant structs, so two variants
# cannot share a field number: the shared member would take one name and type,
# and a second variant would encode a member that does not exist. The
# tag-uniqueness check in END enforces that. A message that sets only the
# fields of the active variant still decodes cleanly, since the rest stay zero.
state == "var" {
    vnf[nm, vi]++; vfi = vnf[nm, vi]
    vf_type[nm, vi, vfi] = $1
    vf_name[nm, vi, vfi] = $2
    vf_tag[nm, vi, vfi] = $4 + 0
    maf[nm]++; k = maf[nm]
    af_type[nm, k] = $1; af_name[nm, k] = $2; af_tag[nm, k] = $4 + 0
    next
}

# --- dispatch: a set of messages multiplexed on a leading tag byte ---
# Each line inside the block is "<tag> <MessageName>". A backend emits a
# tagged-union type, a per-message encode helper that prefixes the tag, and
# a decode entry point that reads the tag and fills the union.
$1 == "dispatch" {
    nd++
    dn[nd] = $2
    ndm[nd] = 0
    state = "dispatch"
    next
}
state == "dispatch" && $1 == "end" { state = ""; next }
state == "dispatch" {
    ndm[nd]++
    k = ndm[nd]
    dm_tag[nd, k] = $1 + 0
    dm_msg[nd, k] = $2
    next
}

# --- validation ---
# This END runs before any backend END. It checks the parsed model and stops
# on error or a missing output base, so a backend never generates from a
# rejected .idl or with nowhere to write.
END {
    if (base == "") {
        print "microser-parse.awk: no output base (pass -v base=...)" > "/dev/stderr"
        close("/dev/stderr")
        exit 1
    }

    for (i = 1; i <= nm; i++) {
        for (j = 1; j <= maf[i]; j++) {
            t = af_type[i, j]
            if (!is_bytes(t) && rw_suffix(t) == "")
                fail(sprintf("message %s: field \"%s\" has unknown type \"%s\"",
                     mn[i], af_name[i, j], t))
            if (af_tag[i, j] < 1 || af_tag[i, j] > 31)
                fail(sprintf("message %s: field \"%s\" has number %d, " \
                     "outside 1 to 31", mn[i], af_name[i, j], af_tag[i, j]))
        }
        # af[] holds every field of the message: the plain fields, the
        # discriminant, and every variant field. It is exactly what becomes
        # the struct members and the decode switch, so every field number must
        # be unique across the whole message, variants included. A duplicate
        # would be a repeated struct member or a duplicate case label in the
        # generated code. Reject it here with a clean message.
        for (j = 1; j <= maf[i]; j++) {
            for (k = j + 1; k <= maf[i]; k++) {
                if (af_tag[i, j] == af_tag[i, k])
                    fail(sprintf("message %s: \"%s\" and \"%s\" share field " \
                         "number %d", mn[i], af_name[i, j], af_name[i, k],
                         af_tag[i, j]))
            }
        }
        # The variant labels become the case labels of the discriminant
        # switch, so they answer to the same rule the field numbers do: each
        # one has to mean something, and no two may mean the same thing.
        for (j = 1; j <= mnv[i]; j++) {
            if ((i, j) in vunknown)
                fail(sprintf("message %s: variant label \"%s\" is neither a " \
                     "number nor a value of any declared enum",
                     mn[i], vlabel[i, j]))
            for (k = j + 1; k <= mnv[i]; k++) {
                if (!((i, j) in vunknown) && !((i, k) in vunknown) &&
                    vv[i, j] == vv[i, k])
                    fail(sprintf("message %s: variants \"%s\" and \"%s\" are " \
                         "both %d", mn[i], vlabel[i, j], vlabel[i, k],
                         vv[i, j]))
            }
        }
    }
    for (di = 1; di <= nd; di++) {
        for (dk = 1; dk <= ndm[di]; dk++) {
            found = 0
            for (mi = 1; mi <= nm; mi++)
                if (mn[mi] == dm_msg[di, dk]) found = 1
            if (!found)
                fail(sprintf("dispatch %s: no message named \"%s\"",
                     dn[di], dm_msg[di, dk]))
            # Tag 0 is reserved for an unrecognised message, and a tag is one
            # byte on the wire.
            if (dm_tag[di, dk] < 1 || dm_tag[di, dk] > 255)
                fail(sprintf("dispatch %s: \"%s\" has tag %d, outside 1 to 255",
                     dn[di], dm_msg[di, dk], dm_tag[di, dk]))
            for (dk2 = dk + 1; dk2 <= ndm[di]; dk2++)
                if (dm_tag[di, dk] == dm_tag[di, dk2])
                    fail(sprintf("dispatch %s: \"%s\" and \"%s\" share tag %d",
                         dn[di], dm_msg[di, dk], dm_msg[di, dk2],
                         dm_tag[di, dk]))
        }
    }
    if (errors > 0) {
        close("/dev/stderr")
        exit 1
    }
}
