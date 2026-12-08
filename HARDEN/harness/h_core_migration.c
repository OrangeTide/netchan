/* h_core_migration.c : reproduce the migration-candidate displacement (core
 * H-011).
 *
 * A return-routability challenge is in flight for candidate C1. A holder of the
 * conn_id then presents a second candidate C2. Before the fix C2 displaced C1
 * and reset the nonce, so when the genuine C1 echoed its original nonce the
 * reply no longer matched and C1 was never adopted. After the fix the in-flight
 * validation owns the slot until it answers or times out, so C1's echo still
 * matches and the session migrates to C1. */
#include "netchan.c"
#include <stdio.h>
#include <string.h>

static struct nc_addr
make_addr(uint8_t last)
{
    struct nc_addr a;
    memset(&a, 0, sizeof(a));
    a.len = 7;
    a.a[0] = 4;          /* IPv4 */
    a.a[1] = 10; a.a[2] = 0; a.a[3] = 0; a.a[4] = last;
    a.a[5] = 0x1f; a.a[6] = 0x90;   /* port 8080 */
    return a;
}

int
main(void)
{
    struct netchan_conn *c = netchan_open(1);   /* server */
    struct nc_addr a = make_addr(1);   /* current peer */
    struct nc_addr c1 = make_addr(2);  /* genuine migration candidate */
    struct nc_addr c2 = make_addr(3);  /* attacker-presented candidate */
    uint8_t nonce1[NC_PATH_NONCE_LEN];
    uint8_t resp[1 + NC_PATH_NONCE_LEN];

    if (!c) { printf("open failed\n"); return 2; }
    c->state = NETCHAN_STATE_CONNECTED;
    c->peer_addr = a;

    path_challenge_begin(c, &c1);
    memcpy(nonce1, c->path_nonce, NC_PATH_NONCE_LEN);   /* read C1's nonce */

    path_challenge_begin(c, &c2);   /* attacker tries to displace C1 */

    resp[0] = NC_FRAME_PATH_RESPONSE;
    memcpy(resp + 1, nonce1, NC_PATH_NONCE_LEN);        /* C1 echoes its nonce */
    process_path_response(c, resp, sizeof(resp));

    if (c->peer_addr.len == c1.len &&
        memcmp(c->peer_addr.a, c1.a, c1.len) == 0) {
        printf("survived\n");
        netchan_close(c);
        return 0;
    }
    printf("DISPLACED: C2 reset the nonce, so C1 was not adopted\n");
    netchan_close(c);
    return 1;
}
