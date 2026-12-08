/* h_core_migratekey.c : the keyed migration gate (core H-004).
 *
 * A validation is in flight for candidate B, the connection holds a migration
 * secret, and a challenge nonce has gone out. Two responses are fed:
 *   - the raw nonce echoed back (the pre-fix proof, and what an attacker who
 *     knows only the conn_id can produce): the session must NOT migrate.
 *   - SipHash(migrate_key, nonce) (the keyed proof only the genuine peer can
 *     compute): the session must migrate.
 * Before the fix the raw echo migrated the session; after it, only the keyed
 * proof does. */
#include "netchan.c"
#include <stdio.h>
#include <string.h>

static struct nc_addr
make_addr(uint8_t last)
{
    struct nc_addr a;
    memset(&a, 0, sizeof(a));
    a.len = 7; a.a[0] = 4;
    a.a[1] = 10; a.a[2] = 0; a.a[3] = 0; a.a[4] = last;
    a.a[5] = 0x1f; a.a[6] = 0x90;
    return a;
}

static int
is_addr(const struct nc_addr *x, const struct nc_addr *y)
{
    return x->len == y->len && memcmp(x->a, y->a, x->len) == 0;
}

int
main(void)
{
    struct netchan_conn *c = netchan_open(1);
    struct nc_addr a = make_addr(1);   /* established peer */
    struct nc_addr b = make_addr(2);   /* migration candidate */
    uint8_t nonce[NC_PATH_NONCE_LEN];
    uint8_t resp[1 + NC_PATH_NONCE_LEN];
    uint8_t proof[NC_PATH_NONCE_LEN];
    int i, fails = 0;

    if (!c) { printf("open failed\n"); return 2; }
    c->state = NETCHAN_STATE_CONNECTED;
    c->peer_addr = a;

    for (i = 0; i < NC_MIGRATE_KEY_LEN; i++)
        c->migrate_key[i] = (uint8_t)(0x40 + i);
    c->migrate_key_set = 1;

    /* a challenge is in flight to B with this nonce */
    for (i = 0; i < NC_PATH_NONCE_LEN; i++)
        nonce[i] = (uint8_t)(0x10 + i);
    c->path_addr = b;
    memcpy(c->path_nonce, nonce, NC_PATH_NONCE_LEN);

    /* attacker: echo the raw nonce, which it saw in the challenge */
    resp[0] = NC_FRAME_PATH_RESPONSE;
    memcpy(resp + 1, nonce, NC_PATH_NONCE_LEN);
    process_path_response(c, resp, sizeof(resp));
    if (!is_addr(&c->peer_addr, &a)) {
        printf("FAIL: raw-nonce echo migrated the session\n");
        fails++;
    }

    /* genuine peer: the keyed proof */
    nc_migrate_proof(c->migrate_key, nonce, proof);
    memcpy(resp + 1, proof, NC_PATH_NONCE_LEN);
    process_path_response(c, resp, sizeof(resp));
    if (!is_addr(&c->peer_addr, &b)) {
        printf("FAIL: keyed proof did not migrate the session\n");
        fails++;
    }

    if (fails == 0) {
        printf("survived\n");
        netchan_close(c);
        return 0;
    }
    netchan_close(c);
    return 1;
}
