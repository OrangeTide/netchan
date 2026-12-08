/* h_ws_len.c : reproduce the WebSocket 64-bit length overflow (crypto-transport
 * H-001). A frame declares a near-2^64 payload; before the fix hdr+plen wraps,
 * the "fully arrived" check passes, and payload_len comes back SIZE_MAX. After
 * the fix the parser returns -1 (protocol error). Unmasked form only: the
 * masked form would spin ~2^64 iterations, which is the bug, not a test to run. */
#include "nc_ws.h"
#include <stdio.h>
#include <string.h>

int
main(void)
{
    uint8_t buf[10];
    struct nc_ws_frame f;
    long r;

    memset(&f, 0, sizeof(f));
    buf[0] = 0x82;            /* FIN + binary */
    buf[1] = 127;             /* 8-byte extended length follows, not masked */
    memset(buf + 2, 0xff, 8); /* declared length 0xFFFFFFFFFFFFFFFF */

    r = nc_ws_frame_parse(buf, sizeof(buf), &f, 0);
    printf("parse returned %ld, payload_len=%zu\n", r, f.payload_len);
    if (r == -1) { printf("survived\n"); return 0; }
    printf("NOT REJECTED\n");
    return 1;
}
