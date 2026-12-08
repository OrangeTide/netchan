/* nc_server.c : multi-peer front end for a netchan server. See nc_server.h. */

#include "nc_server.h"
#include "monocypher.h"

#include <stdlib.h>
#include <string.h>

/*
 * Entropy for the cookie secret, the same platform set nc_crypto.c uses, kept
 * self-contained here so the layer needs nothing but a -lbcrypt on Windows,
 * which server/module.mk carries on the link line.
 */
#if defined(_WIN32)
#  define NC_RANDOM_BCRYPT 1
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <bcrypt.h>
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
    defined(__NetBSD__) || defined(__DragonFly__)
#  define NC_RANDOM_ARC4 1
#  include <stdlib.h>
#else
#  if defined(__linux__)
#    define NC_RANDOM_GETRANDOM 1
#    include <sys/random.h>
#    include <errno.h>
#  endif
#  include <stdio.h>
#endif

#define COOKIE_LEN          16
#define CHAL_QUEUE          64
#define DEFAULT_ROTATE_MS   30000u

/* fill_random's result, and the "no such slot" sentinel the lookups return.
 * The sentinel is negative so a found index tests as >= 0. */
#define FILL_OK             0
#define FILL_ERR            (-1)
#define SLOT_NONE           (-1)

static int
fill_random(uint8_t *buf, size_t n)
{
#if defined(NC_RANDOM_BCRYPT)
    return BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)n,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0
           ? FILL_OK : FILL_ERR;
#elif defined(NC_RANDOM_ARC4)
    arc4random_buf(buf, n);
    return FILL_OK;
#else
    FILE *f;
    size_t got;

#  if defined(NC_RANDOM_GETRANDOM)
    size_t off = 0;

    while (off < n) {
        ssize_t r = getrandom(buf + off, n - off, 0);

        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;              /* ENOSYS on an old kernel: use the file */
        }
        off += (size_t)r;
    }
    if (off == n)
        return FILL_OK;
#  endif

    f = fopen("/dev/urandom", "rb");
    if (!f)
        return FILL_ERR;
    got = fread(buf, 1, n, f);
    fclose(f);
    return got == n ? FILL_OK : FILL_ERR;
#endif
}

struct slot {
    struct netchan_conn *conn;
    uint32_t client_id;     /* the remote's INIT id, to dedup retransmits */
    uint8_t  used;
};

struct hent {
    uint32_t key;           /* server-minted local_id of the peer */
    int      slot;
    uint8_t  used;
};

struct chal {
    struct nc_addr to;
    uint32_t client_id;
    uint8_t  cookie[COOKIE_LEN];
};

struct nc_server {
    struct nc_server_cfg cfg;

    struct slot *slots;         /* max_peers */
    int         *freelist;      /* stack of free slot indices */
    int          free_top;
    int          live;

    struct hent *ht;            /* id -> slot, open addressing, power-of-two */
    int          ht_cap;

    struct chal  chal[CHAL_QUEUE];
    int          chal_head, chal_tail;

    uint8_t      secret_cur[32];
    uint8_t      secret_prev[32];
    uint32_t     last_rotate_ms;
    int          rotate_inited;
    int          have_prev;

    int          send_cursor;
    int          poll_cursor;
};

/* ---- id -> slot hash: open addressing, rebuilt on removal ---- */

static int
ht_find(struct nc_server *srv, uint32_t key)
{
    int mask = srv->ht_cap - 1;
    int i = (int)(key & (uint32_t)mask);
    int probes;

    for (probes = 0; probes < srv->ht_cap; probes++) {
        struct hent *e = &srv->ht[i];
        if (!e->used)
            return SLOT_NONE;
        if (e->key == key)
            return e->slot;
        i = (i + 1) & mask;
    }
    return SLOT_NONE;
}

static void
ht_insert(struct nc_server *srv, uint32_t key, int slot)
{
    int mask = srv->ht_cap - 1;
    int i = (int)(key & (uint32_t)mask);

    for (;;) {
        struct hent *e = &srv->ht[i];
        if (!e->used) {
            e->used = 1;
            e->key = key;
            e->slot = slot;
            return;
        }
        i = (i + 1) & mask;
    }
}

/* A key was removed. Clear the table and reinsert every live slot's current
 * id. Removal is a reap, which is rare, and max_peers is modest, so the full
 * rebuild is cheaper than tombstone bookkeeping and cannot leave a broken
 * probe chain. */
static void
ht_rebuild(struct nc_server *srv)
{
    int i;

    memset(srv->ht, 0, (size_t)srv->ht_cap * sizeof(srv->ht[0]));
    for (i = 0; i < srv->cfg.max_peers; i++)
        if (srv->slots[i].used)
            ht_insert(srv, netchan_id(srv->slots[i].conn), i);
}

/* ---- cookie ---- */

static void
cookie_with(const uint8_t secret[32], const struct nc_addr *addr,
            uint8_t out[COOKIE_LEN])
{
    crypto_blake2b_keyed(out, COOKIE_LEN, secret, 32, addr->a, addr->len);
}

static void
cookie_make(struct nc_server *srv, const struct nc_addr *addr,
            uint8_t out[COOKIE_LEN])
{
    cookie_with(srv->secret_cur, addr, out);
}

static int
cookie_check(struct nc_server *srv, const struct nc_addr *addr,
             const uint8_t *cookie, int clen)
{
    uint8_t expect[COOKIE_LEN];

    if (clen != COOKIE_LEN)
        return 0;
    cookie_with(srv->secret_cur, addr, expect);
    if (crypto_verify16(expect, cookie) == 0)
        return 1;
    if (srv->have_prev) {
        cookie_with(srv->secret_prev, addr, expect);
        if (crypto_verify16(expect, cookie) == 0)
            return 1;
    }
    return 0;
}

static void
cookie_rotate(struct nc_server *srv, uint32_t now_ms)
{
    if (!srv->rotate_inited) {
        srv->last_rotate_ms = now_ms;
        srv->rotate_inited = 1;
        return;
    }
    if ((uint32_t)(now_ms - srv->last_rotate_ms) >= srv->cfg.cookie_rotate_ms) {
        memcpy(srv->secret_prev, srv->secret_cur, 32);
        srv->have_prev = 1;
        if (fill_random(srv->secret_cur, 32) != FILL_OK)
            memcpy(srv->secret_cur, srv->secret_prev, 32);  /* keep the old one */
        srv->last_rotate_ms = now_ms;
    }
}

/* ---- challenge queue ---- */

static void
chal_enqueue(struct nc_server *srv, const struct nc_addr *to, uint32_t client_id,
             const uint8_t cookie[COOKIE_LEN])
{
    int next = (srv->chal_tail + 1) % CHAL_QUEUE;

    if (next == srv->chal_head)
        return;                 /* full: the client will retransmit its INIT */
    srv->chal[srv->chal_tail].to = *to;
    srv->chal[srv->chal_tail].client_id = client_id;
    memcpy(srv->chal[srv->chal_tail].cookie, cookie, COOKIE_LEN);
    srv->chal_tail = next;
}

/* ---- lifecycle ---- */

void
nc_server_cfg_default(struct nc_server_cfg *cfg)
{
    memset(cfg, 0, sizeof(*cfg));   /* zero sizing: each field takes the core default */
    cfg->max_peers = 64;
    cfg->idle_timeout_ms = 0;
    cfg->cookie_rotate_ms = DEFAULT_ROTATE_MS;
}

static int
next_pow2(int n)
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

struct nc_server *
nc_server_create(const struct nc_server_cfg *cfg)
{
    struct nc_server *srv;
    int i;

    if (!cfg || cfg->max_peers < 1 || cfg->max_peers > 1 << 20)
        return NULL;

    srv = calloc(1, sizeof(*srv));
    if (!srv)
        return NULL;
    srv->cfg = *cfg;
    if (srv->cfg.cookie_rotate_ms == 0)
        srv->cfg.cookie_rotate_ms = DEFAULT_ROTATE_MS;

    srv->slots = calloc((size_t)cfg->max_peers, sizeof(srv->slots[0]));
    srv->freelist = calloc((size_t)cfg->max_peers, sizeof(srv->freelist[0]));
    srv->ht_cap = next_pow2(cfg->max_peers * 2);
    srv->ht = calloc((size_t)srv->ht_cap, sizeof(srv->ht[0]));
    if (!srv->slots || !srv->freelist || !srv->ht) {
        nc_server_destroy(srv);
        return NULL;
    }

    for (i = 0; i < cfg->max_peers; i++) {
        srv->slots[i].conn = netchan_open_sized(1, &srv->cfg.sizing);
        if (!srv->slots[i].conn) {
            nc_server_destroy(srv);
            return NULL;
        }
        /* Freelist in reverse so slot 0 is handed out first. */
        srv->freelist[i] = cfg->max_peers - 1 - i;
    }
    srv->free_top = cfg->max_peers;

    if (fill_random(srv->secret_cur, 32) != FILL_OK) {
        nc_server_destroy(srv);
        return NULL;
    }
    return srv;
}

void
nc_server_destroy(struct nc_server *srv)
{
    int i;

    if (!srv)
        return;
    if (srv->slots) {
        for (i = 0; i < srv->cfg.max_peers; i++)
            netchan_close(srv->slots[i].conn);
        free(srv->slots);
    }
    free(srv->freelist);
    free(srv->ht);
    crypto_wipe(srv->secret_cur, 32);
    crypto_wipe(srv->secret_prev, 32);
    free(srv);
}

int
nc_server_peer_count(struct nc_server *srv)
{
    return srv ? srv->live : 0;
}

/* Find a live slot already admitted for this client id, so a retransmitted
 * INIT is routed to it rather than opening a second slot. Scans the slots, but
 * only on an INIT, which is a handshake event, not the hot path. */
static int
slot_for_client(struct nc_server *srv, uint32_t client_id)
{
    int i;

    for (i = 0; i < srv->cfg.max_peers; i++)
        if (srv->slots[i].used && srv->slots[i].client_id == client_id)
            return i;
    return SLOT_NONE;
}

static void
reap_slot(struct nc_server *srv, int i)
{
    netchan_reset(srv->slots[i].conn, 1);
    srv->slots[i].used = 0;
    srv->slots[i].client_id = 0;
    srv->freelist[srv->free_top++] = i;
    srv->live--;
    ht_rebuild(srv);
}

int
nc_server_feed(struct nc_server *srv, const void *pkt, size_t len,
               const struct nc_addr *from, uint32_t now_ms)
{
    uint32_t id;
    int slot, clen;
    uint8_t cookie[NETCHAN_COOKIE_MAX];

    if (!srv || !pkt || !from)
        return NETCHAN_ERR;

    cookie_rotate(srv, now_ms);
    id = netchan_peek_id(pkt, len);

    /* An established peer is keyed by the server-minted id its packets carry. */
    slot = ht_find(srv, id);
    if (slot >= 0 && srv->slots[slot].used) {
        netchan_feed(srv->slots[slot].conn, pkt, len, from, now_ms);
        return 0;
    }

    /* Not a known peer. Only a well-formed INIT is a candidate; anything else
     * from an unknown id is a stray or a spoof and is dropped untouched. */
    clen = netchan_peek_cookie(pkt, len, cookie, sizeof(cookie));
    if (clen < 0)
        return 0;

    /* A retransmitted INIT from a client we already admitted (its INIT id has
     * not changed) goes to that peer, which re-sends its accept. */
    slot = slot_for_client(srv, id);
    if (slot >= 0) {
        netchan_feed(srv->slots[slot].conn, pkt, len, from, now_ms);
        return 0;
    }

    /* A new attempt. Without a valid cookie, challenge and allocate nothing. */
    if (clen == 0 || !cookie_check(srv, from, cookie, clen)) {
        uint8_t fresh[COOKIE_LEN];
        cookie_make(srv, from, fresh);
        chal_enqueue(srv, from, id, fresh);
        return 0;
    }

    /* Proven. Take a slot if one is free; a full server drops and the client
     * retries. */
    if (srv->free_top == 0)
        return 0;
    slot = srv->freelist[--srv->free_top];
    netchan_reset(srv->slots[slot].conn, 1);
    if (srv->cfg.idle_timeout_ms) {
        struct netchan_cfg ccfg;
        netchan_cfg_default(&ccfg);
        ccfg.idle_timeout_ms = srv->cfg.idle_timeout_ms;
        netchan_config(srv->slots[slot].conn, &ccfg);
    }
    netchan_feed(srv->slots[slot].conn, pkt, len, from, now_ms);
    netchan_accept(srv->slots[slot].conn);
    srv->slots[slot].used = 1;
    srv->slots[slot].client_id = id;
    srv->live++;
    ht_insert(srv, netchan_id(srv->slots[slot].conn), slot);
    return 0;
}

size_t
nc_server_send_next(struct nc_server *srv, void *buf, size_t buflen,
                    struct nc_addr *to, uint32_t now_ms)
{
    int k, n;

    if (!srv)
        return 0;

    /* Queued cookie challenges go out first; each is a connless datagram. */
    while (srv->chal_head != srv->chal_tail) {
        struct chal *c = &srv->chal[srv->chal_head];
        int m = netchan_build_cookie_challenge(buf, buflen, c->client_id,
                                               c->cookie, COOKIE_LEN);
        srv->chal_head = (srv->chal_head + 1) % CHAL_QUEUE;
        if (m > 0) {
            if (to)
                *to = c->to;
            return (size_t)m;
        }
        /* buffer too small for a challenge: skip it and try the next. */
    }

    /* Then each peer's own output, round-robin so none starves. */
    n = srv->cfg.max_peers;
    for (k = 0; k < n; k++) {
        int i = (srv->send_cursor + k) % n;
        size_t m;

        if (!srv->slots[i].used)
            continue;
        m = netchan_send_next(srv->slots[i].conn, buf, buflen, to, now_ms);
        if (m > 0) {
            srv->send_cursor = (i + 1) % n;
            return m;
        }
    }
    return 0;
}

void
nc_server_service(struct nc_server *srv, uint32_t now_ms)
{
    int i;

    if (!srv)
        return;
    cookie_rotate(srv, now_ms);
    for (i = 0; i < srv->cfg.max_peers; i++)
        if (srv->slots[i].used)
            netchan_service(srv->slots[i].conn, now_ms);
}

int
nc_server_poll(struct nc_server *srv, struct netchan_conn **conn,
               struct netchan_event *ev)
{
    int n, k;

    if (!srv)
        return 0;
    n = srv->cfg.max_peers;
    for (k = 0; k < n; k++) {
        int i = (srv->poll_cursor + k) % n;

        if (!srv->slots[i].used)
            continue;
        if (netchan_poll(srv->slots[i].conn, ev)) {
            if (conn)
                *conn = srv->slots[i].conn;
            srv->poll_cursor = i;       /* keep draining this peer */
            return 1;
        }
        /* Drained and closed: recycle the slot now, after its last event. */
        if (netchan_state(srv->slots[i].conn) == NETCHAN_STATE_CLOSED)
            reap_slot(srv, i);
    }
    srv->poll_cursor = 0;
    return 0;
}

int
nc_server_redirect(struct nc_server *srv, struct netchan_conn *conn,
                   const struct nc_addr *to, uint32_t new_conn_id)
{
    if (!srv || !conn)
        return NETCHAN_ERR;
    return netchan_redirect(conn, to, new_conn_id);
}
