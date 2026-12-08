/* h_ws_frame.c : WebSocket frame build/parse findings (transport H-021, H-022).
 *
 * Build 32-bit to exercise H-021 (a size_t shift of up to 56 bits is undefined
 * on a 32-bit size_t, and the capacity add can wrap):
 *   cc -m32 -g -fsanitize=address,undefined -I transport \
 *      HARDEN/harness/h_ws_frame.c transport/nc_ws.c -o h_ws_frame32
 * The 64-bit build still runs the H-022 checks, but only the 32-bit build
 * discriminates H-021.
 *
 *   H-021  a 70000-byte frame emits the correct 8 length bytes, and a payload
 *          that would wrap hdr+payload_len is refused.
 *   H-022  the parser rejects an unmasked client frame, a reserved bit, an
 *          over-long control frame, and a wrong-masked frame for the role.
 */
#include "nc_ws.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails;

static void
check(int ok, const char *what)
{
    if (!ok) { printf("FAIL: %s\n", what); fails++; }
}

static void
check_h021(void)
{
    size_t n = 70000;                 /* 0x11170, needs the 8-byte length form */
    uint8_t *src = calloc(1, n);
    uint8_t *out = calloc(1, n + 16);
    size_t fl;
    static const uint8_t want[8] = { 0, 0, 0, 0, 0, 0x01, 0x11, 0x70 };

    if (!src || !out) { printf("alloc failed\n"); fails++; return; }
    fl = nc_ws_frame_build(out, n + 16, NC_WS_BINARY, src, n, NULL);
    check(fl == n + 10, "H-021 build returned the wrong length");
    check((out[1] & 0x7f) == 127, "H-021 did not use the 8-byte length form");
    check(memcmp(out + 2, want, 8) == 0, "H-021 wrong 8-byte length bytes");

    /* A payload that would wrap hdr + payload_len must be refused. */
    check(nc_ws_frame_build(out, 64, NC_WS_BINARY, src, (size_t)-1, NULL) == 0,
          "H-021 did not refuse a wrapping payload length");
    free(src);
    free(out);
}

static void
check_h022(void)
{
    uint8_t frame[256], scratch[256];
    uint8_t mask4[4] = { 0x11, 0x22, 0x33, 0x44 };
    struct nc_ws_frame f;
    size_t fl;

    /* unmasked client frame parsed as a server: must be rejected */
    fl = nc_ws_frame_build(frame, sizeof(frame), NC_WS_BINARY, "hello", 5, NULL);
    check(nc_ws_frame_parse(frame, fl, &f, NC_WS_SERVER) == -1L,
          "H-022 accepted an unmasked client frame");

    /* reserved bit set */
    memcpy(scratch, frame, fl);
    scratch[0] |= 0x40;            /* RSV1 */
    check(nc_ws_frame_parse(scratch, fl, &f, 0) == -1L,
          "H-022 accepted a reserved bit");

    /* control frame (ping) with a 126-length field: illegal */
    scratch[0] = 0x89;            /* FIN + ping */
    scratch[1] = 126;            /* extended length on a control frame */
    check(nc_ws_frame_parse(scratch, 4, &f, 0) == -1L,
          "H-022 accepted an over-long control frame");

    /* masked server frame parsed as a client: must be rejected */
    fl = nc_ws_frame_build(frame, sizeof(frame), NC_WS_BINARY, "hi", 2, mask4);
    check(nc_ws_frame_parse(frame, fl, &f, 0) == -1L,
          "H-022 accepted a masked frame on the client side");

    /* positive control: a proper masked client frame parses as a server */
    check(nc_ws_frame_parse(frame, fl, &f, NC_WS_SERVER) == (long)fl,
          "H-022 rejected a valid masked client frame");
    check(f.opcode == NC_WS_BINARY && f.payload_len == 2,
          "H-022 mis-parsed a valid frame");
}

int
main(void)
{
    check_h021();
    check_h022();
    if (fails == 0) { printf("survived\n"); return 0; }
    printf("%d check(s) failed\n", fails);
    return 1;
}
