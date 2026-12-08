/* h_crypto_retry.c : a spoofed HELLO must not wedge the responder (crypto
 * H-019).
 *
 * A responder pins a client key with a verify hook. An attacker's HELLO,
 * carrying a wrong static key, arrives first and is rejected. The genuine HELLO
 * then arrives with the pinned key. After the fix the responder establishes the
 * session on the genuine HELLO; before it, the first rejection latched the
 * session dead and the genuine HELLO was refused outright, so the responder
 * never became ready.
 *
 *   cc -g -fsanitize=address,undefined -I crypto -I third_party \
 *      HARDEN/harness/h_crypto_retry.c crypto/nc_crypto.c \
 *      third_party/monocypher.c -o h_crypto_retry
 */
#include "nc_crypto.h"
#include <stdio.h>
#include <string.h>

static int fails;

static void
check(int ok, const char *what)
{
    if (!ok) { printf("FAIL: %s\n", what); fails++; }
}

/* Accept only the pinned key in ctx. */
static int
pin(void *ctx, const uint8_t *peer_static_pk)
{
    if (!peer_static_pk)
        return NC_CRYPTO_ERR;
    return memcmp(peer_static_pk, ctx, 32) == 0 ? NC_CRYPTO_OK : NC_CRYPTO_ERR;
}

static void
make_hello(uint8_t hello[NC_CRYPTO_HELLO_LEN], const uint8_t eph_pk[32],
           const uint8_t static_pk[32])
{
    hello[0] = NC_CRYPTO_HELLO;
    memcpy(hello + 1, eph_pk, 32);
    memcpy(hello + 33, static_pk, 32);
}

int
main(void)
{
    struct nc_crypto r;
    struct nc_crypto_cfg cfg;
    uint8_t good_sk[32], good_pk[32], bad_sk[32], bad_pk[32];
    uint8_t eph1_sk[32], eph1_pk[32], eph2_sk[32], eph2_pk[32];
    uint8_t hello[NC_CRYPTO_HELLO_LEN], scratch[128];
    int i;

    for (i = 0; i < 32; i++) {
        good_sk[i] = (uint8_t)(0x10 + i);
        bad_sk[i]  = (uint8_t)(0xB0 + i);
        eph1_sk[i] = (uint8_t)(0x21 + i);
        eph2_sk[i] = (uint8_t)(0x53 + i);
    }
    nc_crypto_identity_public(good_pk, good_sk);
    nc_crypto_identity_public(bad_pk, bad_sk);
    nc_crypto_identity_public(eph1_pk, eph1_sk);
    nc_crypto_identity_public(eph2_pk, eph2_sk);

    memset(&cfg, 0, sizeof(cfg));
    cfg.require_peer_static = 1;
    cfg.verify_peer = pin;
    cfg.verify_ctx = good_pk;
    nc_crypto_init(&r, 1, &cfg);

    /* attacker first: wrong static key */
    make_hello(hello, eph1_pk, bad_pk);
    nc_crypto_open(&r, hello, NC_CRYPTO_HELLO_LEN, scratch, sizeof(scratch));
    check(!nc_crypto_ready(&r), "a spoofed HELLO established the session");
    check(nc_crypto_failed(&r), "a rejected HELLO was not reported as failed");

    /* genuine HELLO: the pinned key */
    make_hello(hello, eph2_pk, good_pk);
    nc_crypto_open(&r, hello, NC_CRYPTO_HELLO_LEN, scratch, sizeof(scratch));
    check(nc_crypto_ready(&r), "the genuine HELLO did not establish after a spoof");
    check(!nc_crypto_failed(&r), "failed stayed set after a good HELLO");

    if (fails == 0) {
        printf("survived\n");
        nc_crypto_destroy(&r);
        return 0;
    }
    nc_crypto_destroy(&r);
    return 1;
}
