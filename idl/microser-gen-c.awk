# microser-gen-c.awk : the C backend for the microser IDL compiler.
#
# Runs after microser-parse.awk on the same awk command line (see
# microser-gen.sh). The parser builds the model and validates it; this file's
# END block turns it into C structs and codecs, writing base ".h" and
# base ".c". It uses the parser's is_bytes(), is_enum() and rw_suffix().

# Range comparisons like (sc >= "A" && sc <= "Z") are locale dependent. Some
# locales collate as aAbBcC..., which puts every lowercase letter inside that
# range and mangles "event" into "e_v_e_n_t". index() against an explicit set
# is collation independent, so use that instead.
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

function c_type(ty) {
    if (ty ~ /^u?int(8|16|32|64)$/) return ty "_t"
    if (is_bytes(ty)) return ""
    return to_snake(ty) "_t"
}

END {
    # The parser's END has already rejected a bad model or a missing base and
    # exited, so reaching here means the model is good and base is set.
    h = base ".h"
    c = base ".c"
    guard = toupper(base) "_H"
    gsub(/[^A-Z0-9_]/, "_", guard)

    # The .c includes its header by bare name, not by the path it was
    # written to.
    hbase = base
    sub(/.*\//, "", hbase)

    # ---- header ----
    printf "/* Generated from %s - do not edit */\n\n", FILENAME > h
    printf "#ifndef %s\n#define %s\n\n#include \"microser.h\"\n\n", guard, guard > h

    for (i = 1; i <= ne; i++) {
        sn = to_snake(en[i]); un = toupper(sn)
        printf "typedef uint8_t %s_t;\n", sn > h
        for (j = 1; j <= enc[i]; j++) {
            ename = toupper(to_snake(ee_name[i, j]))
            printf "#define %s_%s %d\n", un, ename, ee_val[i, j] > h
        }
        printf "\n" > h
    }

    for (i = 1; i <= nm; i++) {
        sn = to_snake(mn[i])
        printf "struct %s {\n", sn > h
        for (j = 1; j <= maf[i]; j++) {
            if (af_type[i, j] == "bytes") {
                printf "    const uint8_t *%s;\n", af_name[i, j] > h
                printf "    uint16_t %s_len;\n", af_name[i, j] > h
            } else if (af_type[i, j] == "string") {
                printf "    const char *%s;\n", af_name[i, j] > h
                printf "    uint16_t %s_len;\n", af_name[i, j] > h
            } else {
                printf "    %s %s;\n", c_type(af_type[i, j]), af_name[i, j] > h
            }
        }
        printf "};\n\n" > h
        printf "int %s_encode(const struct %s *msg, uint8_t *buf, int len);\n", sn, sn > h
        printf "int %s_decode(struct %s *msg, const uint8_t *buf, int len);\n\n", sn, sn > h
    }

    for (i = 1; i <= nd; i++) {
        dsn = to_snake(dn[i]); dun = toupper(dsn)
        printf "/* dispatch %s: <tag byte><message body> on one channel. */\n", dn[i] > h
        printf "#define %s_NONE 0\n", dun > h
        for (k = 1; k <= ndm[i]; k++) {
            msn = to_snake(dm_msg[i, k])
            printf "#define %s_%s %d\n", dun, toupper(msn), dm_tag[i, k] > h
        }
        printf "\n" > h
        printf "struct %s_msg {\n", dsn > h
        printf "    int type;    /* one of the %s_* tags, or %s_NONE */\n", dun, dun > h
        printf "    union {\n" > h
        for (k = 1; k <= ndm[i]; k++) {
            msn = to_snake(dm_msg[i, k])
            printf "        struct %s %s;\n", msn, msn > h
        }
        printf "    } u;\n" > h
        printf "};\n\n" > h
        for (k = 1; k <= ndm[i]; k++) {
            msn = to_snake(dm_msg[i, k])
            printf "int %s_encode_%s(uint8_t *buf, int len, const struct %s *msg);\n", dsn, msn, msn > h
        }
        printf "int %s_msg_type(const uint8_t *buf, int len);\n", dsn > h
        printf "int %s_decode(const uint8_t *buf, int len, struct %s_msg *out);\n\n", dsn, dsn > h
    }

    printf "#endif /* %s */\n", guard > h
    close(h)

    # ---- source ----
    printf "/* Generated from %s - do not edit */\n\n", FILENAME > c
    printf "#include \"%s\"\n", hbase ".h" > c
    printf "#include <string.h>\n\n" > c

    for (i = 1; i <= nm; i++) {
        sn = to_snake(mn[i])

        # encode
        printf "int %s_encode(const struct %s *msg, uint8_t *buf, int len)\n", sn, sn > c
        printf "{\n    int pos = 2;\n\n" > c

        for (j = 1; j <= mrf[i]; j++) {
            if (is_bytes(rf_type[i, j])) {
                printf "    pos = ms_write_tag_bytes(buf, pos, len, %d,\n", rf_tag[i, j] > c
                printf "        (const void *)msg->%s, msg->%s_len);\n", rf_name[i, j], rf_name[i, j] > c
            } else {
                printf "    pos = ms_write_tag_%s(buf, pos, len, %d, msg->%s);\n", \
                    rw_suffix(rf_type[i, j]), rf_tag[i, j], rf_name[i, j] > c
            }
            printf "    if (pos < 0) return MS_ERR;\n" > c
        }

        if (mcase[i]) {
            printf "    pos = ms_write_tag_%s(buf, pos, len, %d, msg->%s);\n", \
                rw_suffix(mdt[i]), mdtag[i], mdn[i] > c
            printf "    if (pos < 0) return MS_ERR;\n" > c
            printf "    switch (msg->%s) {\n", mdn[i] > c
            for (vi = 1; vi <= mnv[i]; vi++) {
                printf "    case %d: /* %s */\n", vv[i, vi], vlabel[i, vi] > c
                for (vfi = 1; vfi <= vnf[i, vi]; vfi++) {
                    if (is_bytes(vf_type[i, vi, vfi])) {
                        printf "        pos = ms_write_tag_bytes(buf, pos, len, %d,\n", vf_tag[i, vi, vfi] > c
                        printf "            (const void *)msg->%s, msg->%s_len);\n", vf_name[i, vi, vfi], vf_name[i, vi, vfi] > c
                    } else {
                        printf "        pos = ms_write_tag_%s(buf, pos, len, %d, msg->%s);\n", \
                            rw_suffix(vf_type[i, vi, vfi]), vf_tag[i, vi, vfi], vf_name[i, vi, vfi] > c
                    }
                    printf "        if (pos < 0) return MS_ERR;\n" > c
                }
                printf "        break;\n" > c
            }
            printf "    }\n" > c
        }

        printf "\n    buf[0] = (uint8_t)((pos - 2) & 0xff);\n" > c
        printf "    buf[1] = (uint8_t)(((pos - 2) >> 8) & 0xff);\n" > c
        printf "    return pos;\n}\n\n" > c

        # decode
        printf "int %s_decode(struct %s *msg, const uint8_t *buf, int len)\n", sn, sn > c
        printf "{\n    int end, pos = 2;\n\n" > c
        printf "    if (len < 2) return MS_ERR;\n" > c
        printf "    end = (int)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8)) + 2;\n" > c
        printf "    if (end > len) return MS_ERR;\n" > c
        printf "    memset(msg, 0, sizeof(*msg));\n\n" > c
        printf "    while (pos < end) {\n" > c
        printf "        uint8_t tag = buf[pos++];\n" > c
        printf "        switch (tag >> 3) {\n" > c

        for (j = 1; j <= maf[i]; j++) {
            printf "        case %d:\n", af_tag[i, j] > c
            if (af_type[i, j] == "string") {
                printf "            {\n" > c
                printf "                const uint8_t *_tmp = 0;\n" > c
                printf "                pos = ms_read_bytes(buf, pos, end,\n" > c
                printf "                    &_tmp, 65535, &msg->%s_len);\n", af_name[i, j] > c
                printf "                msg->%s = (const char *)_tmp;\n", af_name[i, j] > c
                printf "            }\n" > c
            } else if (af_type[i, j] == "bytes") {
                printf "            pos = ms_read_bytes(buf, pos, end,\n" > c
                printf "                &msg->%s, 65535, &msg->%s_len);\n", af_name[i, j], af_name[i, j] > c
            } else {
                printf "            pos = ms_read_%s(buf, pos, end, &msg->%s);\n", \
                    rw_suffix(af_type[i, j]), af_name[i, j] > c
            }
            printf "            break;\n" > c
        }

        printf "        default:\n" > c
        printf "            pos = ms_skip(buf, pos, end, tag & 7);\n" > c
        printf "            break;\n" > c
        printf "        }\n" > c
        printf "        if (pos < 0) return MS_ERR;\n" > c
        printf "    }\n" > c
        printf "    return end;\n}\n\n" > c
    }

    for (i = 1; i <= nd; i++) {
        dsn = to_snake(dn[i]); dun = toupper(dsn)

        # encode helper per message: tag byte, then the microser body
        for (k = 1; k <= ndm[i]; k++) {
            msn = to_snake(dm_msg[i, k])
            printf "int %s_encode_%s(uint8_t *buf, int len, const struct %s *msg)\n", dsn, msn, msn > c
            printf "{\n    int n;\n\n" > c
            printf "    if (len < 1) return MS_ERR;\n" > c
            printf "    buf[0] = %s_%s;\n", dun, toupper(msn) > c
            printf "    n = %s_encode(msg, buf + 1, len - 1);\n", msn > c
            printf "    if (n < 0) return MS_ERR;\n" > c
            printf "    return n + 1;\n}\n\n" > c
        }

        # the tag alone, for a caller that decodes into its own struct
        printf "int %s_msg_type(const uint8_t *buf, int len)\n", dsn > c
        printf "{\n    if (len < 1) return MS_ERR;\n    return buf[0];\n}\n\n" > c

        # decode: read the tag, fill the union, or skip an unknown message
        printf "int %s_decode(const uint8_t *buf, int len, struct %s_msg *out)\n", dsn, dsn > c
        printf "{\n    int n;\n\n" > c
        printf "    if (len < 1) return MS_ERR;\n" > c
        printf "    out->type = buf[0];\n" > c
        printf "    switch (buf[0]) {\n" > c
        for (k = 1; k <= ndm[i]; k++) {
            msn = to_snake(dm_msg[i, k])
            printf "    case %s_%s:\n", dun, toupper(msn) > c
            printf "        n = %s_decode(&out->u.%s, buf + 1, len - 1);\n", msn, msn > c
            printf "        break;\n" > c
        }
        printf "    default:\n" > c
        printf "        /* An unknown message still carries its own length\n" > c
        printf "         * prefix, so step over it the way microser steps over\n" > c
        printf "         * an unknown field. */\n" > c
        printf "        out->type = %s_NONE;\n", dun > c
        printf "        if (len < 3) return MS_ERR;\n" > c
        printf "        n = (int)((uint16_t)buf[1] | ((uint16_t)buf[2] << 8)) + 2;\n" > c
        printf "        if (n + 1 > len) return MS_ERR;\n" > c
        printf "        break;\n" > c
        printf "    }\n" > c
        printf "    if (n < 0) return MS_ERR;\n" > c
        printf "    return n + 1;\n}\n\n" > c
    }

    close(c)
}
