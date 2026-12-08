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
#ifdef NC_SERVER_FILL_HOOK
    /* Test seam, never defined in a production build: a harness supplies the
     * entropy so a rotation RNG failure can be exercised (the H-031 falsifier).
     * The hook returns FILL_OK or FILL_ERR exactly as the real source would. */
    extern int nc_server_fill_hook(uint8_t *buf, size_t n);
    return nc_server_fill_hook(buf, n);
#elif defined(NC_RANDOM_BCRYPT)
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
    struct nc_addr addr;    /* the source address admitted, for the per-address
                             * cap and the retransmit from-match (H-032, H-037) */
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

    struct hent *ht;            /* server local_id -> slot, for non-INIT routing */
    struct hent *cht;           /* client INIT id -> slot, for retransmit dedup */
    int          ht_cap;        /* capacity of both tables (power of two) */

    struct chal  chal[CHAL_QUEUE];
    int          chal_head, chal_tail;

    uint8_t      secret_cur[32];
    uint8_t      secret_prev[32];
    uint32_t     last_rotate_ms;
    int          rotate_inited;
    int          have_prev;

    int          send_cursor;
    int          send_prefer_chal;    /* flips per datagram, to interleave */
    int          poll_cursor;
};

/* ---- key -> slot hash: open addressing, power-of-two, backward-shift delete.
 * Two of these run: one keyed by the server-minted local_id (non-INIT routing),
 * one by the client's INIT id (retransmit dedup). Both are O(1) on the cold
 * path, so a flood of cold INITs cannot be amplified by a linear scan or a
 * rebuild (H-038). ---- */

static int
ht_find(struct hent *ht, int cap, uint32_t key)
{
    int mask = cap - 1;
    int i = (int)(key & (uint32_t)mask);
    int probes;

    for (probes = 0; probes < cap; probes++) {
        if (!ht[i].used)
            return SLOT_NONE;
        if (ht[i].key == key)
            return ht[i].slot;
        i = (i + 1) & mask;
    }
    return SLOT_NONE;
}

static void
ht_insert(struct hent *ht, int cap, uint32_t key, int slot)
{
    int mask = cap - 1;
    int i = (int)(key & (uint32_t)mask);

    for (;;) {
        if (!ht[i].used) {
            ht[i].used = 1;
            ht[i].key = key;
            ht[i].slot = slot;
            return;
        }
        i = (i + 1) & mask;
    }
}

/* Remove a key with backward-shift deletion: after clearing the entry, pull
 * each following entry back into the hole unless it hashes into the open
 * interval (hole, position], which would break its probe chain. No tombstones,
 * no full rebuild. */
static void
ht_remove(struct hent *ht, int cap, uint32_t key)
{
    int mask = cap - 1;
    int i = (int)(key & (uint32_t)mask);
    int j, probes;

    for (probes = 0; probes < cap; probes++) {
        if (!ht[i].used)
            return;                 /* not present */
        if (ht[i].key == key)
            break;
        i = (i + 1) & mask;
    }
    if (probes == cap)
        return;

    ht[i].used = 0;
    j = i;
    for (;;) {
        int k, in_window;

        j = (j + 1) & mask;
        if (!ht[j].used)
            return;
        k = (int)(ht[j].key & (uint32_t)mask);
        in_window = (i <= j) ? (i < k && k <= j) : (i < k || k <= j);
        if (in_window)
            continue;               /* correctly placed after the hole */
        ht[i] = ht[j];              /* move it back to fill the hole */
        ht[j].used = 0;
        i = j;
    }
}

/* ---- cookie ---- */

/* The cookie MACs the source address and the INIT id together, so a cookie is
 * bound to one address and one id: a captured cookie admits only the id it was
 * minted for, not any id from that address (H-035). The caller validates
 * addr->len (H-036), so the message never exceeds NC_ADDR_MAX + 4 bytes. */
static void
cookie_with(const uint8_t secret[32], const struct nc_addr *addr, uint32_t id,
            uint8_t out[COOKIE_LEN])
{
    uint8_t msg[NC_ADDR_MAX + 4];

    memcpy(msg, addr->a, addr->len);
    msg[addr->len + 0] = (uint8_t)(id >> 24);
    msg[addr->len + 1] = (uint8_t)(id >> 16);
    msg[addr->len + 2] = (uint8_t)(id >> 8);
    msg[addr->len + 3] = (uint8_t)id;
    crypto_blake2b_keyed(out, COOKIE_LEN, secret, 32, msg, (size_t)addr->len + 4);
}

static void
cookie_make(struct nc_server *srv, const struct nc_addr *addr, uint32_t id,
            uint8_t out[COOKIE_LEN])
{
    cookie_with(srv->secret_cur, addr, id, out);
}

static int
cookie_check(struct nc_server *srv, const struct nc_addr *addr, uint32_t id,
             const uint8_t *cookie, int clen)
{
    uint8_t expect[COOKIE_LEN];

    if (clen != COOKIE_LEN)
        return 0;
    cookie_with(srv->secret_cur, addr, id, expect);
    if (crypto_verify16(expect, cookie) == 0)
        return 1;
    if (srv->have_prev) {
        cookie_with(srv->secret_prev, addr, id, expect);
        if (crypto_verify16(expect, cookie) == 0)
            return 1;
    }
    return 0;
}

static void
cookie_rotate(struct nc_server *srv, uint32_t now_ms)
{
    uint32_t elapsed, interval;
    int steps;

    if (!srv->rotate_inited) {
        srv->last_rotate_ms = now_ms;
        srv->rotate_inited = 1;
        return;
    }
    interval = srv->cfg.cookie_rotate_ms;
    elapsed = (uint32_t)(now_ms - srv->last_rotate_ms);
    if (elapsed < interval)
        return;

    /* Rotate once per elapsed interval, not once per call, so an idle server
     * does not keep an old cookie alive across many intervals (H-030). Two
     * rotations retire both the current and the previous secret, which is the
     * longest any cookie can span, so a longer gap needs no more work. */
    steps = (int)(elapsed / interval);
    if (steps > 2)
        steps = 2;

    while (steps-- > 0) {
        uint8_t fresh[32];

        /* Draw the new secret first and commit only when it succeeds. A failed
         * draw leaves both secrets and the timer untouched, so the window does
         * not silently extend and the next call retries (H-031). */
        if (fill_random(fresh, 32) != FILL_OK) {
            crypto_wipe(fresh, 32);
            return;
        }
        crypto_wipe(srv->secret_prev, 32);
        memcpy(srv->secret_prev, srv->secret_cur, 32);
        srv->have_prev = 1;
        memcpy(srv->secret_cur, fresh, 32);
        crypto_wipe(fresh, 32);
    }
    srv->last_rotate_ms = now_ms;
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
    /* 0 means "take the default": at most an eighth of the pool from any one
     * source address, and never below one (H-032). */
    if (srv->cfg.max_peers_per_addr <= 0) {
        srv->cfg.max_peers_per_addr = cfg->max_peers / 8;
        if (srv->cfg.max_peers_per_addr < 1)
            srv->cfg.max_peers_per_addr = 1;
    }

    srv->slots = calloc((size_t)cfg->max_peers, sizeof(srv->slots[0]));
    srv->freelist = calloc((size_t)cfg->max_peers, sizeof(srv->freelist[0]));
    srv->ht_cap = next_pow2(cfg->max_peers * 2);
    srv->ht = calloc((size_t)srv->ht_cap, sizeof(srv->ht[0]));
    srv->cht = calloc((size_t)srv->ht_cap, sizeof(srv->cht[0]));
    if (!srv->slots || !srv->freelist || !srv->ht || !srv->cht) {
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
    free(srv->cht);
    crypto_wipe(srv->secret_cur, 32);
    crypto_wipe(srv->secret_prev, 32);
    free(srv);
}

int
nc_server_peer_count(struct nc_server *srv)
{
    return srv ? srv->live : 0;
}

/* Two nc_addr values are the same source when their packed bytes match. The
 * length guards the compare, so a short address never reads past a[len]. */
static int
addr_eq(const struct nc_addr *a, const struct nc_addr *b)
{
    return a->len == b->len && memcmp(a->a, b->a, a->len) == 0;
}

/* Count live peers admitted from one source address, for the per-address cap.
 * Walked only on a cookie-proven INIT, a handshake event, not the hot path. */
static int
peers_from_addr(struct nc_server *srv, const struct nc_addr *from)
{
    int i, n = 0;

    for (i = 0; i < srv->cfg.max_peers; i++)
        if (srv->slots[i].used && addr_eq(&srv->slots[i].addr, from))
            n++;
    return n;
}

static void
reap_slot(struct nc_server *srv, int i)
{
    /* Drop both index entries before the conn is reset: ht by the server id the
     * conn still carries, cht by the client INIT id the slot recorded. Keys are
     * read now because netchan_reset clears the conn's id (H-038). */
    ht_remove(srv->ht, srv->ht_cap, netchan_id(srv->slots[i].conn));
    ht_remove(srv->cht, srv->ht_cap, srv->slots[i].client_id);
    netchan_reset(srv->slots[i].conn, 1);
    srv->slots[i].used = 0;
    srv->slots[i].client_id = 0;
    memset(&srv->slots[i].addr, 0, sizeof(srv->slots[i].addr));
    srv->freelist[srv->free_top++] = i;
    srv->live--;
}

int
nc_server_feed(struct nc_server *srv, const void *pkt, size_t len,
               const struct nc_addr *from, uint32_t now_ms)
{
    uint32_t id;
    int slot, clen;
    uint8_t cookie[NETCHAN_COOKIE_MAX];
    uint8_t fresh[COOKIE_LEN];

    if (!srv || !pkt || !from)
        return NETCHAN_ERR;
    /* The address comes from the application's socket layer, not the wire, but
     * a transport that reports an unset (len 0) or oversized address must not
     * reach cookie_with, which reads from->a over from->len bytes (H-036). */
    if (from->len == 0 || from->len > NC_ADDR_MAX)
        return NETCHAN_ERR;

    cookie_rotate(srv, now_ms);
    id = netchan_peek_id(pkt, len);

    /* Decide what the datagram is before routing it. A CONNECT_INIT is the only
     * datagram that admits a peer; netchan_peek_cookie returns the cookie length
     * for one and NETCHAN_ERR for anything else. */
    clen = netchan_peek_cookie(pkt, len, cookie, sizeof(cookie));

    if (clen < 0) {
        /* Not an INIT. Route only by the server-minted id the peer's packets
         * carry; an unknown id is a stray or a spoof and is dropped. */
        slot = ht_find(srv->ht, srv->ht_cap, id);
        if (slot >= 0 && srv->slots[slot].used)
            netchan_feed(srv->slots[slot].conn, pkt, len, from, now_ms);
        return 0;
    }

    /* An INIT below the floor is dropped before it can draw a larger challenge,
     * so the server is never an amplifier (H-033). The client always pads. */
    if (len < NETCHAN_INIT_MIN_BYTES)
        return 0;

    /* A retransmitted INIT from a client already admitted (same INIT id) is
     * routed to that peer only when it comes from the same source address, so a
     * spoofed INIT carrying a known id cannot reach the peer or refresh its idle
     * timer (H-037). The INIT id, not the server id, keys this lookup (H-038). */
    slot = ht_find(srv->cht, srv->ht_cap, id);
    if (slot >= 0 && srv->slots[slot].used) {
        if (addr_eq(&srv->slots[slot].addr, from))
            netchan_feed(srv->slots[slot].conn, pkt, len, from, now_ms);
        return 0;
    }

    /* A new attempt. Without a cookie bound to this address and this INIT id,
     * challenge and allocate nothing (H-035). */
    if (clen == 0 || !cookie_check(srv, from, id, cookie, clen)) {
        cookie_make(srv, from, id, fresh);
        chal_enqueue(srv, from, id, fresh);
        return 0;
    }

    /* Cap live peers from one source address so a single address that completes
     * one cookie round trip cannot take the whole pool (H-032). */
    if (peers_from_addr(srv, from) >= srv->cfg.max_peers_per_addr)
        return 0;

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

    /* Keep the slot only if the handshake actually reached CONNECTED. An INIT
     * with a bad version or shape is rejected inside netchan_feed, leaving the
     * conn in NEW, and a slot pinned there is never reaped (H-029). Release it
     * and drop. */
    if (netchan_state(srv->slots[slot].conn) != NETCHAN_STATE_CONNECTED) {
        netchan_reset(srv->slots[slot].conn, 1);
        srv->freelist[srv->free_top++] = slot;
        return 0;
    }
    srv->slots[slot].used = 1;
    srv->slots[slot].client_id = id;
    srv->slots[slot].addr = *from;
    srv->live++;
    /* Index by both keys: the server id for the established path, the client
     * INIT id for retransmit dedup, both O(1) (H-038). */
    ht_insert(srv->ht, srv->ht_cap, netchan_id(srv->slots[slot].conn), slot);
    ht_insert(srv->cht, srv->ht_cap, id, slot);
    return 0;
}

/* Emit the next queued cookie challenge, a connless datagram. Skips an entry
 * that does not fit buflen. Returns its length, or 0 when the ring is empty. */
static size_t
send_one_chal(struct nc_server *srv, void *buf, size_t buflen, struct nc_addr *to)
{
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
    return 0;
}

/* Emit the next peer datagram, round-robin from send_cursor so no peer starves.
 * Returns its length, or 0 when no peer has output. */
static size_t
send_one_peer(struct nc_server *srv, void *buf, size_t buflen,
              struct nc_addr *to, uint32_t now_ms)
{
    int k, n = srv->cfg.max_peers;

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

size_t
nc_server_send_next(struct nc_server *srv, void *buf, size_t buflen,
                    struct nc_addr *to, uint32_t now_ms)
{
    size_t m;

    if (!srv)
        return 0;

    /* Interleave challenges with peer output, alternating which is tried first
     * each datagram and falling back to the other, so a flood of challenges can
     * never sit in front of an established peer's traffic and challenges still
     * drain when peers are quiet (H-034). */
    if (srv->send_prefer_chal) {
        m = send_one_chal(srv, buf, buflen, to);
        if (m == 0)
            m = send_one_peer(srv, buf, buflen, to, now_ms);
    } else {
        m = send_one_peer(srv, buf, buflen, to, now_ms);
        if (m == 0)
            m = send_one_chal(srv, buf, buflen, to);
    }
    if (m > 0)
        srv->send_prefer_chal = !srv->send_prefer_chal;
    return m;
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
