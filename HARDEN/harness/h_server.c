/* h_server.c : falsifiers for the nc_server admission cluster, ledger rows
 * H-029 through H-038. A unity build: it includes server/nc_server.c directly
 * so it can reach the static cookie and hash-table helpers, and links the core
 * and monocypher as separate translation units. Built with NC_SERVER_FILL_HOOK
 * so the entropy source is under test control (for the H-031 rotation check).
 *
 * Each check returns 0 on the fixed tree and prints a diagnostic and returns
 * non-zero while its finding is open. main prints "survived" when all pass. */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* The core's fill_random consults this hook when NC_SERVER_FILL_HOOK is set.
 * The hook is defined below the include so it can use FILL_OK and FILL_ERR;
 * fill_random calls it at run time, so the definition order does not matter. */
static int g_fill_fail = 0;

#include "nc_server.c"

int
nc_server_fill_hook(uint8_t *buf, size_t n)
{
    static uint8_t ctr = 1;
    size_t i;

    if (g_fill_fail)
        return FILL_ERR;
    for (i = 0; i < n; i++)
        buf[i] = ctr++;                 /* distinct bytes each call, never zero-run */
    return FILL_OK;
}

static uint32_t now = 100000;

static struct nc_addr
mkaddr(uint32_t ip, uint16_t port)
{
    struct nc_addr a;
    memset(&a, 0, sizeof(a));
    nc_addr_set_ipv4(&a, ip, port);
    return a;
}

static size_t
grab(struct netchan_conn *c, uint8_t *b, size_t n)
{
    return netchan_send_next(c, b, n, NULL, now);
}

/* Drive a real client through the cookie round trip and return the warm INIT it
 * sends (padded, cookie-bearing). The server's own challenge is ignored; a
 * server-valid challenge is built directly from a freshly minted cookie so the
 * server's send/ring state is not disturbed. Returns 0 on success. */
static int
warm_init(struct nc_server *srv, struct netchan_conn *cl,
          const struct nc_addr *caddr, const struct nc_addr *saddr,
          uint8_t *warm, size_t *warmlen)
{
    uint8_t cold[256], chal[128], ck[COOKIE_LEN];
    size_t coldlen;
    uint32_t id;
    int n;

    netchan_connect(cl, saddr);
    coldlen = grab(cl, cold, sizeof(cold));
    if (coldlen == 0)
        return 1;
    id = netchan_peek_id(cold, coldlen);
    nc_server_feed(srv, cold, coldlen, caddr, now);    /* enqueues a challenge we ignore */

    cookie_make(srv, caddr, id, ck);
    n = netchan_build_cookie_challenge(chal, sizeof(chal), id, ck, COOKIE_LEN);
    if (n <= 0)
        return 1;
    netchan_feed(cl, chal, (size_t)n, saddr, now);
    *warmlen = grab(cl, warm, 256);
    return *warmlen == 0;
}

static void
cfg_for(struct nc_server_cfg *cfg, int max_peers, int per_addr)
{
    nc_server_cfg_default(cfg);
    cfg->max_peers = max_peers;
    cfg->max_peers_per_addr = per_addr;
    cfg->cookie_rotate_ms = 1000;
}

/* H-036: from->len 0 or above NC_ADDR_MAX must be refused, not fed to the
 * cookie MAC (where len 200 over-reads a[]). */
static int
check_len(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct netchan_conn *cl;
    struct nc_addr caddr = mkaddr(0x01020304, 5000);
    struct nc_addr saddr = mkaddr(0x7f000001, 6000);
    struct nc_addr bad;
    uint8_t cold[256];
    size_t coldlen;
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);
    cl = netchan_open(0);
    netchan_connect(cl, &saddr);
    coldlen = grab(cl, cold, sizeof(cold));

    memset(&bad, 0, sizeof(bad));
    bad.len = 0;
    if (nc_server_feed(srv, cold, coldlen, &bad, now) != NETCHAN_ERR) {
        printf("H-036: feed accepted an unset (len 0) address\n");
        rc = 1;
    }
    memset(&bad, 0, sizeof(bad));
    bad.len = 200;      /* over-reads a[NC_ADDR_MAX] in cookie_with on the buggy tree */
    if (nc_server_feed(srv, cold, coldlen, &bad, now) != NETCHAN_ERR) {
        printf("H-036: feed accepted an oversized (len 200) address\n");
        rc = 1;
    }

    netchan_close(cl);
    nc_server_destroy(srv);
    return rc;
}

/* H-035: a cookie minted for one INIT id must not verify for another id from
 * the same address. */
static int
check_cookie_id(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct nc_addr a = mkaddr(0x01020304, 5000);
    uint8_t ck[COOKIE_LEN];
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);

    cookie_make(srv, &a, 0x11111111u, ck);
    if (!cookie_check(srv, &a, 0x11111111u, ck, COOKIE_LEN)) {
        printf("H-035: a cookie did not verify for its own id\n");
        rc = 1;
    }
    if (cookie_check(srv, &a, 0x22222222u, ck, COOKIE_LEN)) {
        printf("H-035: a cookie verified for a different id (not bound)\n");
        rc = 1;
    }

    nc_server_destroy(srv);
    return rc;
}

/* H-030: an idle server must retire a cookie by elapsed time, not by call count.
 * Two intervals pass between mint and check with one rotation call. */
static int
check_rotate_idle(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct nc_addr a = mkaddr(0x01020304, 5000);
    uint8_t ck[COOKIE_LEN];
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);

    cookie_rotate(srv, 1000);           /* seed the rotation clock */
    cookie_make(srv, &a, 0x30303030u, ck);
    cookie_rotate(srv, 3001);           /* two intervals elapsed in one call */
    if (cookie_check(srv, &a, 0x30303030u, ck, COOKIE_LEN)) {
        printf("H-030: a cookie survived two elapsed intervals (one call)\n");
        rc = 1;
    }

    nc_server_destroy(srv);
    return rc;
}

/* H-031: a failed rotation must not advance the rotation timer, so the next
 * successful call rotates at once rather than a full interval later. The buggy
 * tree advances the timer on failure, so a cookie minted before the failure is
 * still in the previous generation after the recovery schedule below; the fixed
 * tree has retired it. */
static int
check_rotate_failopen(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct nc_addr a = mkaddr(0x01020304, 5000);
    uint8_t ck[COOKIE_LEN];
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);       /* created with the RNG working */

    cookie_rotate(srv, 1000);
    cookie_make(srv, &a, 0x31313131u, ck);

    g_fill_fail = 1;
    cookie_rotate(srv, 2000);           /* wants to rotate, RNG fails */
    g_fill_fail = 0;
    cookie_rotate(srv, 2000);           /* fixed: timer was 1000, rotates now */
    cookie_rotate(srv, 3000);           /* fixed: second rotation, retires the mint secret */

    if (cookie_check(srv, &a, 0x31313131u, ck, COOKIE_LEN)) {
        printf("H-031: a failed rotation advanced the timer, extending the window\n");
        rc = 1;
    }

    nc_server_destroy(srv);
    return rc;
}

/* H-029: a cookie-valid INIT with an unsupported wire version must not pin a
 * slot. It is admitted, rejected inside the core (stays NEW), and the slot must
 * be returned, so a later legitimate peer is still admitted. */
static int
check_badversion_leak(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct netchan_conn *bad, *good;
    struct nc_addr ba = mkaddr(0x0a000001, 5000);
    struct nc_addr ga = mkaddr(0x0a000002, 5000);
    struct nc_addr saddr = mkaddr(0x7f000001, 6000);
    uint8_t w[256];
    size_t wl;
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);

    bad = netchan_open(0);
    if (warm_init(srv, bad, &ba, &saddr, w, &wl)) {
        printf("H-029: could not build warm INIT\n");
        netchan_close(bad);
        nc_server_destroy(srv);
        return 1;
    }
    w[10] = 0x7f;                       /* frame version byte: header 5 + frame off 5 */
    nc_server_feed(srv, w, wl, &ba, now);
    if (nc_server_peer_count(srv) != 0) {
        printf("H-029: a bad-version INIT pinned a slot (count %d)\n",
               nc_server_peer_count(srv));
        rc = 1;
    }

    good = netchan_open(0);
    if (warm_init(srv, good, &ga, &saddr, w, &wl) == 0)
        nc_server_feed(srv, w, wl, &ga, now);
    if (nc_server_peer_count(srv) != 1) {
        printf("H-029: a legitimate peer was not admitted after the bad one "
               "(count %d)\n", nc_server_peer_count(srv));
        rc = 1;
    }

    netchan_close(bad);
    netchan_close(good);
    nc_server_destroy(srv);
    return rc;
}

/* H-032: one address that completes a cookie round trip must not take more than
 * the per-address cap, so it cannot fill the pool. */
static int
check_per_addr_cap(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct nc_addr a = mkaddr(0x0a000005, 5000);
    struct nc_addr saddr = mkaddr(0x7f000001, 6000);
    struct netchan_conn *cl;
    uint8_t w[256];
    size_t wl;
    int i, rc = 0;

    cfg_for(&cfg, 16, 2);               /* cap 2 live peers per address */
    srv = nc_server_create(&cfg);

    for (i = 0; i < 3; i++) {           /* three distinct ids, one address */
        cl = netchan_open(0);
        if (warm_init(srv, cl, &a, &saddr, w, &wl) == 0)
            nc_server_feed(srv, w, wl, &a, now);
        netchan_close(cl);
    }
    if (nc_server_peer_count(srv) != 2) {
        printf("H-032: the per-address cap did not hold (count %d, want 2)\n",
               nc_server_peer_count(srv));
        rc = 1;
    }

    nc_server_destroy(srv);
    return rc;
}

/* H-037: an INIT bearing an admitted peer's id but from another address must
 * not be routed to that peer (which would make it re-send its accept). */
static int
check_init_from_match(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct netchan_conn *p;
    struct nc_addr pa = mkaddr(0x0a000010, 5000);
    struct nc_addr za = mkaddr(0x0a000099, 7000);   /* a third address */
    struct nc_addr saddr = mkaddr(0x7f000001, 6000);
    struct nc_addr to;
    uint8_t cold[256], w[256], out[256];
    size_t coldlen, wl, m;
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);

    /* Admit P from pa and keep a copy of its cold INIT (carries P's id). */
    p = netchan_open(0);
    netchan_connect(p, &saddr);
    coldlen = grab(p, cold, sizeof(cold));
    {
        uint8_t ck[COOKIE_LEN], chal[128];
        uint32_t id = netchan_peek_id(cold, coldlen);
        int n;
        nc_server_feed(srv, cold, coldlen, &pa, now);
        cookie_make(srv, &pa, id, ck);
        n = netchan_build_cookie_challenge(chal, sizeof(chal), id, ck, COOKIE_LEN);
        netchan_feed(p, chal, (size_t)n, &saddr, now);
        wl = grab(p, w, sizeof(w));
        nc_server_feed(srv, w, wl, &pa, now);
    }
    if (nc_server_peer_count(srv) != 1) {
        printf("H-037: setup failed to admit P (count %d)\n",
               nc_server_peer_count(srv));
        nc_server_destroy(srv);
        netchan_close(p);
        return 1;
    }
    /* Drain every pending datagram so the queue is empty before the spoof. */
    while (nc_server_send_next(srv, out, sizeof(out), &to, now) > 0)
        ;

    /* Replay P's cold INIT (P's id, no cookie) from the third address Z. */
    nc_server_feed(srv, cold, coldlen, &za, now);
    m = nc_server_send_next(srv, out, sizeof(out), &to, now);
    if (m > 0 && to.len == pa.len && memcmp(to.a, pa.a, pa.len) == 0) {
        printf("H-037: a spoofed INIT made P re-send to its own address\n");
        rc = 1;
    }

    netchan_close(p);
    nc_server_destroy(srv);
    return rc;
}

/* H-034: challenges must interleave with peer output, not always precede it.
 * With a peer's accept pending and challenges queued, the first datagram out
 * should be the peer's (prefer-peer on the first call), not a challenge. */
static int
check_interleave(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct netchan_conn *p;
    struct nc_addr pa = mkaddr(0x0a000020, 5000);
    struct nc_addr saddr = mkaddr(0x7f000001, 6000);
    struct nc_addr to;
    uint8_t w[256], out[256];
    size_t wl, m;
    int i, rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);

    /* Admit P but do not drain: its accept stays queued on the peer side. */
    p = netchan_open(0);
    if (warm_init(srv, p, &pa, &saddr, w, &wl) == 0)
        nc_server_feed(srv, w, wl, &pa, now);

    /* Queue several forged-source challenges ahead of P's output. */
    srv->chal_head = srv->chal_tail = 0;
    srv->send_prefer_chal = 0;
    for (i = 0; i < 4; i++) {
        struct nc_addr z = mkaddr(0x0b000000u + (uint32_t)i, 8000);
        uint8_t ck[COOKIE_LEN];
        cookie_make(srv, &z, 0xC0000000u + (uint32_t)i, ck);
        chal_enqueue(srv, &z, 0xC0000000u + (uint32_t)i, ck);
    }

    m = nc_server_send_next(srv, out, sizeof(out), &to, now);
    if (m == 0 || !(to.len == pa.len && memcmp(to.a, pa.a, pa.len) == 0)) {
        printf("H-034: a queued challenge preceded the established peer's output\n");
        rc = 1;
    }

    netchan_close(p);
    nc_server_destroy(srv);
    return rc;
}

/* H-033: a cold INIT below the anti-amplification floor must draw no challenge,
 * so the server cannot be used as a reflector amplifier. A well-formed 12-byte
 * cold INIT is built by hand (the real client pads its INIT to the floor). */
static int
check_amplification(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct nc_addr z = mkaddr(0x0b0b0b0b, 9000);
    struct nc_addr to;
    uint8_t shortinit[12];
    uint8_t out[256];
    int rc = 0;

    cfg_for(&cfg, 8, 8);
    srv = nc_server_create(&cfg);

    memset(shortinit, 0, sizeof(shortinit));
    shortinit[0] = 0x01;                /* NC_PKT_FLAG_INIT in the header */
    /* header id at [1..4] left zero; frame begins at offset 5 */
    shortinit[5] = 0x01;                /* NC_FRAME_CONNECT_INIT */
    shortinit[10] = 0x03;               /* NC_VERSION */
    shortinit[11] = 0x00;               /* cookie_len 0 */

    nc_server_feed(srv, shortinit, sizeof(shortinit), &z, now);
    if (nc_server_send_next(srv, out, sizeof(out), &to, now) > 0) {
        printf("H-033: a 12-byte cold INIT drew a challenge (amplifier)\n");
        rc = 1;
    }

    nc_server_destroy(srv);
    return rc;
}

/* H-038: the hash tables use backward-shift deletion in place of a rebuild. A
 * broken deletion would lose a key whose probe chain crosses the hole. Insert
 * keys that collide into one bucket, remove the first, and require the rest to
 * remain findable. */
static int
check_ht_delete(void)
{
    enum { CAP = 16 };
    struct hent ht[CAP];
    int rc = 0;
    /* All four keys hash to bucket 3 (key & 15 == 3), so they form one probe
     * chain 3,4,5,6. */
    uint32_t keys[4] = { 3u, 19u, 35u, 51u };
    int i;

    memset(ht, 0, sizeof(ht));
    for (i = 0; i < 4; i++)
        ht_insert(ht, CAP, keys[i], 100 + i);

    ht_remove(ht, CAP, keys[0]);        /* remove the head of the chain */
    for (i = 1; i < 4; i++) {
        if (ht_find(ht, CAP, keys[i]) != 100 + i) {
            printf("H-038: backward-shift deletion lost key %u\n", keys[i]);
            rc = 1;
        }
    }
    if (ht_find(ht, CAP, keys[0]) != SLOT_NONE) {
        printf("H-038: a removed key was still found\n");
        rc = 1;
    }

    ht_remove(ht, CAP, keys[2]);        /* remove a middle key */
    if (ht_find(ht, CAP, keys[1]) != 101 || ht_find(ht, CAP, keys[3]) != 103) {
        printf("H-038: deletion of a middle key broke the chain\n");
        rc = 1;
    }
    return rc;
}

int
main(void)
{
    int rc = 0;

    rc |= check_len();
    rc |= check_cookie_id();
    rc |= check_rotate_idle();
    rc |= check_rotate_failopen();
    rc |= check_badversion_leak();
    rc |= check_per_addr_cap();
    rc |= check_init_from_match();
    rc |= check_interleave();
    rc |= check_amplification();
    rc |= check_ht_delete();

    if (rc == 0)
        printf("survived\n");
    return rc;
}
