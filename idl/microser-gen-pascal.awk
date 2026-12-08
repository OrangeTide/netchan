# microser-gen-pascal.awk : the Free Pascal backend for the microser IDL.
#
# Runs after microser-parse.awk on the same awk command line (see
# microser-gen.sh). The parser builds the model and validates it; this file's
# END block turns it into a Free Pascal unit, writing base ".pas". The unit is
# named after the file's basename and uses the microser runtime unit. It uses
# the parser's is_bytes(), is_enum() and rw_suffix().
#
# The wire format is the one microser.h and microser.pas share, so a message
# this unit encodes a C peer decodes and the reverse. To keep the two readable
# side by side, the generated enum and dispatch constants carry the same names
# the C header emits (KIND_PING, PROTO_EVENT), and record fields keep the names
# the .idl gave them, a bytes or string field "x" becoming "x" plus "x_len".

# Snake case, used only to build the shared constant names. Locale-independent:
# see the note in microser-gen-c.awk.
function to_snake(s,    r, si, sc) {
    r = ""
    for (si = 1; si <= length(s); si++) {
        sc = substr(s, si, 1)
        if (index("ABCDEFGHIJKLMNOPQRSTUVWXYZ", sc) > 0) {
            if (si > 1) r = r "_"
            r = r tolower(sc)
        } else {
            r = r sc
        }
    }
    return r
}

# The shared C-style constant name for an enum value or a dispatch entry:
# upper snake of the owner, then upper snake of the member.
function const_name(owner, member) {
    return toupper(to_snake(owner)) "_" toupper(to_snake(member))
}

# PascalCase an identifier: capitalise the first letter of each underscore
# separated word and drop the underscores. A name already in PascalCase, as
# the examples write message names, passes through unchanged.
function to_pascal(s,    n, parts, out, i, w) {
    n = split(s, parts, "_")
    out = ""
    for (i = 1; i <= n; i++) {
        w = parts[i]
        if (w != "")
            out = out toupper(substr(w, 1, 1)) substr(w, 2)
    }
    return out
}

# The Pascal type for an IDL scalar or enum. bytes and string are not scalars
# and are handled where records are emitted, so they return "" here.
function pascal_type(ty) {
    if (ty == "uint8")  return "Byte"
    if (ty == "int8")   return "ShortInt"
    if (ty == "uint16") return "Word"
    if (ty == "int16")  return "SmallInt"
    if (ty == "uint32") return "LongWord"
    if (ty == "int32")  return "LongInt"
    if (ty == "uint64") return "QWord"
    if (ty == "int64")  return "Int64"
    if (is_enum(ty))    return "T" to_pascal(ty)
    return ""
}

# One "pos := MsWrite...; if pos < 0 then exit(MS_ERR);" pair, indented by ind.
function emit_write(ty, tag, name, ind) {
    if (is_bytes(ty))
        printf "%spos := MsWriteTagBytes(buf, pos, len, %d, msg.%s, msg.%s_len);\n", \
            ind, tag, name, name > o
    else
        printf "%spos := MsWriteTag%s(buf, pos, len, %d, msg.%s);\n", \
            ind, toupper(substr(rw_suffix(ty), 1, 1)) substr(rw_suffix(ty), 2), \
            tag, name > o
    printf "%sif pos < 0 then exit(MS_ERR);\n", ind > o
}

END {
    # The parser's END has already rejected a bad model or a missing base and
    # exited, so reaching here means the model is good and base is set.
    o = base ".pas"
    unit = base
    sub(/.*\//, "", unit)

    printf "{ Generated from %s - do not edit }\n\n", FILENAME > o
    printf "{$mode objfpc}{$H+}\n{$pointermath on}\n\n" > o
    printf "unit %s;\n\n", unit > o
    printf "interface\n\n" > o
    printf "uses\n  microser;\n\n" > o

    # ---- enums: a Byte type alias and the shared value constants ----
    for (i = 1; i <= ne; i++) {
        printf "type\n  T%s = Byte;\n", to_pascal(en[i]) > o
        printf "const\n" > o
        for (j = 1; j <= enc[i]; j++)
            printf "  %s = %d;\n", const_name(en[i], ee_name[i, j]), ee_val[i, j] > o
        printf "\n" > o
    }

    # ---- message records and codec declarations ----
    for (i = 1; i <= nm; i++) {
        tn = "T" to_pascal(mn[i])
        pfx = to_pascal(mn[i])
        printf "type\n  %s = record\n", tn > o
        for (j = 1; j <= maf[i]; j++) {
            if (is_bytes(af_type[i, j])) {
                printf "    %s: PByte;\n", af_name[i, j] > o
                printf "    %s_len: Word;\n", af_name[i, j] > o
            } else {
                printf "    %s: %s;\n", af_name[i, j], pascal_type(af_type[i, j]) > o
            }
        }
        printf "  end;\n\n" > o
        printf "function %sEncode(const msg: %s; buf: PByte; len: LongInt): LongInt;\n", pfx, tn > o
        printf "function %sDecode(out msg: %s; buf: PByte; len: LongInt): LongInt;\n\n", pfx, tn > o
    }

    # ---- dispatch: tag constants, a tagged-union record, codec declarations ----
    for (i = 1; i <= nd; i++) {
        dpfx = to_pascal(dn[i])
        printf "{ dispatch %s: <tag byte><message body> on one channel. }\n", dn[i] > o
        printf "const\n  %s_NONE = 0;\n", toupper(to_snake(dn[i])) > o
        for (k = 1; k <= ndm[i]; k++)
            printf "  %s = %d;\n", const_name(dn[i], dm_msg[i, k]), dm_tag[i, k] > o
        printf "\n" > o
        printf "type\n  T%sMsg = record\n", dpfx > o
        printf "    MsgType: LongInt;   { one of the %s_* tags, or %s_NONE }\n", \
            toupper(to_snake(dn[i])), toupper(to_snake(dn[i])) > o
        printf "    case Byte of\n" > o
        for (k = 1; k <= ndm[i]; k++)
            printf "      %d: (%s: T%s);\n", k - 1, to_pascal(dm_msg[i, k]), to_pascal(dm_msg[i, k]) > o
        printf "  end;\n\n" > o
        for (k = 1; k <= ndm[i]; k++) {
            mpfx = to_pascal(dm_msg[i, k])
            printf "function %sEncode%s(buf: PByte; len: LongInt; const msg: T%s): LongInt;\n", \
                dpfx, mpfx, mpfx > o
        }
        printf "function %sMsgType(buf: PByte; len: LongInt): LongInt;\n", dpfx > o
        printf "function %sDecode(buf: PByte; len: LongInt; out outMsg: T%sMsg): LongInt;\n\n", \
            dpfx, dpfx > o
    }

    printf "implementation\n\n" > o

    # ---- message codecs ----
    for (i = 1; i <= nm; i++) {
        tn = "T" to_pascal(mn[i])
        pfx = to_pascal(mn[i])

        # encode
        printf "function %sEncode(const msg: %s; buf: PByte; len: LongInt): LongInt;\n", pfx, tn > o
        printf "var\n  pos: LongInt;\nbegin\n  pos := 2;\n" > o
        for (j = 1; j <= mrf[i]; j++)
            emit_write(rf_type[i, j], rf_tag[i, j], rf_name[i, j], "  ")
        if (mcase[i]) {
            emit_write(mdt[i], mdtag[i], mdn[i], "  ")
            printf "  case msg.%s of\n", mdn[i] > o
            for (vi = 1; vi <= mnv[i]; vi++) {
                printf "  %d: begin { %s }\n", vv[i, vi], vlabel[i, vi] > o
                for (vfi = 1; vfi <= vnf[i, vi]; vfi++)
                    emit_write(vf_type[i, vi, vfi], vf_tag[i, vi, vfi], vf_name[i, vi, vfi], "       ")
                printf "     end;\n" > o
            }
            printf "  end;\n" > o
        }
        printf "  buf[0] := Byte((pos - 2) and $ff);\n" > o
        printf "  buf[1] := Byte(((pos - 2) shr 8) and $ff);\n" > o
        printf "  Result := pos;\nend;\n\n" > o

        # decode
        printf "function %sDecode(out msg: %s; buf: PByte; len: LongInt): LongInt;\n", pfx, tn > o
        printf "var\n  bufEnd, pos: LongInt;\n  tag: Byte;\nbegin\n" > o
        printf "  pos := 2;\n" > o
        printf "  if len < 2 then exit(MS_ERR);\n" > o
        printf "  bufEnd := LongInt(Word(buf[0]) or (Word(buf[1]) shl 8)) + 2;\n" > o
        printf "  if bufEnd > len then exit(MS_ERR);\n" > o
        printf "  FillChar(msg, SizeOf(msg), 0);\n" > o
        printf "  while pos < bufEnd do begin\n" > o
        printf "    tag := buf[pos];\n    Inc(pos);\n" > o
        printf "    case (tag shr 3) of\n" > o
        for (j = 1; j <= maf[i]; j++) {
            if (is_bytes(af_type[i, j]))
                printf "    %d: pos := MsReadBytes(buf, pos, bufEnd, msg.%s, 65535, msg.%s_len);\n", \
                    af_tag[i, j], af_name[i, j], af_name[i, j] > o
            else
                printf "    %d: pos := MsRead%s(buf, pos, bufEnd, msg.%s);\n", \
                    af_tag[i, j], \
                    toupper(substr(rw_suffix(af_type[i, j]), 1, 1)) substr(rw_suffix(af_type[i, j]), 2), \
                    af_name[i, j] > o
        }
        printf "    else\n" > o
        printf "      pos := MsSkip(buf, pos, bufEnd, tag and 7);\n" > o
        printf "    end;\n" > o
        printf "    if pos < 0 then exit(MS_ERR);\n" > o
        printf "  end;\n" > o
        printf "  Result := bufEnd;\nend;\n\n" > o
    }

    # ---- dispatch codecs ----
    for (i = 1; i <= nd; i++) {
        dpfx = to_pascal(dn[i])
        dcon = toupper(to_snake(dn[i]))

        for (k = 1; k <= ndm[i]; k++) {
            mpfx = to_pascal(dm_msg[i, k])
            printf "function %sEncode%s(buf: PByte; len: LongInt; const msg: T%s): LongInt;\n", \
                dpfx, mpfx, mpfx > o
            printf "var\n  n: LongInt;\nbegin\n" > o
            printf "  if len < 1 then exit(MS_ERR);\n" > o
            printf "  buf[0] := %s;\n", const_name(dn[i], dm_msg[i, k]) > o
            printf "  n := %sEncode(msg, buf + 1, len - 1);\n", mpfx > o
            printf "  if n < 0 then exit(MS_ERR);\n" > o
            printf "  Result := n + 1;\nend;\n\n" > o
        }

        printf "function %sMsgType(buf: PByte; len: LongInt): LongInt;\n", dpfx > o
        printf "begin\n  if len < 1 then exit(MS_ERR);\n  Result := buf[0];\nend;\n\n" > o

        printf "function %sDecode(buf: PByte; len: LongInt; out outMsg: T%sMsg): LongInt;\n", dpfx, dpfx > o
        printf "var\n  n: LongInt;\nbegin\n" > o
        printf "  if len < 1 then exit(MS_ERR);\n" > o
        printf "  outMsg.MsgType := buf[0];\n" > o
        printf "  case buf[0] of\n" > o
        for (k = 1; k <= ndm[i]; k++) {
            mpfx = to_pascal(dm_msg[i, k])
            printf "  %s: n := %sDecode(outMsg.%s, buf + 1, len - 1);\n", \
                const_name(dn[i], dm_msg[i, k]), mpfx, mpfx > o
        }
        printf "  else\n" > o
        printf "    begin\n" > o
        printf "      { An unknown message still carries its own length prefix,\n" > o
        printf "        so step over it the way microser steps over an unknown field. }\n" > o
        printf "      outMsg.MsgType := %s_NONE;\n", dcon > o
        printf "      if len < 3 then exit(MS_ERR);\n" > o
        printf "      n := LongInt(Word(buf[1]) or (Word(buf[2]) shl 8)) + 2;\n" > o
        printf "      if n + 1 > len then exit(MS_ERR);\n" > o
        printf "    end;\n" > o
        printf "  end;\n" > o
        printf "  if n < 0 then exit(MS_ERR);\n" > o
        printf "  Result := n + 1;\nend;\n\n" > o
    }

    printf "end.\n" > o
    close(o)
}
