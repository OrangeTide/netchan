/* h_crypto_handshake.c : crypto decorator handshake findings (H-018, H-020,
 * H-024, H-027).
 *
 * Black-box against the public nc_crypto API. Build with monocypher:
 *   cc -g -fsanitize=address,undefined -I crypto -I third_party \
 *      HARDEN/harness/h_crypto_handshake.c crypto/nc_crypto.c \
 *      third_party/monocypher.c -o h_crypto_handshake
 *
 *   H-018  a HELLO carrying a low-order static key must not derive a session.
 *   H-020  the initiator is not peer-confirmed until a DATA from the peer opens.
 *   H-024  nc_crypto_destroy wipes the key material.
 *   H-027  a zero ephemeral public is not put on the wire.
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

static int
nonzero(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i]) return 1;
    return 0;
}

/* Drive HELLOs both ways until both sides hold keys. */
static void
handshake(struct nc_crypto *i, struct nc_crypto *r)
{
    uint8_t hp[NC_CRYPTO_HELLO_LEN], scratch[128];
    int n;

    for (n = 0; n < 4 && !(nc_crypto_ready(i) && nc_crypto_ready(r)); n++) {
        nc_crypto_handshake_packet(i, hp, sizeof(hp));
        nc_crypto_open(r, hp, NC_CRYPTO_HELLO_LEN, scratch, sizeof(scratch));
        nc_crypto_handshake_packet(r, hp, sizeof(hp));
        nc_crypto_open(i, hp, NC_CRYPTO_HELLO_LEN, scratch, sizeof(scratch));
    }
}

static void
check_h018(void)
{
    struct nc_crypto a;
    uint8_t eph_sk[32], eph_pk[32], hello[NC_CRYPTO_HELLO_LEN], scratch[128];
    uint8_t lowstatic[32];
    int i;

    /* a valid peer ephemeral, so dh_ee is not the thing being rejected */
    for (i = 0; i < 32; i++) eph_sk[i] = (uint8_t)(i + 1);
    nc_crypto_identity_public(eph_pk, eph_sk);

    memset(lowstatic, 0, sizeof(lowstatic));
    lowstatic[0] = 1;              /* u = 1, a low-order point */

    hello[0] = NC_CRYPTO_HELLO;
    memcpy(hello + 1, eph_pk, 32);
    memcpy(hello + 33, lowstatic, 32);

    nc_crypto_init(&a, 0, NULL);   /* accept-any initiator */
    nc_crypto_open(&a, hello, NC_CRYPTO_HELLO_LEN, scratch, sizeof(scratch));
    check(!nc_crypto_ready(&a), "H-018 low-order static key derived a session");
    nc_crypto_destroy(&a);

    /* positive control: a valid peer static derives a session */
    {
        struct nc_crypto b;
        uint8_t st_sk[32], st_pk[32];

        for (i = 0; i < 32; i++) st_sk[i] = (uint8_t)(0x40 + i);
        nc_crypto_identity_public(st_pk, st_sk);
        memcpy(hello + 33, st_pk, 32);
        nc_crypto_init(&b, 0, NULL);
        nc_crypto_open(&b, hello, NC_CRYPTO_HELLO_LEN, scratch, sizeof(scratch));
        check(nc_crypto_ready(&b), "H-018 a valid static key was wrongly rejected");
        nc_crypto_destroy(&b);
    }
}

static void
check_h020(void)
{
    struct nc_crypto i, r;
    uint8_t plain[8] = "hi", sealed[64], opened[64];
    long sn;

    nc_crypto_init(&i, 0, NULL);
    nc_crypto_init(&r, 1, NULL);
    handshake(&i, &r);
    check(nc_crypto_ready(&i) && nc_crypto_ready(&r), "H-020 handshake failed");
    check(!nc_crypto_peer_confirmed(&i),
          "H-020 initiator confirmed before any peer DATA opened");

    sn = nc_crypto_seal(&r, plain, sizeof(plain), sealed, sizeof(sealed));
    check(sn > 0, "H-020 seal failed");
    nc_crypto_open(&i, sealed, (size_t)sn, opened, sizeof(opened));
    check(nc_crypto_peer_confirmed(&i),
          "H-020 initiator not confirmed after a peer DATA opened");
    nc_crypto_destroy(&i);
    nc_crypto_destroy(&r);
}

static void
check_h024(void)
{
    struct nc_crypto i, r;
    uint8_t st_sk[32];
    struct nc_crypto_cfg cfg;
    int k;

    for (k = 0; k < 32; k++) st_sk[k] = (uint8_t)(0x11 + k);
    memset(&cfg, 0, sizeof(cfg));
    cfg.static_sk = st_sk;

    nc_crypto_init(&i, 0, NULL);
    nc_crypto_init(&r, 1, &cfg);
    handshake(&i, &r);
    check(nonzero(r.tx_key, 32), "H-024 tx_key not set by handshake");
    check(nonzero(r.static_sk, 32), "H-024 static_sk not set");

    nc_crypto_destroy(&r);
    check(!nonzero(r.tx_key, 32), "H-024 tx_key not wiped by destroy");
    check(!nonzero(r.rx_key, 32), "H-024 rx_key not wiped by destroy");
    check(!nonzero(r.static_sk, 32), "H-024 static_sk not wiped by destroy");
    nc_crypto_destroy(&i);
}

static void
check_h027(void)
{
    struct nc_crypto z, good;
    uint8_t hp[NC_CRYPTO_HELLO_LEN];

    memset(&z, 0, sizeof(z));      /* eph_pk all zero, as a failed init leaves it */
    check(nc_crypto_handshake_packet(&z, hp, sizeof(hp)) == 0,
          "H-027 a zero ephemeral was put on the wire");

    nc_crypto_init(&good, 0, NULL);
    check(nc_crypto_handshake_packet(&good, hp, sizeof(hp)) == NC_CRYPTO_HELLO_LEN,
          "H-027 a valid ephemeral was refused");
    nc_crypto_destroy(&good);
}

int
main(void)
{
    check_h018();
    check_h020();
    check_h024();
    check_h027();

    if (fails == 0) {
        printf("survived\n");
        return 0;
    }
    printf("%d check(s) failed\n", fails);
    return 1;
}
