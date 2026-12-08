/* h_core_pathreply.c : pin the deliberate PATH_CHALLENGE reply address (core
 * H-013).
 *
 * H-013 was resolved by documenting, not changing, the behavior: a PATH_RESPONSE
 * is sent to peer_addr, not to the challenge's source address. This is
 * deliberate, so a holder of the conn_id cannot make the responder reflect a
 * PATH_RESPONSE to an address it spoofs as the challenge source. This harness
 * confirms the reply is addressed to peer_addr and carries the echoed nonce, so
 * a later change to reply-to-source would be caught. */
#include "netchan.c"
#include <stdio.h>
#include <string.h>

int
main(void)
{
    struct netchan_conn *c = netchan_open(1);   /* server */
    struct nc_addr a;          /* the established peer */
    struct nc_addr to;
    uint8_t chal[1 + NC_PATH_NONCE_LEN];
    uint8_t nonce[NC_PATH_NONCE_LEN];
    uint8_t out[256];
    size_t n;
    int i;

    if (!c) { printf("open failed\n"); return 2; }
    c->state = NETCHAN_STATE_CONNECTED;

    memset(&a, 0, sizeof(a));
    a.len = 7; a.a[0] = 4;
    a.a[1] = 10; a.a[2] = 0; a.a[3] = 0; a.a[4] = 1;
    a.a[5] = 0x1f; a.a[6] = 0x90;
    c->peer_addr = a;

    for (i = 0; i < NC_PATH_NONCE_LEN; i++)
        nonce[i] = (uint8_t)(0x30 + i);
    chal[0] = NC_FRAME_PATH_CHALLENGE;
    memcpy(chal + 1, nonce, NC_PATH_NONCE_LEN);
    process_path_challenge(c, chal, sizeof(chal));

    memset(&to, 0, sizeof(to));
    n = netchan_send_next(c, out, sizeof(out), &to, 1);

    if (n >= NC_HDR_FULL_SIZE + 1 + NC_PATH_NONCE_LEN &&
        to.len == a.len && memcmp(to.a, a.a, a.len) == 0 &&
        out[NC_HDR_FULL_SIZE] == NC_FRAME_PATH_RESPONSE &&
        memcmp(out + NC_HDR_FULL_SIZE + 1, nonce, NC_PATH_NONCE_LEN) == 0) {
        printf("survived\n");
        netchan_close(c);
        return 0;
    }
    printf("reply not addressed to peer_addr or missing the echoed nonce\n");
    netchan_close(c);
    return 1;
}
