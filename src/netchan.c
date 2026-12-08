/* netchan.c : multiplexed UDP channels for game networking */

#ifdef _WIN32
/* rand_s() sits behind this in <stdlib.h>, and it has to be defined before
 * anything pulls that header in. */
#  define _CRT_RAND_S
#endif

/* syscall(2) sits behind _DEFAULT_SOURCE in glibc's <unistd.h>. Request it
 * before any header is pulled in, so a strict -std=c11 build still sees the
 * prototype. A build that already asked for _GNU_SOURCE needs nothing here. */
#if defined(__linux__) && !defined(_DEFAULT_SOURCE) && !defined(_GNU_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif

#include "netchan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Monotonic clock: clock_gettime on POSIX, GetTickCount64 on Windows. */
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <time.h>
#endif

/* getrandom(2) is reached through the raw syscall so no particular libc
 * version or <sys/random.h> is required; it works where /dev is not mounted. */
#if defined(__linux__) && !defined(NETCHAN_NO_OS_RANDOM)
#  include <unistd.h>
#  include <sys/syscall.h>
#endif

/****************************************************************
 * Internal constants
 ****************************************************************/

#define NC_VERSION          0x03
#define NC_PKT_FLAG_INIT    0x01
#define NC_PKT_FLAG_PKTNUM  0x02
#define NC_HDR_INIT_SIZE    5
#define NC_HDR_FULL_SIZE    7

#define NC_FRAME_PADDING         0x00
#define NC_FRAME_CONNECT_INIT    0x01
#define NC_FRAME_CONNECT_ACCEPT  0x02
#define NC_FRAME_CONNECT_REDIRECT 0x03
#define NC_FRAME_DISCONNECT      0x04
#define NC_FRAME_PING            0x05
#define NC_FRAME_PONG            0x06
#define NC_FRAME_CHANNEL_OPEN    0x07
#define NC_FRAME_CHANNEL_CLOSE   0x08
#define NC_FRAME_DATA            0x09
#define NC_FRAME_ACK             0x0A
#define NC_FRAME_WINDOW_UPDATE   0x0B
#define NC_FRAME_PATH_CHALLENGE  0x0C
#define NC_FRAME_PATH_RESPONSE   0x0D
#define NC_FRAME_CONNECT_COOKIE  0x0E

#define NC_PATH_NONCE_LEN   8
#define NC_MIGRATE_KEY_LEN  16      /* per-connection migration secret (H-004) */

#define NC_MAX_CHANNELS     256
#define NC_EVENT_QUEUE      16
#define NC_CTRL_BUF_SIZE    1024
#define NC_OUTGOING_SLOTS   64
#define NC_RECV_QUEUE       64
#define NC_REORDER_SLOTS    64
#define NC_FRAG_SLOTS       4
#define NC_MAX_FRAGS        32

/* Static memory model: all storage lives in the connection object, which is
 * allocated once at netchan_open. Nothing is allocated or freed during play.
 * These tunables bound that storage; raise them for larger messages or more
 * concurrent channels at the cost of a bigger connection object. */
#define NC_MAX_CHAN         16      /* concurrent channels (channel pool size) */
#define NC_MAX_MSG          2048    /* max buffered message, bytes */
#define NC_POOL_BUFS        64      /* message buffers in the static pool */
#define NC_NOBUF            (-1)    /* "no buffer" sentinel for slot indices */

#define NC_DEFAULT_MTU      1200
/* Below this a fragment payload (mtu - packet header - data header) would
 * wrap and the control flush would underflow, so netchan_config clamps up to
 * it. Chosen to clear the largest handshake/control frame with payload to
 * spare, and to stay under the small MTUs a fragmentation test sets. */
#define NC_MIN_MTU          48
#define NC_DEFAULT_WINDOW   65536
#define NC_DEFAULT_IDLE_MS  30000
#define NC_DEFAULT_RT_MS    100
#define NC_MAX_RT_MS        1000
#define NC_MAX_RT_ATTEMPTS  5
#define NC_CONNECT_RETRY_MS 500
#define NC_CONNECT_RETRIES  5
#define NC_PING_INTERVAL_MS 5000
#define NC_PATH_RETRY_MS    500     /* resend an unanswered path challenge */
#define NC_FRAG_TIMEOUT_MS  10000   /* drop a partial reassembly after this idle */
#define NC_PATH_RETRIES     4       /* then give up on the candidate address */

/****************************************************************
 * Byte I/O helpers
 ****************************************************************/

static void
wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void
wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t
rd16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t
rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

/****************************************************************
 * Time helper
 ****************************************************************/

/*
 * Milliseconds elapsed from a past timestamp to now. Every stamp and every
 * comparison now reads the one clock the caller supplies through
 * netchan_feed, netchan_send_next, and netchan_service, held in c->now_ms, so
 * a stamp is never ahead of now_ms unless the caller's clock runs backward
 * between calls. This clamp is the guard against that: a stamp in the future
 * reads as zero elapsed rather than underflowing an unsigned subtraction into
 * a huge value that would trip a timeout at once.
 */
static uint32_t
nc_ms_since(uint32_t now_ms, uint32_t stamp)
{
    int32_t d = (int32_t)(now_ms - stamp);

    return d < 0 ? 0u : (uint32_t)d;
}

/*
 * A connection id has to be unpredictable enough that a peer cannot guess
 * the next one, and it must differ between two processes that start at the
 * same moment. Nothing is authenticated by it.
 *
 * The core has no crypto dependency and adds no link-time one either, which
 * is why this asks the operating system directly rather than reaching for
 * BCryptGenRandom the way crypto/nc_crypto.c and auth/keystore.c do. Those two
 * derive key material and are already linking a library for it; the core is
 * meant to build with nothing but a compiler. The OS sources, in order:
 *   - Windows: rand_s, which draws from the OS pool.
 *   - Linux: getrandom(2), which works even where /dev is not mounted, then
 *     /dev/urandom as a second try for pre-3.17 kernels.
 *   - macOS and the BSDs: arc4random, from the C library, which cannot fail.
 *   - other POSIX: /dev/urandom.
 * The last-resort mixer below runs only when every OS source failed. It is a
 * best-effort disambiguator, not a cryptographic generator: an id or nonce it
 * produces is guessable by a determined attacker. A deployment that must stand
 * up to that attacker should run the connection under the nc_crypto decorator,
 * which both seals datagrams and carries its own OS-backed RNG.
 */
static uint32_t
nc_random_id(void)
{
    uint32_t id = 0;

#ifdef _WIN32
    unsigned int v;

    if (rand_s(&v) == 0)
        id = (uint32_t)v;
#elif !defined(NETCHAN_NO_OS_RANDOM)
#  if defined(__linux__) && defined(SYS_getrandom)
    if (syscall(SYS_getrandom, &id, sizeof(id), 0) != (long)sizeof(id))
        id = 0;
#  elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
      defined(__NetBSD__) || defined(__DragonFly__)
    arc4random_buf(&id, sizeof(id));
#  endif
    if (id == 0) {
        FILE *f = fopen("/dev/urandom", "r");

        if (f) {
            if (fread(&id, sizeof(id), 1, f) != 1)
                id = 0;
            fclose(f);
        }
    }
#endif

    /*
     * Last resort: a process with no OS entropy at all (no /dev, getrandom
     * refused, rand_s refused). The old fallback called rand() without ever
     * seeding it, so every process produced the identical sequence of ids.
     * Mix several per-process and per-call sources through a splitmix64
     * finalizer instead: the monotonic clock in nanoseconds, a stack address
     * and a code address (two ASLR sources), and a counter so two calls in the
     * same nanosecond still differ. This does not manufacture entropy that the
     * OS would not give; it only keeps the output from repeating and from being
     * a bare clock reading.
     */
    if (id == 0) {
        static uint32_t counter;
        uintptr_t here = (uintptr_t)&id;
        uintptr_t code = (uintptr_t)(void *)&nc_random_id;
        uint64_t x;

#ifdef _WIN32
        x = (uint64_t)GetTickCount64();
#else
        struct timespec ts;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        x = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
        x ^= (uint64_t)here;
        x ^= (uint64_t)code << 1;
        x += 0x9e3779b97f4a7c15ull * (uint64_t)(++counter);
        x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull;
        x ^= x >> 27; x *= 0x94d049bb133111ebull;
        x ^= x >> 31;
        id = (uint32_t)(x ^ (x >> 32));
    }
    if (id == 0)
        id = 1;
    return id;
}

/*
 * An 8-byte path-validation nonce. It stands between a connection and an
 * attacker who spoofs a source address, so it must be unguessable; it draws
 * from the same source as a connection id, two words of it.
 */
static void
nc_random_nonce(uint8_t out[NC_PATH_NONCE_LEN])
{
    uint32_t a = nc_random_id();
    uint32_t b = nc_random_id();

    out[0] = (uint8_t)(a >> 24); out[1] = (uint8_t)(a >> 16);
    out[2] = (uint8_t)(a >> 8);  out[3] = (uint8_t)a;
    out[4] = (uint8_t)(b >> 24); out[5] = (uint8_t)(b >> 16);
    out[6] = (uint8_t)(b >> 8);  out[7] = (uint8_t)b;
}

/* Fill a buffer with random bytes from the same source as nc_random_id, four
 * bytes at a time. Used for the per-connection migration secret, which must be
 * unpredictable to a party that has not seen the handshake. */
static void
nc_random_bytes(uint8_t *out, size_t len)
{
    size_t i = 0;

    while (i < len) {
        uint32_t w = nc_random_id();
        size_t n = len - i < 4 ? len - i : 4;
        size_t j;

        for (j = 0; j < n; j++)
            out[i + j] = (uint8_t)(w >> (8 * j));
        i += n;
    }
}

/*
 * SipHash-2-4: a small keyed pseudo-random function, used as a MAC over the
 * migration nonce. The core authenticates the migration gate with it rather
 * than linking a crypto library; confidentiality and full datagram integrity
 * remain the nc_crypto decorator's job. See HARDEN/DESIGN-migration-key.md.
 */
static uint64_t
nc_rotl64(uint64_t x, int b)
{
    return (x << b) | (x >> (64 - b));
}

static uint64_t
nc_siphash(const uint8_t key[NC_MIGRATE_KEY_LEN],
           const uint8_t *in, size_t inlen)
{
    uint64_t k0 = 0, k1 = 0;
    uint64_t v0, v1, v2, v3;
    uint64_t b;
    size_t i;
    int r;

    for (i = 0; i < 8; i++) {
        k0 |= (uint64_t)key[i] << (8 * i);
        k1 |= (uint64_t)key[8 + i] << (8 * i);
    }
    v0 = 0x736f6d6570736575ull ^ k0;
    v1 = 0x646f72616e646f6dull ^ k1;
    v2 = 0x6c7967656e657261ull ^ k0;
    v3 = 0x7465646279746573ull ^ k1;

#define NC_SIPROUND                                             \
    do {                                                        \
        v0 += v1; v1 = nc_rotl64(v1, 13); v1 ^= v0;             \
        v0 = nc_rotl64(v0, 32);                                 \
        v2 += v3; v3 = nc_rotl64(v3, 16); v3 ^= v2;             \
        v0 += v3; v3 = nc_rotl64(v3, 21); v3 ^= v0;             \
        v2 += v1; v1 = nc_rotl64(v1, 17); v1 ^= v2;             \
        v2 = nc_rotl64(v2, 32);                                 \
    } while (0)

    b = (uint64_t)inlen << 56;
    for (i = 0; i + 8 <= inlen; i += 8) {
        uint64_t m = 0;
        int j;

        for (j = 0; j < 8; j++)
            m |= (uint64_t)in[i + j] << (8 * j);
        v3 ^= m;
        NC_SIPROUND; NC_SIPROUND;
        v0 ^= m;
    }
    for (r = 0; i + (size_t)r < inlen; r++)
        b |= (uint64_t)in[i + r] << (8 * r);
    v3 ^= b;
    NC_SIPROUND; NC_SIPROUND;
    v0 ^= b;
    v2 ^= 0xff;
    NC_SIPROUND; NC_SIPROUND; NC_SIPROUND; NC_SIPROUND;

#undef NC_SIPROUND
    return v0 ^ v1 ^ v2 ^ v3;
}

/* Write the migration proof for a nonce: SipHash(migrate_key, nonce), 8 bytes
 * little-endian. Challenger and responder compute it the same way. */
static void
nc_migrate_proof(const uint8_t key[NC_MIGRATE_KEY_LEN],
                 const uint8_t nonce[NC_PATH_NONCE_LEN],
                 uint8_t out[NC_PATH_NONCE_LEN])
{
    uint64_t mac = nc_siphash(key, nonce, NC_PATH_NONCE_LEN);
    int i;

    for (i = 0; i < 8; i++)
        out[i] = (uint8_t)(mac >> (8 * i));
}

/****************************************************************
 * Internal structures
 ****************************************************************/

struct nc_outgoing {
    uint16_t seq;
    int      buf;    /* pool index, NC_NOBUF when empty */
    size_t   len;
    uint32_t sent_ms;
    uint8_t  attempts;
    uint8_t  frag_sent;
    uint8_t  frag_total;
    uint8_t  active;
};

struct nc_recv_entry {
    int      buf;    /* pool index, NC_NOBUF when empty */
    size_t   len;
};

struct nc_reorder {
    uint16_t seq;
    int      buf;    /* pool index, NC_NOBUF when empty */
    size_t   len;
    uint8_t  valid;
};

struct nc_frag_asm {
    uint16_t seq;
    uint8_t  total;
    uint8_t  have;
    uint32_t bitmask;
    int      buf;    /* pool index for the reassembly scratch, NC_NOBUF when empty */
    size_t   offsets[NC_MAX_FRAGS];
    uint32_t last_ms;  /* clock at the last fragment seen, for the stale reaper */
    uint8_t  active;
};

struct netchan_chan {
    struct netchan_conn *conn;
    uint8_t  id;
    int      type;
    int      dir;
    int      role; // 0 = sender, 1 = receiver (local perspective)
    int      state;
    char     content_type[64];

    /* sender state */
    uint16_t send_seq;
    uint32_t send_window;
    uint32_t bytes_in_flight;
    struct nc_outgoing outgoing[NC_OUTGOING_SLOTS];
    int      out_head, out_tail;

    /* receiver state */
    uint16_t recv_seq;
    uint8_t  recv_started;  /* set once recv_seq has advanced, so ack_seq
                             * (recv_seq - 1) stays correct across the 16-bit
                             * wrap and is never sent before the first in-order
                             * delivery (H-008) */
    uint32_t recv_window;
    uint32_t recv_buffered;
    struct nc_recv_entry recv_queue[NC_RECV_QUEUE];
    int      rq_head, rq_tail;
    struct nc_reorder reorder[NC_REORDER_SLOTS];
#ifndef NETCHAN_NO_REASSEMBLY
    struct nc_frag_asm frags[NC_FRAG_SLOTS];
#endif
    uint8_t  need_ack;
    uint16_t ack_seq;
    uint8_t  need_window_update;
    uint8_t  ev_data_pending;  /* an EV_DATA for this channel is already queued;
                                * coalesce further ones so a data burst cannot
                                * flood the event ring (H-010) */

    /* stats counters */
    uint32_t msgs_sent;
    uint32_t msgs_acked;
    uint32_t retransmissions;
    uint32_t msgs_recv;
};

struct netchan_conn {
    uint32_t local_id;
    uint32_t remote_id;
    int      server;
    int      state;
    struct nc_addr peer_addr;
    uint16_t next_pkt_num;
    uint32_t now_ms;
    uint32_t last_recv_ms;
    uint32_t last_send_ms;
    uint32_t connect_sent_ms;
    uint8_t  connect_attempts;
    uint32_t ping_sent_ms;
    uint32_t ping_opaque;

    /* return-routability of a candidate peer address. A datagram from an
     * address other than peer_addr is not trusted on sight; the core challenges
     * the candidate with an unguessable nonce and only adopts it once the nonce
     * comes back. path_addr.len == 0 means no validation is in flight. */
    struct nc_addr path_addr;
    uint8_t  path_nonce[NC_PATH_NONCE_LEN];
    uint8_t  path_pending;      /* a challenge is queued to send */
    uint8_t  path_attempts;
    uint32_t path_sent_ms;

    /* Per-connection migration secret, established in the handshake (the server
     * mints it at accept, the client reads it from CONNECT_ACCEPT) and never
     * sent again. The migration gate proves knowledge of it instead of merely
     * echoing the challenge nonce, so a party that has seen only a mid-session
     * datagram (it knows conn_id but not this key) cannot move the session. See
     * HARDEN/DESIGN-migration-key.md (H-004). */
    uint8_t  migrate_key[NC_MIGRATE_KEY_LEN];
    uint8_t  migrate_key_set;

    /* server side: the handoff target of an in-flight redirect, kept so the
     * service routine can rebuild the frame on each retransmit. The retransmit
     * timer and cap reuse connect_sent_ms and connect_attempts, which a
     * REDIRECTING connection is no longer using for the connect handshake. */
    struct nc_addr redirect_to;
    uint32_t redirect_new_id;
    /* client side: one redirect is acted on once, so a retransmitted frame does
     * not raise the event again. */
    uint8_t  redirect_seen;

    /* client side: a return-routability cookie to echo on CONNECT_INIT. Empty
     * until a server challenges with CONNECT_COOKIE; the core then resends INIT
     * carrying it. The core shuttles the bytes and never interprets them; the
     * server side that mints and checks them is the nc_server admission layer. */
    uint8_t  cookie[NETCHAN_COOKIE_MAX];
    uint8_t  cookie_len;

    uint32_t rtt_ms;
    uint32_t rtt_min_ms;
    uint32_t pkts_sent;
    uint32_t pkts_recv;
    uint32_t frags_dropped;   /* fragments dropped unreassembled (see the
                               * NETCHAN_NO_REASSEMBLY build option) */
    struct netchan_cfg cfg;

    struct netchan_chan *channels[NC_MAX_CHANNELS];
    uint8_t next_chan_id;

    /* Sizing captured at open, so a reset can rebuild the layout without the
     * caller passing it again. The channel pool, the buffer-index stack, and
     * the buffer store all live in one trailing block after this struct (see
     * nc_compute_layout); the pointers below bind to it. This is what lets a
     * shard size a connection for the players it chose to support rather than
     * a compile-time maximum. */
    int     pool_bufs;      /* message buffers in the pool */
    size_t  max_msg;        /* bytes per buffer, and the max buffered message */
    int     max_chan;       /* channel pool capacity */

    /* channel pool: channels[] entries point into chan_pool, no per-open alloc.
     * chan_used[i] marks chan_pool[i] taken. Both point into the trailing block
     * and hold max_chan entries. */
    struct netchan_chan *chan_pool;
    uint8_t *chan_used;

    /* message-buffer pool: pool_bufs fixed-size buffers of max_msg bytes in
     * pool_store, borrowed by the slots above. pool_free is a stack of the
     * available indices. Both point into the trailing block. */
    int     *pool_free;
    int      pool_free_top;
    uint8_t *pool_store;

    struct netchan_event events[NC_EVENT_QUEUE];
    int ev_head, ev_tail;
    uint8_t disconnect_pending;  /* a DISCONNECTED must still be delivered;
                                  * netchan_poll surfaces it once after the ring
                                  * drains, so a full ring cannot swallow the one
                                  * event the caller needs to reap (H-010) */

    uint8_t ctrl_buf[NC_CTRL_BUF_SIZE];
    size_t  ctrl_len;
};

/* Layout of the trailing block that follows struct netchan_conn in the same
 * allocation. Computed once from the sizing, used both to size the allocation
 * and to bind the pointers above. */
struct nc_layout {
    size_t chan_pool_off;
    size_t pool_free_off;
    size_t chan_used_off;
    size_t pool_store_off;
    size_t total;
};

#define NC_ALIGN_UP(v, a)  (((v) + ((a) - 1)) & ~((size_t)(a) - 1))

static void
nc_compute_layout(struct nc_layout *L, int max_chan, int pool_bufs,
                  size_t max_msg)
{
    size_t off = sizeof(struct netchan_conn);

    /* Regions in descending alignment so each starts aligned: the channel
     * structs (pointers inside) first, then the int index stack, then the
     * byte arrays. */
    off = NC_ALIGN_UP(off, _Alignof(struct netchan_chan));
    L->chan_pool_off = off;
    off += (size_t)max_chan * sizeof(struct netchan_chan);

    off = NC_ALIGN_UP(off, _Alignof(int));
    L->pool_free_off = off;
    off += (size_t)pool_bufs * sizeof(int);

    L->chan_used_off = off;
    off += (size_t)max_chan;

    L->pool_store_off = off;
    off += (size_t)pool_bufs * max_msg;

    L->total = off;
}

static void
conn_bind_pools(struct netchan_conn *c)
{
    struct nc_layout L;
    uint8_t *base = (uint8_t *)c;

    nc_compute_layout(&L, c->max_chan, c->pool_bufs, c->max_msg);
    c->chan_pool  = (struct netchan_chan *)(void *)(base + L.chan_pool_off);
    c->pool_free  = (int *)(void *)(base + L.pool_free_off);
    c->chan_used  = base + L.chan_used_off;
    c->pool_store = base + L.pool_store_off;
}

/****************************************************************
 * Message-buffer pool -- fixed buffers, borrowed at run time,
 * allocated once with the connection.
 ****************************************************************/

static void
pool_init(struct netchan_conn *c)
{
    for (int i = 0; i < c->pool_bufs; i++)
        c->pool_free[i] = i;
    c->pool_free_top = c->pool_bufs;
}

static int
pool_get(struct netchan_conn *c)
{
    if (c->pool_free_top == 0)
        return NC_NOBUF;
    return c->pool_free[--c->pool_free_top];
}

static void
pool_put(struct netchan_conn *c, int idx)
{
    if (idx == NC_NOBUF)
        return;
    c->pool_free[c->pool_free_top++] = idx;
}

/*
 * Speculative receive buffering (out-of-order reorder slots) may take at most
 * half the pool, so a peer that floods a channel with out-of-order reliable
 * frames cannot drain every buffer and starve the local send path (H-006). The
 * reserved half stays available to netchan_chan_write and to in-order delivery.
 */
static int
pool_may_speculate(struct netchan_conn *c)
{
    return c->pool_free_top > c->pool_bufs / 2;
}

static uint8_t *
pool_ptr(struct netchan_conn *c, int idx)
{
    return c->pool_store + (size_t)idx * c->max_msg;
}

/****************************************************************
 * Event queue
 ****************************************************************/

static void
ev_push(struct netchan_conn *c, int type, struct netchan_chan *ch)
{
    int next;

    /* Coalesce data events: EV_DATA only says "this channel has data to read",
     * which the caller answers by draining the channel, so one queued per
     * channel is enough. Suppressing the rest keeps a data burst from filling
     * the ring and crowding out lifecycle events (H-010). The flag is cleared
     * when the event is polled. */
    if (type == NETCHAN_EV_DATA && ch && ch->ev_data_pending)
        return;

    next = (c->ev_tail + 1) % NC_EVENT_QUEUE;
    if (next == c->ev_head)
        return;
    memset(&c->events[c->ev_tail], 0, sizeof(c->events[0]));
    c->events[c->ev_tail].type = type;
    c->events[c->ev_tail].ch = ch;
    c->ev_tail = next;
    /* Set the flag only after the push lands, or a dropped event would
     * suppress every later EV_DATA for this channel forever. */
    if (type == NETCHAN_EV_DATA && ch)
        ch->ev_data_pending = 1;
}

static void
ev_push_redirect(struct netchan_conn *c, const struct nc_addr *addr,
                 uint32_t conn_id)
{
    int next = (c->ev_tail + 1) % NC_EVENT_QUEUE;
    if (next == c->ev_head)
        return;
    memset(&c->events[c->ev_tail], 0, sizeof(c->events[0]));
    c->events[c->ev_tail].type = NETCHAN_EV_REDIRECT;
    c->events[c->ev_tail].redirect_addr = *addr;
    c->events[c->ev_tail].redirect_conn_id = conn_id;
    c->ev_tail = next;
}

/****************************************************************
 * Control frame queue -- append serialized frames for next send
 ****************************************************************/

static uint8_t *
ctrl_reserve(struct netchan_conn *c, size_t n)
{
    uint8_t *p;

    if (c->ctrl_len + n > NC_CTRL_BUF_SIZE)
        return NULL;
    p = c->ctrl_buf + c->ctrl_len;
    c->ctrl_len += n;
    return p;
}

/****************************************************************
 * Frame encoding
 ****************************************************************/

/* INIT is [0x01][local_id: u32][version][cookie_len][cookie...]. A cold INIT
 * carries cookie_len 0; once a server has challenged, the client echoes the
 * cookie so the server can prove the client receives at its claimed address
 * before allocating anything. */
static void
ctrl_connect_init(struct netchan_conn *c)
{
    size_t frame = (size_t)(7 + c->cookie_len);
    size_t floor = NETCHAN_INIT_MIN_BYTES - NC_HDR_INIT_SIZE;
    uint8_t *p = ctrl_reserve(c, frame);
    if (!p) return;
    p[0] = NC_FRAME_CONNECT_INIT;
    wr32(p + 1, c->local_id);
    p[5] = NC_VERSION;
    p[6] = c->cookie_len;
    if (c->cookie_len)
        memcpy(p + 7, c->cookie, c->cookie_len);
    /* Pad the datagram up to NETCHAN_INIT_MIN_BYTES so a cold INIT is never
     * smaller than the challenge it draws. The server drops a short INIT, so a
     * spoofed-source flood cannot use the server as an amplifier (H-033). The
     * padding is NC_FRAME_PADDING bytes, which the peer's parser skips. Only
     * the INIT is queued while connecting, so this sizes the whole datagram. */
    if (frame < floor) {
        uint8_t *q = ctrl_reserve(c, floor - frame);
        if (q)
            memset(q, NC_FRAME_PADDING, floor - frame);
    }
}

static void
ctrl_connect_accept(struct netchan_conn *c)
{
    uint8_t *p = ctrl_reserve(c, 10 + NC_MIGRATE_KEY_LEN);
    if (!p) return;
    p[0] = NC_FRAME_CONNECT_ACCEPT;
    wr32(p + 1, c->local_id);
    p[5] = NC_VERSION;
    wr32(p + 6, c->cfg.idle_timeout_ms);
    /* The migration secret rides the accept and nowhere else; the server minted
     * it in netchan_accept before the first send (H-004). */
    memcpy(p + 10, c->migrate_key, NC_MIGRATE_KEY_LEN);
}

/* The wire frame is [0x03][new_id: u32][packed nc_addr], and the packed address
 * is exactly [type][ip][port(BE)], the same bytes process_connect_redirect
 * reads back, so the body after new_id is a straight copy of to->a. */
static void
ctrl_connect_redirect(struct netchan_conn *c, uint32_t new_id,
                      const struct nc_addr *to)
{
    uint8_t *p = ctrl_reserve(c, (size_t)(5 + to->len));
    if (!p) return;
    p[0] = NC_FRAME_CONNECT_REDIRECT;
    wr32(p + 1, new_id);
    memcpy(p + 5, to->a, to->len);
}

static void
ctrl_disconnect(struct netchan_conn *c, uint16_t reason)
{
    uint8_t *p = ctrl_reserve(c, 3);
    if (!p) return;
    p[0] = NC_FRAME_DISCONNECT;
    wr16(p + 1, reason);
}

static void
ctrl_ping(struct netchan_conn *c, uint32_t opaque)
{
    uint8_t *p = ctrl_reserve(c, 5);
    if (!p) return;
    p[0] = NC_FRAME_PING;
    wr32(p + 1, opaque);
}

static void
ctrl_pong(struct netchan_conn *c, uint32_t opaque)
{
    uint8_t *p = ctrl_reserve(c, 5);
    if (!p) return;
    p[0] = NC_FRAME_PONG;
    wr32(p + 1, opaque);
}

static void
ctrl_path_response(struct netchan_conn *c, const uint8_t nonce[NC_PATH_NONCE_LEN])
{
    uint8_t *p = ctrl_reserve(c, 1 + NC_PATH_NONCE_LEN);
    if (!p) return;
    p[0] = NC_FRAME_PATH_RESPONSE;
    memcpy(p + 1, nonce, NC_PATH_NONCE_LEN);
}

static void
ctrl_channel_open(struct netchan_conn *c, struct netchan_chan *ch)
{
    size_t ct_len = strlen(ch->content_type);
    uint8_t *p;

    if (ct_len > 63) ct_len = 63;
    p = ctrl_reserve(c, 5 + ct_len);
    if (!p) return;
    p[0] = NC_FRAME_CHANNEL_OPEN;
    p[1] = ch->id;
    p[2] = (uint8_t)ch->type;
    p[3] = (uint8_t)ch->dir;
    p[4] = (uint8_t)ct_len;
    memcpy(p + 5, ch->content_type, ct_len);
}

static void
ctrl_channel_close(struct netchan_conn *c, uint8_t chan_id, uint16_t error)
{
    uint8_t *p = ctrl_reserve(c, 4);
    if (!p) return;
    p[0] = NC_FRAME_CHANNEL_CLOSE;
    p[1] = chan_id;
    wr16(p + 2, error);
}

static void
ctrl_window_update(struct netchan_conn *c, uint8_t chan_id, uint32_t window)
{
    uint8_t *p = ctrl_reserve(c, 6);
    if (!p) return;
    p[0] = NC_FRAME_WINDOW_UPDATE;
    p[1] = chan_id;
    wr32(p + 2, window);
}

/****************************************************************
 * Channel helpers
 ****************************************************************/

static size_t
max_frag_payload(struct netchan_conn *c)
{
    /* packet header (7) + data frame header (8) */
    return c->cfg.mtu - NC_HDR_FULL_SIZE - 8;
}

/* Reset every slot's pool index to "empty" after a zeroing memset, so that a
 * cleared slot never looks like it owns pool buffer 0. */
static void
chan_reset_bufs(struct netchan_chan *ch)
{
    for (int i = 0; i < NC_OUTGOING_SLOTS; i++)
        ch->outgoing[i].buf = NC_NOBUF;
    for (int i = 0; i < NC_RECV_QUEUE; i++)
        ch->recv_queue[i].buf = NC_NOBUF;
    for (int i = 0; i < NC_REORDER_SLOTS; i++)
        ch->reorder[i].buf = NC_NOBUF;
#ifndef NETCHAN_NO_REASSEMBLY
    for (int i = 0; i < NC_FRAG_SLOTS; i++)
        ch->frags[i].buf = NC_NOBUF;
#endif
}

static struct netchan_chan *
chan_new(struct netchan_conn *c, uint8_t id, int type, int dir,
        int role, const char *content_type)
{
    struct netchan_chan *ch;
    int slot = -1;

    for (int i = 0; i < c->max_chan; i++) {
        if (!c->chan_used[i]) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return NULL; /* channel pool exhausted */

    ch = &c->chan_pool[slot];
    memset(ch, 0, sizeof(*ch));
    chan_reset_bufs(ch);
    c->chan_used[slot] = 1;

    ch->conn = c;
    ch->id = id;
    ch->type = type;
    ch->dir = dir;
    ch->role = role;
    ch->state = 0; /* opening */
    if (content_type)
        snprintf(ch->content_type, sizeof(ch->content_type), "%s", content_type);
    ch->send_window = 0;
    ch->recv_window = c->cfg.chan_window;
    c->channels[id] = ch;
    return ch;
}

static void
chan_free(struct netchan_chan *ch)
{
    struct netchan_conn *c;

    if (!ch) return;
    c = ch->conn;
    for (int i = 0; i < NC_OUTGOING_SLOTS; i++) {
        if (ch->outgoing[i].active)
            pool_put(c, ch->outgoing[i].buf);
    }
    for (int i = 0; i < NC_RECV_QUEUE; i++)
        pool_put(c, ch->recv_queue[i].buf);
    for (int i = 0; i < NC_REORDER_SLOTS; i++)
        pool_put(c, ch->reorder[i].buf);
#ifndef NETCHAN_NO_REASSEMBLY
    for (int i = 0; i < NC_FRAG_SLOTS; i++)
        pool_put(c, ch->frags[i].buf);
#endif
    if (c) {
        c->channels[ch->id] = NULL;
        c->chan_used[ch - c->chan_pool] = 0;
    }
}

static int
chan_recv_enqueue(struct netchan_chan *ch, const uint8_t *data, size_t len)
{
    int next = (ch->rq_tail + 1) % NC_RECV_QUEUE;
    int b;

    if (next == ch->rq_head)
        return NETCHAN_ERR;
    if (len > ch->conn->max_msg)
        return NETCHAN_ERR_TOOBIG;
    b = pool_get(ch->conn);
    if (b == NC_NOBUF)
        return NETCHAN_ERR_NOMEM;
    memcpy(pool_ptr(ch->conn, b), data, len);
    ch->recv_queue[ch->rq_tail].buf = b;
    ch->recv_queue[ch->rq_tail].len = len;
    ch->rq_tail = next;
    ch->recv_buffered += len;
    ch->msgs_recv++;
    return NETCHAN_OK;
}

static void
chan_deliver_reordered(struct netchan_chan *ch)
{
    for (;;) {
        int slot = ch->recv_seq % NC_REORDER_SLOTS;
        struct nc_reorder *r = &ch->reorder[slot];
        if (!r->valid || r->seq != ch->recv_seq)
            break;
        /* Stop if it cannot be stored right now; keep this slot and the ones
         * behind it for a later drain rather than dropping them (H-002). */
        if (chan_recv_enqueue(ch, pool_ptr(ch->conn, r->buf), r->len) != NETCHAN_OK)
            break;
        ev_push(ch->conn, NETCHAN_EV_DATA, ch);
        pool_put(ch->conn, r->buf);
        r->buf = NC_NOBUF;
        r->valid = 0;
        ch->recv_seq++;
        ch->recv_started = 1;
    }
}

/****************************************************************
 * Fragment reassembly
 ****************************************************************/

#ifndef NETCHAN_NO_REASSEMBLY
static struct nc_frag_asm *
frag_find(struct netchan_chan *ch, uint16_t seq)
{
    for (int i = 0; i < NC_FRAG_SLOTS; i++) {
        if (ch->frags[i].active && ch->frags[i].seq == seq)
            return &ch->frags[i];
    }
    return NULL;
}

static struct nc_frag_asm *
frag_alloc(struct netchan_chan *ch, uint16_t seq, uint8_t total)
{
    if (total > NC_MAX_FRAGS)
        return NULL;
    for (int i = 0; i < NC_FRAG_SLOTS; i++) {
        if (!ch->frags[i].active) {
            struct nc_frag_asm *f = &ch->frags[i];
            int b = pool_get(ch->conn);
            if (b == NC_NOBUF)
                return NULL;
            memset(f, 0, sizeof(*f));
            f->seq = seq;
            f->total = total;
            f->active = 1;
            f->buf = b;
            f->last_ms = ch->conn->now_ms;
            return f;
        }
    }
    return NULL;
}

static void
frag_free(struct netchan_chan *ch, struct nc_frag_asm *f)
{
    pool_put(ch->conn, f->buf);
    memset(f, 0, sizeof(*f));
    f->buf = NC_NOBUF;
}
#endif /* NETCHAN_NO_REASSEMBLY */

/****************************************************************
 * Frame processing
 ****************************************************************/

static int
process_connect_init(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint32_t client_id;
    uint8_t version, clen;

    if (len < 7) return NETCHAN_ERR_PROTO;
    if (!c->server) return NETCHAN_ERR_PROTO;
    client_id = rd32(p + 1);
    version = p[5];
    if (version != NC_VERSION) return NETCHAN_ERR_PROTO;
    /* The cookie rides on INIT for the admission layer to check. The core
     * server does not interpret it; it only steps over it. */
    clen = p[6];
    if (len < (size_t)(7 + clen)) return NETCHAN_ERR_PROTO;
    if (c->state == NETCHAN_STATE_NEW) {
        c->remote_id = client_id;
        c->local_id = nc_random_id();
        c->state = NETCHAN_STATE_CONNECTING;
    } else if (c->state == NETCHAN_STATE_CONNECTED &&
               client_id == c->remote_id) {
        /* The client is retransmitting CONNECT_INIT because it never saw our
         * CONNECT_ACCEPT: the accept is a one-shot control frame, so a single
         * lost packet otherwise strands the client in CONNECTING forever.
         * Re-send the accept so the handshake tolerates a dropped accept.
         * Only our established peer qualifies: a stray or spoofed INIT with a
         * different id must not overwrite remote_id, or outgoing packets would
         * carry the wrong conn_id and the real peer would reject them. */
        ctrl_connect_accept(c);
    }
    return 7 + clen;
}

/* A connecting client answers a CONNECT_COOKIE challenge by storing the cookie
 * and resending INIT with it, once per distinct cookie so a retransmitted
 * challenge does not spam. A server, or an established connection, ignores it.
 * The frame is [0x0E][cookie_len][cookie...]. */
static int
process_connect_cookie(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint8_t clen;

    if (len < 2) return NETCHAN_ERR_PROTO;
    clen = p[1];
    if (len < (size_t)(2 + clen)) return NETCHAN_ERR_PROTO;
    if (!c->server && c->state == NETCHAN_STATE_CONNECTING &&
        clen <= NETCHAN_COOKIE_MAX) {
        if (clen != c->cookie_len || memcmp(c->cookie, p + 2, clen) != 0) {
            memcpy(c->cookie, p + 2, clen);
            c->cookie_len = clen;
            ctrl_connect_init(c);
            c->connect_sent_ms = c->now_ms;
        }
    }
    return 2 + clen;
}

static int
process_connect_accept(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint32_t server_id, idle;
    uint8_t version;

    if (len < 10 + NC_MIGRATE_KEY_LEN) return NETCHAN_ERR_PROTO;
    if (c->server) return NETCHAN_ERR_PROTO;
    server_id = rd32(p + 1);
    version = p[5];
    (void)version;
    idle = rd32(p + 6);
    (void)idle;
    /* A server re-sends CONNECT_ACCEPT on a retransmitted INIT, so a client
     * that already connected can see the accept more than once. Processing it
     * again must be idempotent: ignore it once connected, or we would push a
     * second NETCHAN_EV_CONNECTED for one connection. */
    if (c->state == NETCHAN_STATE_CONNECTED)
        return 10 + NC_MIGRATE_KEY_LEN;
    /* Only a client that is mid-handshake may be driven to CONNECTED by an
     * accept. In NEW or CLOSED there is no outstanding INIT, so an accept is
     * unsolicited and must not revive the connection. REDIRECTING is the one
     * other state that waits on an accept (the redirect's new server). */
    if (c->state != NETCHAN_STATE_CONNECTING &&
        c->state != NETCHAN_STATE_REDIRECTING)
        return 10 + NC_MIGRATE_KEY_LEN;
    c->remote_id = server_id;
    /* Store the migration secret the server minted; the migration gate proves
     * knowledge of it (H-004). */
    memcpy(c->migrate_key, p + 10, NC_MIGRATE_KEY_LEN);
    c->migrate_key_set = 1;
    c->state = NETCHAN_STATE_CONNECTED;
    ev_push(c, NETCHAN_EV_CONNECTED, NULL);
    return 10 + NC_MIGRATE_KEY_LEN;
}

static int
process_connect_redirect(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint32_t new_id;
    uint8_t addr_type;
    struct nc_addr a;
    /* A redirect is a server-to-client move; only a connected client acts on
     * it. A server object, or a client not yet connected, consumes the frame
     * but does nothing (H-009). */
    int act = !c->server && c->state == NETCHAN_STATE_CONNECTED;

    if (len < 12) return NETCHAN_ERR_PROTO;
    new_id = rd32(p + 1);
    addr_type = p[5];
    memset(&a, 0, sizeof(a));

    /* The wire frame carries [type][ip][port(BE)], which is exactly the
     * nc_addr UDP packing (see nc_udp.h), so this is a straight copy. */
    if (addr_type == 4) {
        if (len < 12) return NETCHAN_ERR_PROTO;
        a.len = 7;
        a.a[0] = 4;
        memcpy(a.a + 1, p + 6, 4);   /* IPv4 address */
        memcpy(a.a + 5, p + 10, 2);  /* port, big-endian */
        if (act && !c->redirect_seen) {
            ev_push_redirect(c, &a, new_id);
            c->redirect_seen = 1;
        }
        return 12;
    } else if (addr_type == 6) {
        if (len < 24) return NETCHAN_ERR_PROTO;
        a.len = 19;
        a.a[0] = 6;
        memcpy(a.a + 1, p + 6, 16);  /* IPv6 address */
        memcpy(a.a + 17, p + 22, 2); /* port, big-endian */
        if (act && !c->redirect_seen) {
            ev_push_redirect(c, &a, new_id);
            c->redirect_seen = 1;
        }
        return 24;
    }
    return NETCHAN_ERR_PROTO;
}

static int
process_disconnect(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    if (len < 3) return NETCHAN_ERR_PROTO;
    (void)p;
    /*
     * Only a session that still believes it is live has news to report.  A
     * duplicated or replayed datagram carries the same DISCONNECT as the one
     * that ended the session, and nothing here filters those out, so without
     * this the application sees a second NETCHAN_EV_DISCONNECTED for a
     * connection it has already torn down.  A local disconnect is left to
     * finish quietly: the caller ended the session itself and is not waiting
     * to be told, so the state advances and no event is raised.
     */
    switch (c->state) {
    case NETCHAN_STATE_CONNECTING:
    case NETCHAN_STATE_CONNECTED:
        c->state = NETCHAN_STATE_CLOSED;
        c->disconnect_pending = 1;
        break;
    case NETCHAN_STATE_CLOSING:
        c->state = NETCHAN_STATE_CLOSED;
        break;
    default:
        break;
    }
    return 3;
}

static int
process_ping(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint32_t opaque;

    if (len < 5) return NETCHAN_ERR_PROTO;
    opaque = rd32(p + 1);
    ctrl_pong(c, opaque);
    return 5;
}

static int
process_pong(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint32_t opaque;

    if (len < 5) return NETCHAN_ERR_PROTO;
    opaque = rd32(p + 1);
    if (opaque == c->ping_opaque && c->ping_sent_ms) {
        c->rtt_ms = nc_ms_since(c->now_ms, c->ping_sent_ms);
        if (c->rtt_min_ms == 0 || c->rtt_ms < c->rtt_min_ms)
            c->rtt_min_ms = c->rtt_ms;
        c->ping_sent_ms = 0;
    }
    return 5;
}

static int
process_path_challenge(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint8_t proof[NC_PATH_NONCE_LEN];

    if (len < 1 + NC_PATH_NONCE_LEN) return NETCHAN_ERR_PROTO;
    /*
     * Answer with a keyed proof over the nonce, not the nonce itself, so only a
     * party that holds the connection's migration secret can pass the gate.
     * Without the key there is nothing to prove with, so stay silent (H-004).
     *
     * The response rides the control queue, which is flushed to peer_addr. That
     * is deliberate, not the challenge's source: in a single-side migration the
     * responder's peer_addr is the challenger, so the response reaches it, and
     * replying to the datagram source would turn a conn_id holder into a
     * reflector. See HARDEN/DESIGN-migration-key.md.
     */
    if (!c->migrate_key_set)
        return 1 + NC_PATH_NONCE_LEN;
    nc_migrate_proof(c->migrate_key, p + 1, proof);
    ctrl_path_response(c, proof);
    return 1 + NC_PATH_NONCE_LEN;
}

static int
process_path_response(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    uint8_t expect[NC_PATH_NONCE_LEN];

    if (len < 1 + NC_PATH_NONCE_LEN) return NETCHAN_ERR_PROTO;
    /* Adopt the candidate only if the response is the keyed proof over the
     * nonce we sent. An attacker that knows the conn_id but not the migration
     * secret cannot produce it, so echoing the raw nonce no longer passes. A
     * reply with nothing in flight, no key, or a wrong proof is ignored
     * (H-004). */
    if (!c->migrate_key_set || c->path_addr.len == 0)
        return 1 + NC_PATH_NONCE_LEN;
    nc_migrate_proof(c->migrate_key, c->path_nonce, expect);
    if (memcmp(p + 1, expect, NC_PATH_NONCE_LEN) == 0) {
        c->peer_addr = c->path_addr;
        c->path_addr.len = 0;
        c->path_pending = 0;
        c->path_attempts = 0;
    }
    return 1 + NC_PATH_NONCE_LEN;
}

static int
process_channel_open(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    struct netchan_chan *ch;
    uint8_t chan_id, ct_len;
    int type, dir, local_role;
    char ct[64] = {0};

    if (len < 5) return NETCHAN_ERR_PROTO;
    chan_id = p[1];
    type = p[2];
    dir = p[3];
    ct_len = p[4];
    if (len < (size_t)(5 + ct_len)) return NETCHAN_ERR_PROTO;

    /* A channel may only open on an established connection. In NEW or CLOSED
     * there is no session to carry it, so consume and ignore rather than
     * spinning up a channel for an unconnected peer (H-009). */
    if (c->state != NETCHAN_STATE_CONNECTED)
        return 5 + ct_len;

    /* Reject an unknown type or direction rather than letting a stray value
     * fall through to a sender role (H-015). */
    if (type > NETCHAN_STREAM || dir > NETCHAN_DIR_RECV)
        return 5 + ct_len;

    if (c->channels[chan_id]) {
        ctrl_channel_close(c, chan_id, 1);
        return 5 + ct_len;
    }

    /* remote's direction is flipped for us */
    local_role = (dir == NETCHAN_DIR_SEND) ? 1 : 0; /* they send, we recv */
    if (ct_len > 0) {
        size_t n = ct_len < 63 ? ct_len : 63;

        memcpy(ct, p + 5, n);
    }

    ch = chan_new(c, chan_id, type, dir, local_role, ct);
    if (!ch) {
        ctrl_channel_close(c, chan_id, 1);
        return 5 + ct_len;
    }
    ch->state = 1; /* open */

    if (local_role == 1) {
        /* we are receiver: send initial window update */
        ctrl_window_update(c, chan_id, ch->recv_window);
    }

    ev_push(c, NETCHAN_EV_CHAN_OPEN, ch);
    return 5 + ct_len;
}

static int
process_channel_close(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    struct netchan_chan *ch;
    uint8_t chan_id;

    if (len < 4) return NETCHAN_ERR_PROTO;
    chan_id = p[1];
    ch = c->channels[chan_id];
    if (ch) {
        ch->state = 3; /* closed */
        ev_push(c, NETCHAN_EV_CHAN_CLOSE, ch);
    }
    return 4;
}

static int
process_data(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    struct netchan_chan *ch;
    const uint8_t *payload;
    uint16_t seq, data_len;
    uint8_t chan_id, frag_idx, frag_total;

    if (len < 8) return NETCHAN_ERR_PROTO;
    chan_id = p[1];
    seq = rd16(p + 2);
    data_len = rd16(p + 4);
    frag_idx = p[6];
    frag_total = p[7];
    if (len < (size_t)(8 + data_len)) return NETCHAN_ERR_PROTO;
    payload = p + 8;

    ch = c->channels[chan_id];
    if (!ch || ch->role != 1) return 8 + data_len;

    if (ch->type == NETCHAN_UNRELIABLE) {
        if (frag_total <= 1) {
            chan_recv_enqueue(ch, payload, data_len);
            ev_push(c, NETCHAN_EV_DATA, ch);
        } else {
#ifndef NETCHAN_NO_REASSEMBLY
            struct nc_frag_asm *f = frag_find(ch, seq);
            if (!f) f = frag_alloc(ch, seq, frag_total);
            if (f && frag_idx < f->total && !(f->bitmask & (1u << frag_idx))) {
                size_t fp = max_frag_payload(c);
                size_t off = (size_t)frag_idx * fp;
                /* A fragment cannot exceed one fragment payload. Without this
                 * an oversized fragment 0 passes the offset bound below, then
                 * compaction memmoves the next fragment past the buffer. */
                if (data_len <= fp && off + data_len <= c->max_msg) {
                    memcpy(pool_ptr(c, f->buf) + off, payload, data_len);
                    f->offsets[frag_idx] = data_len;
                    f->bitmask |= (1u << frag_idx);
                    f->have++;
                    f->last_ms = c->now_ms;
                    if (f->have == f->total) {
                        /* compact fragments in place, then deliver */
                        uint8_t *base = pool_ptr(c, f->buf);
                        size_t pos = 0;
                        for (int i = 0; i < f->total; i++) {
                            if (pos != (size_t)i * fp)
                                memmove(base + pos, base + i * fp,
                                        f->offsets[i]);
                            pos += f->offsets[i];
                        }
                        chan_recv_enqueue(ch, base, pos);
                        ev_push(c, NETCHAN_EV_DATA, ch);
                        frag_free(ch, f);
                    }
                }
            }
#else
            /* Reassembly compiled out: a fragment cannot be put back together,
             * so it is dropped and counted. The sender avoids this by keeping
             * messages inside one datagram. */
            (void)frag_idx;
            c->frags_dropped++;
#endif
        }
        return 8 + data_len;
    }

    /* reliable datagram */
    if (frag_total <= 1) {
        /* unfragmented */
        if (seq == ch->recv_seq) {
            /* Only advance and acknowledge if the message was actually stored.
             * A full ring or empty pool means not-received, not received: leave
             * recv_seq (and so the ACK below) where it is and let the sender
             * retransmit once the reader has drained. See
             * HARDEN/DESIGN-reliable-backpressure.md. */
            if (chan_recv_enqueue(ch, payload, data_len) == NETCHAN_OK) {
                ev_push(c, NETCHAN_EV_DATA, ch);
                ch->recv_seq++;
                ch->recv_started = 1;
                chan_deliver_reordered(ch);
            }
        } else {
            int16_t diff = (int16_t)(seq - ch->recv_seq);
            if (diff > 0 && diff < NC_REORDER_SLOTS) {
                int slot = seq % NC_REORDER_SLOTS;
                if (!ch->reorder[slot].valid && data_len <= c->max_msg &&
                    pool_may_speculate(c)) {
                    int b = pool_get(c);
                    if (b != NC_NOBUF) {
                        memcpy(pool_ptr(c, b), payload, data_len);
                        ch->reorder[slot].seq = seq;
                        ch->reorder[slot].buf = b;
                        ch->reorder[slot].len = data_len;
                        ch->reorder[slot].valid = 1;
                    }
                }
            }
        }
    } else {
        /* fragmented reliable */
#ifndef NETCHAN_NO_REASSEMBLY
        struct nc_frag_asm *f = frag_find(ch, seq);
        if (!f) f = frag_alloc(ch, seq, frag_total);
        if (f && frag_idx < f->total && !(f->bitmask & (1u << frag_idx))) {
            size_t fp = max_frag_payload(c);
            size_t off = (size_t)frag_idx * fp;
            /* A fragment cannot exceed one fragment payload; see the unreliable
             * path above for why the offset bound alone is not enough. */
            if (data_len <= fp && off + data_len <= c->max_msg) {
                memcpy(pool_ptr(c, f->buf) + off, payload, data_len);
                f->offsets[frag_idx] = data_len;
                f->bitmask |= (1u << frag_idx);
                f->have++;
                f->last_ms = c->now_ms;
                if (f->have == f->total) {
                    /* compact fragments in place */
                    uint8_t *base = pool_ptr(c, f->buf);
                    size_t pos = 0;
                    for (int i = 0; i < f->total; i++) {
                        if (pos != (size_t)i * fp)
                            memmove(base + pos, base + i * fp, f->offsets[i]);
                        pos += f->offsets[i];
                    }
                    /* deliver in order; only advance and ack if stored, so a
                     * full receiver backpressures the sender into retransmit
                     * rather than dropping the message (H-002). */
                    if (seq == ch->recv_seq) {
                        if (chan_recv_enqueue(ch, base, pos) == NETCHAN_OK) {
                            ev_push(c, NETCHAN_EV_DATA, ch);
                            ch->recv_seq++;
                            ch->recv_started = 1;
                            chan_deliver_reordered(ch);
                        }
                    } else {
                        int16_t diff = (int16_t)(seq - ch->recv_seq);
                        if (diff > 0 && diff < NC_REORDER_SLOTS) {
                            int slot = seq % NC_REORDER_SLOTS;
                            if (!ch->reorder[slot].valid && pos <= c->max_msg &&
                                pool_may_speculate(c)) {
                                int b = pool_get(c);
                                if (b != NC_NOBUF) {
                                    memcpy(pool_ptr(c, b), base, pos);
                                    ch->reorder[slot].seq = seq;
                                    ch->reorder[slot].buf = b;
                                    ch->reorder[slot].len = pos;
                                    ch->reorder[slot].valid = 1;
                                }
                            }
                        }
                    }
                    frag_free(ch, f);
                }
            }
        }
#else
        /* Reassembly compiled out: drop the fragment and count it. The reliable
         * stream does not advance past it, which is the documented cost of
         * disabling reassembly on a channel a peer still fragments to. */
        (void)frag_idx;
        c->frags_dropped++;
#endif
    }

    /* Acknowledge the highest in-order sequence received, which is recv_seq - 1
     * with 16-bit wrap. Only once something has been delivered: before the
     * first in-order message recv_seq is still 0 and there is nothing to ack,
     * so a bare recv_seq - 1 would wrongly claim seq 65535. After the wrap past
     * 65535, recv_seq is 0 again but recv_started is set, so the ack correctly
     * reports 65535 rather than 0 (H-008). */
    if (ch->recv_started) {
        ch->need_ack = 1;
        ch->ack_seq = (uint16_t)(ch->recv_seq - 1);
    }
    return 8 + data_len;
}

static int
process_ack(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    struct netchan_chan *ch;
    uint16_t acked_seq;
    uint8_t chan_id;

    if (len < 4) return NETCHAN_ERR_PROTO;
    chan_id = p[1];
    acked_seq = rd16(p + 2);

    ch = c->channels[chan_id];
    if (!ch || ch->role != 0) return 4;

    for (int i = 0; i < NC_OUTGOING_SLOTS; i++) {
        struct nc_outgoing *o = &ch->outgoing[i];
        int16_t diff;

        if (!o->active) continue;
        /* Only an entry that has actually been transmitted can be
         * acknowledged. Without this a forged ACK with a high sequence retires
         * entries the sender has not sent yet, dropping them unsent (H-007). */
        if (o->attempts == 0) continue;
        diff = (int16_t)(o->seq - acked_seq);
        if (diff <= 0) {
            ch->bytes_in_flight -= o->len;
            ch->msgs_acked++;
            pool_put(c, o->buf);
            o->buf = NC_NOBUF;
            o->active = 0;
        }
    }

    /* advance head past cleared slots */
    while (ch->out_head != ch->out_tail &&
           !ch->outgoing[ch->out_head].active)
        ch->out_head = (ch->out_head + 1) % NC_OUTGOING_SLOTS;

    return 4;
}

static int
process_window_update(struct netchan_conn *c, const uint8_t *p, size_t len)
{
    struct netchan_chan *ch;
    uint32_t window;
    uint8_t chan_id;

    if (len < 6) return NETCHAN_ERR_PROTO;
    chan_id = p[1];
    window = rd32(p + 2);

    ch = c->channels[chan_id];
    if (!ch) return 6;

    if (ch->role == 0) {
        ch->send_window = window;
        if (ch->state == 0)
            ch->state = 1; /* first window update = channel accepted */
    }
    return 6;
}

/****************************************************************
 * Packet parsing
 ****************************************************************/

static int
parse_frames(struct netchan_conn *c, const uint8_t *data, size_t len)
{
    size_t pos = 0;

    while (pos < len) {
        int consumed;

        if (data[pos] == NC_FRAME_PADDING) {
            pos++;
            continue;
        }
        switch (data[pos]) {
        case NC_FRAME_CONNECT_INIT:
            consumed = process_connect_init(c, data + pos, len - pos);
            break;
        case NC_FRAME_CONNECT_ACCEPT:
            consumed = process_connect_accept(c, data + pos, len - pos);
            break;
        case NC_FRAME_CONNECT_REDIRECT:
            consumed = process_connect_redirect(c, data + pos, len - pos);
            break;
        case NC_FRAME_DISCONNECT:
            consumed = process_disconnect(c, data + pos, len - pos);
            break;
        case NC_FRAME_PING:
            consumed = process_ping(c, data + pos, len - pos);
            break;
        case NC_FRAME_PONG:
            consumed = process_pong(c, data + pos, len - pos);
            break;
        case NC_FRAME_CHANNEL_OPEN:
            consumed = process_channel_open(c, data + pos, len - pos);
            break;
        case NC_FRAME_CHANNEL_CLOSE:
            consumed = process_channel_close(c, data + pos, len - pos);
            break;
        case NC_FRAME_DATA:
            consumed = process_data(c, data + pos, len - pos);
            break;
        case NC_FRAME_ACK:
            consumed = process_ack(c, data + pos, len - pos);
            break;
        case NC_FRAME_WINDOW_UPDATE:
            consumed = process_window_update(c, data + pos, len - pos);
            break;
        case NC_FRAME_PATH_CHALLENGE:
            consumed = process_path_challenge(c, data + pos, len - pos);
            break;
        case NC_FRAME_CONNECT_COOKIE:
            consumed = process_connect_cookie(c, data + pos, len - pos);
            break;
        case NC_FRAME_PATH_RESPONSE:
            consumed = process_path_response(c, data + pos, len - pos);
            break;
        default:
            return NETCHAN_ERR_PROTO;
        }
        if (consumed < 0) return consumed;
        pos += consumed;
    }
    return NETCHAN_OK;
}

/****************************************************************
 * Connection migration validation
 ****************************************************************/

static int
validate_migration(struct netchan_conn *c, const uint8_t *frames, size_t len)
{
    size_t pos = 0;
    while (pos < len) {
        uint8_t ftype = frames[pos];
        if (ftype == NC_FRAME_DATA && pos + 4 <= len) {
            uint8_t chan_id = frames[pos + 1];
            if (c->channels[chan_id])
                return 1;
        }
        if (ftype == NC_FRAME_ACK && pos + 2 <= len) {
            uint8_t chan_id = frames[pos + 1];
            if (c->channels[chan_id])
                return 1;
        }
        break;
    }
    return 0;
}

/*
 * A datagram arrived from an address other than peer_addr. Before the core
 * trusts it, challenge the candidate so a spoofed source address cannot move
 * the session. Only one validation runs at a time: while a challenge is in
 * flight the slot is owned by that candidate until it answers or its retry
 * budget is spent (netchan_service clears path_addr). A different candidate
 * does not displace it. Were displacement allowed, a holder of the conn_id
 * could rotate source addresses to keep resetting the nonce, so the genuine
 * candidate's echo would never match, and could aim a fresh burst of challenge
 * datagrams at each spoofed address (a reflector). (H-011)
 */
static void
path_challenge_begin(struct netchan_conn *c, const struct nc_addr *cand)
{
    if (c->path_addr.len > 0)
        return;
    c->path_addr = *cand;
    nc_random_nonce(c->path_nonce);
    c->path_pending = 1;
    c->path_attempts = 0;
    c->path_sent_ms = 0;
}

/****************************************************************
 * Public API -- Configuration
 ****************************************************************/

void
netchan_cfg_default(struct netchan_cfg *cfg)
{
    cfg->mtu = NC_DEFAULT_MTU;
    cfg->chan_window = NC_DEFAULT_WINDOW;
    cfg->idle_timeout_ms = NC_DEFAULT_IDLE_MS;
    cfg->retransmit_ms = NC_DEFAULT_RT_MS;
}

/****************************************************************
 * Public API -- Connection lifecycle
 ****************************************************************/

void
netchan_sizing_default(struct netchan_sizing *s)
{
    if (!s) return;
    s->pool_bufs = NC_POOL_BUFS;
    s->max_msg   = NC_MAX_MSG;
    s->max_chan  = NC_MAX_CHAN;
}

/* Fold a caller's sizing onto the defaults: a zero field means "keep the
 * default", so a caller sets only what it wants to change. */
static void
sizing_resolve(struct netchan_sizing *out, const struct netchan_sizing *in)
{
    netchan_sizing_default(out);
    if (in) {
        if (in->pool_bufs > 0) out->pool_bufs = in->pool_bufs;
        if (in->max_msg   > 0) out->max_msg   = in->max_msg;
        if (in->max_chan  > 0) out->max_chan  = in->max_chan;
    }
}

/* A sizing is valid only if every product nc_compute_layout forms, and their
 * running sum, fit in size_t. Without this an overflowing sizing wraps to a
 * small total and the connection is allocated far too small for the pointers
 * bound into it. Each term is checked against the headroom left before it. */
static int
sizing_valid(const struct netchan_sizing *s)
{
    size_t pb, mc, mm, acc;

    if (s->pool_bufs <= 0 || s->max_chan <= 0 || s->max_msg == 0)
        return 0;
    pb = (size_t)s->pool_bufs;
    mc = (size_t)s->max_chan;
    mm = s->max_msg;

    if (mc > SIZE_MAX / sizeof(struct netchan_chan)) return 0;
    if (pb > SIZE_MAX / sizeof(int)) return 0;
    if (pb > SIZE_MAX / mm) return 0;

    acc = sizeof(struct netchan_conn);
    if (mc * sizeof(struct netchan_chan) > SIZE_MAX - acc) return 0;
    acc += mc * sizeof(struct netchan_chan);
    if (pb * sizeof(int) > SIZE_MAX - acc) return 0;
    acc += pb * sizeof(int);
    if (mc > SIZE_MAX - acc) return 0;
    acc += mc;
    if (pb * mm > SIZE_MAX - acc) return 0;
    return 1;
}

/* Initialise a connection in place, for both a fresh allocation and a reset of
 * a pooled one. Everything a connection owns is in the one allocation (this
 * struct and the trailing pool block), so a memset over the whole thing clears
 * it with nothing to free, which is what lets nc_server recycle a slot without
 * touching the heap. The sizing must already match the allocation. */
static void
conn_init(struct netchan_conn *c, int server, int pool_bufs, size_t max_msg,
          int max_chan)
{
    struct nc_layout L;

    nc_compute_layout(&L, max_chan, pool_bufs, max_msg);
    memset(c, 0, L.total);          /* clears the struct and the trailing block */
    c->server = server;
    c->state = NETCHAN_STATE_NEW;
    c->next_chan_id = server ? 1 : 0;
    c->rtt_ms = 100;
    c->pool_bufs = pool_bufs;
    c->max_msg = max_msg;
    c->max_chan = max_chan;
    conn_bind_pools(c);
    pool_init(c);
    netchan_cfg_default(&c->cfg);
}

struct netchan_conn *
netchan_open_sized(int server, const struct netchan_sizing *sizing)
{
    struct netchan_sizing s;
    struct nc_layout L;
    struct netchan_conn *c;

    sizing_resolve(&s, sizing);
    if (!sizing_valid(&s))
        return NULL;
    nc_compute_layout(&L, s.max_chan, s.pool_bufs, s.max_msg);
    c = malloc(L.total);            /* conn_init memsets the whole block */
    if (!c) return NULL;
    conn_init(c, server, s.pool_bufs, s.max_msg, s.max_chan);
    return c;
}

struct netchan_conn *
netchan_open(int server)
{
    return netchan_open_sized(server, NULL);
}

size_t
netchan_footprint(const struct netchan_sizing *sizing)
{
    struct netchan_sizing s;
    struct nc_layout L;

    sizing_resolve(&s, sizing);
    if (!sizing_valid(&s))
        return 0;
    nc_compute_layout(&L, s.max_chan, s.pool_bufs, s.max_msg);
    return L.total;
}

void
netchan_reset(struct netchan_conn *c, int server)
{
    /* The sizing is read back off the connection, so the trailing block the
     * caller already allocated is reused unchanged. */
    if (c)
        conn_init(c, server, c->pool_bufs, c->max_msg, c->max_chan);
}

void
netchan_disconnect(struct netchan_conn *c)
{
    /*
     * Queue a DISCONNECT for the peer and move to CLOSING.  netchan has no
     * socket of its own, so the caller must run one send cycle
     * (netchan_send_next) to actually transmit it before freeing the
     * connection with netchan_close.  This lets a peer learn a session ended
     * at once instead of waiting for the idle timeout to expire.
     *
     * Only a CONNECTED session has a peer to tell, so every other state is a
     * quiet no-op.  That makes a second call, or a call on a handshake that
     * never completed, harmless.
     *
     * The frame is best effort.  It goes out once, unreliably, and netchan
     * does not retransmit it.  A lost datagram leaves the peer waiting out
     * its idle timeout, which is what happens without this call anyway.
     */
    if (!c || c->state != NETCHAN_STATE_CONNECTED)
        return;
    ctrl_disconnect(c, 0);
    c->state = NETCHAN_STATE_CLOSING;
}

void
netchan_close(struct netchan_conn *c)
{
    if (!c) return;
    /*
     * No DISCONNECT is queued here.  This used to call ctrl_disconnect on a
     * CONNECTED session, which wrote a frame into a buffer the next lines
     * free, so it never reached the wire.  The dead write made close look
     * like a graceful shutdown and cost readers of this code an idle
     * timeout.  Call netchan_disconnect and flush before close for that.
     */
    for (int i = 0; i < NC_MAX_CHANNELS; i++)
        chan_free(c->channels[i]);
    free(c);
}

void
netchan_config(struct netchan_conn *c, const struct netchan_cfg *cfg)
{
    c->cfg = *cfg;
    /* A tiny MTU would wrap the fragment-payload arithmetic and underflow the
     * control flush; hold it to a sane floor. */
    if (c->cfg.mtu < NC_MIN_MTU)
        c->cfg.mtu = NC_MIN_MTU;
}

int
netchan_state(struct netchan_conn *c)
{
    return c->state;
}

uint32_t
netchan_id(struct netchan_conn *c)
{
    return c->local_id;
}

uint32_t
netchan_frags_dropped(struct netchan_conn *c)
{
    return c ? c->frags_dropped : 0;
}

int
netchan_connect(struct netchan_conn *c, const struct nc_addr *addr)
{
    if (c->server) return NETCHAN_ERR;
    if (c->state != NETCHAN_STATE_NEW) return NETCHAN_ERR;
    c->local_id = nc_random_id();
    c->peer_addr = *addr;
    c->state = NETCHAN_STATE_CONNECTING;
    ctrl_connect_init(c);
    /* Stamp from the caller's clock, carried in from the last feed, send, or
     * service. Before the first of those it reads 0, which the connect-retry
     * timer rebases to the real clock on its first run rather than firing. */
    c->connect_sent_ms = c->now_ms;
    c->connect_attempts = 1;
    return NETCHAN_OK;
}

int
netchan_accept(struct netchan_conn *c)
{
    if (!c->server) return NETCHAN_ERR;
    if (c->state != NETCHAN_STATE_CONNECTING) return NETCHAN_ERR;
    /* Mint the migration secret once, before the first accept goes out, and
     * reuse it for any accept retransmit (H-004). */
    if (!c->migrate_key_set) {
        nc_random_bytes(c->migrate_key, NC_MIGRATE_KEY_LEN);
        c->migrate_key_set = 1;
    }
    ctrl_connect_accept(c);
    c->state = NETCHAN_STATE_CONNECTED;
    ev_push(c, NETCHAN_EV_CONNECTED, NULL);
    return NETCHAN_OK;
}

int
netchan_redirect(struct netchan_conn *c, const struct nc_addr *to,
                 uint32_t new_conn_id)
{
    if (!c->server) return NETCHAN_ERR;
    if (c->state != NETCHAN_STATE_CONNECTED) return NETCHAN_ERR;
    if (!to || (to->len != 7 && to->len != 19)) return NETCHAN_ERR;
    c->redirect_to = *to;
    c->redirect_new_id = new_conn_id;
    ctrl_connect_redirect(c, new_conn_id, to);
    c->state = NETCHAN_STATE_REDIRECTING;
    /* Reuse the connect retransmit timer and cap; see the field comments. */
    c->connect_sent_ms = c->now_ms;
    c->connect_attempts = 1;
    return NETCHAN_OK;
}

int
netchan_build_cookie_challenge(void *buf, size_t buflen, uint32_t client_id,
                               const uint8_t *cookie, size_t cookie_len)
{
    uint8_t *p = buf;

    if (cookie_len > NETCHAN_COOKIE_MAX) return NETCHAN_ERR;
    if (buflen < (size_t)(NC_HDR_FULL_SIZE + 2 + cookie_len)) return NETCHAN_ERR;
    /* A full packet addressed to the client's own id, so its feed routes the
     * frame to the connecting connection. No connection is needed to send it,
     * which is the whole point: the server allocates nothing to challenge. */
    p[0] = NC_PKT_FLAG_PKTNUM;
    wr32(p + 1, client_id);
    wr16(p + 5, 0);
    p[NC_HDR_FULL_SIZE] = NC_FRAME_CONNECT_COOKIE;
    p[NC_HDR_FULL_SIZE + 1] = (uint8_t)cookie_len;
    if (cookie_len)
        memcpy(p + NC_HDR_FULL_SIZE + 2, cookie, cookie_len);
    return (int)(NC_HDR_FULL_SIZE + 2 + cookie_len);
}

/****************************************************************
 * Public API -- Packet I/O
 ****************************************************************/

uint32_t
netchan_peek_id(const void *pkt, size_t len)
{
    const uint8_t *p = pkt;
    if (len < NC_HDR_INIT_SIZE) return 0;
    return rd32(p + 1);
}

int
netchan_peek_cookie(const void *pkt, size_t len, uint8_t *out, size_t outmax)
{
    const uint8_t *p = pkt;
    uint8_t clen;

    if (len < NC_HDR_INIT_SIZE) return NETCHAN_ERR;
    if (!(p[0] & NC_PKT_FLAG_INIT)) return NETCHAN_ERR;
    p += NC_HDR_INIT_SIZE;
    len -= NC_HDR_INIT_SIZE;
    if (len < 7 || p[0] != NC_FRAME_CONNECT_INIT) return NETCHAN_ERR;
    clen = p[6];
    if (len < (size_t)(7 + clen)) return NETCHAN_ERR;
    if (clen > outmax) return NETCHAN_ERR;
    if (clen)
        memcpy(out, p + 7, clen);
    return (int)clen;   /* 0 means a cold INIT: a well-formed INIT with no cookie */
}

int
netchan_feed(struct netchan_conn *c, const void *pkt, size_t len,
             const struct nc_addr *from, uint32_t now_ms)
{
    const uint8_t *p = pkt;
    uint32_t conn_id;
    size_t hdr_size;
    uint8_t flags;

    c->now_ms = now_ms;

    if (len < NC_HDR_INIT_SIZE) return NETCHAN_ERR_PROTO;

    flags = p[0];
    conn_id = rd32(p + 1);

    if (flags & NC_PKT_FLAG_INIT) {
        hdr_size = NC_HDR_INIT_SIZE;
    } else {
        if (len < NC_HDR_FULL_SIZE) return NETCHAN_ERR_PROTO;
        hdr_size = NC_HDR_FULL_SIZE;
    }

    /* for non-INIT packets, verify conn_id matches our local_id */
    if (!(flags & NC_PKT_FLAG_INIT) && conn_id != c->local_id)
        return NETCHAN_ERR_PROTO;

    /* connection migration: a datagram from a new address does not move the
     * session on sight. If it carries live traffic for a known channel, start a
     * return-routability challenge to the candidate; peer_addr follows only once
     * the nonce is echoed (see process_path_response). */
    if (from && from->len > 0 && c->peer_addr.len > 0 &&
        c->state == NETCHAN_STATE_CONNECTED) {
        if (from->len != c->peer_addr.len ||
            memcmp(from->a, c->peer_addr.a, from->len) != 0) {
            if (validate_migration(c, p + hdr_size, len - hdr_size))
                path_challenge_begin(c, from);
        }
    }

    /*
     * Adopt the peer address from the first packet (server side) without a
     * path challenge here. The return-routability check for this first address
     * is the caller's cookie handshake: the application admits a client only
     * after netchan_build_cookie_challenge and the echoed cookie prove the
     * source can receive at that address. A later datagram from a different
     * address does not get this free pass; it goes through the migration
     * challenge above (H-013).
     */
    if (c->peer_addr.len == 0 && from && from->len > 0) {
        c->peer_addr = *from;
    }

    c->last_recv_ms = c->now_ms;
    c->pkts_recv++;
    return parse_frames(c, p + hdr_size, len - hdr_size);
}

/*
 * Find the next outgoing entry that still needs a fragment sent, scanning
 * the in-flight window [out_head, out_tail).  A reliable entry stays in the
 * window after all its fragments are sent (it waits there for an ACK, and
 * retransmit re-arms it by resetting frag_sent), so out_head cannot be used
 * as the send cursor.  out_head only advances when an entry is ACKed
 * (reliable) or freed (unreliable).  Returns NULL if nothing needs sending.
 */
static struct nc_outgoing *
chan_next_sendable(struct netchan_chan *ch)
{
    for (int idx = ch->out_head; idx != ch->out_tail;
         idx = (idx + 1) % NC_OUTGOING_SLOTS) {
        struct nc_outgoing *o = &ch->outgoing[idx];
        if (o->active && o->frag_sent < o->frag_total)
            return o;
    }
    return NULL;
}

size_t
netchan_send_next(struct netchan_conn *c, void *buf, size_t buflen,
                  struct nc_addr *to, uint32_t now_ms)
{
    uint8_t *p = buf;
    size_t hdr_size, pos, mtu;
    uint8_t pkt_flags = 0;
    int is_init;
    /* nothing to send? check ctrl queue and channel data */
    int has_data = 0;

    c->now_ms = now_ms;

    /*
     * A pending path challenge is a datagram of its own, addressed to the
     * candidate rather than peer_addr, so it cannot share a packet with data
     * bound for the current peer. It goes out before anything else and the
     * caller delivers it to *to, which is the candidate for this packet only.
     */
    if (c->path_pending && c->path_addr.len > 0 &&
        c->state == NETCHAN_STATE_CONNECTED &&
        buflen >= NC_HDR_FULL_SIZE + 1 + NC_PATH_NONCE_LEN) {
        p[0] = NC_PKT_FLAG_PKTNUM;
        wr32(p + 1, c->remote_id);
        wr16(p + 5, c->next_pkt_num++);
        p[NC_HDR_FULL_SIZE] = NC_FRAME_PATH_CHALLENGE;
        memcpy(p + NC_HDR_FULL_SIZE + 1, c->path_nonce, NC_PATH_NONCE_LEN);
        if (to)
            *to = c->path_addr;
        c->path_pending = 0;
        c->path_sent_ms = now_ms;
        c->path_attempts++;
        c->pkts_sent++;
        return NC_HDR_FULL_SIZE + 1 + NC_PATH_NONCE_LEN;
    }

    if (c->ctrl_len > 0)
        has_data = 1;
    if (!has_data) {
        for (int i = 0; i < NC_MAX_CHANNELS; i++) {
            struct netchan_chan *ch = c->channels[i];
            if (!ch || ch->role != 0) continue;
            if (ch->state == 1 && chan_next_sendable(ch))
                has_data = 1;
            if (ch->need_ack || ch->need_window_update)
                has_data = 1;
        }
        /* also check receiver channels for ACK/window */
        for (int i = 0; i < NC_MAX_CHANNELS; i++) {
            struct netchan_chan *ch = c->channels[i];
            if (!ch || ch->role != 1) continue;
            if (ch->need_ack || ch->need_window_update)
                has_data = 1;
        }
    }
    if (!has_data)
        return 0;

    is_init = (c->state == NETCHAN_STATE_CONNECTING && !c->server);
    hdr_size = is_init ? NC_HDR_INIT_SIZE : NC_HDR_FULL_SIZE;
    if (buflen < hdr_size)
        return 0;

    /* write packet header */
    if (is_init) {
        pkt_flags |= NC_PKT_FLAG_INIT;
        p[0] = pkt_flags;
        wr32(p + 1, c->local_id);
    } else {
        pkt_flags |= NC_PKT_FLAG_PKTNUM;
        p[0] = pkt_flags;
        wr32(p + 1, c->remote_id);
        wr16(p + 5, c->next_pkt_num++);
    }

    pos = hdr_size;
    mtu = c->cfg.mtu;
    if (mtu > buflen) mtu = buflen;

    /* flush control frames */
    if (c->ctrl_len > 0) {
        size_t avail = mtu - pos;
        size_t n = c->ctrl_len < avail ? c->ctrl_len : avail;
        memcpy(p + pos, c->ctrl_buf, n);
        pos += n;
        if (n < c->ctrl_len) {
            memmove(c->ctrl_buf, c->ctrl_buf + n, c->ctrl_len - n);
            c->ctrl_len -= n;
        } else {
            c->ctrl_len = 0;
        }
    }

    /* flush pending ACKs and window updates from channels */
    for (int i = 0; i < NC_MAX_CHANNELS && pos + 6 <= mtu; i++) {
        struct netchan_chan *ch = c->channels[i];
        if (!ch) continue;
        if (ch->need_ack && pos + 4 <= mtu) {
            p[pos++] = NC_FRAME_ACK;
            p[pos++] = ch->id;
            wr16(p + pos, ch->ack_seq);
            pos += 2;
            ch->need_ack = 0;
        }
        if (ch->need_window_update && pos + 6 <= mtu) {
            uint32_t window = ch->recv_window > ch->recv_buffered ?
                              ch->recv_window - ch->recv_buffered : 0;
            p[pos++] = NC_FRAME_WINDOW_UPDATE;
            p[pos++] = ch->id;
            wr32(p + pos, window);
            pos += 4;
            ch->need_window_update = 0;
        }
    }

    /* send DATA from channels */
    for (int i = 0; i < NC_MAX_CHANNELS && pos + 9 <= mtu; i++) {
        struct netchan_chan *ch = c->channels[i];
        struct nc_outgoing *o;
        size_t frag_payload, avail, offset, dlen;
        uint8_t fi;

        if (!ch || ch->role != 0 || ch->state != 1) continue;

        o = chan_next_sendable(ch);
        if (!o) continue;

        frag_payload = max_frag_payload(c);
        avail = mtu - pos - 8;
        if (avail == 0) break;

        fi = o->frag_sent;
        offset = (size_t)fi * frag_payload;
        dlen = o->len - offset;
        if (dlen > frag_payload) dlen = frag_payload;
        if (dlen > avail) break; /* can't fit this fragment */

        p[pos++] = NC_FRAME_DATA;
        p[pos++] = ch->id;
        wr16(p + pos, o->seq); pos += 2;
        wr16(p + pos, (uint16_t)dlen); pos += 2;
        p[pos++] = fi;
        p[pos++] = o->frag_total;
        memcpy(p + pos, pool_ptr(c, o->buf) + offset, dlen);
        pos += dlen;

        o->frag_sent++;
        o->sent_ms = c->now_ms;
        /* first transmission counts as attempt 1; retransmits are owned by
         * netchan_service, which bumps attempts -- don't reset it here or the
         * backoff never grows and a dead peer is never given up on. */
        if (o->attempts == 0)
            o->attempts = 1;

        if (o->frag_sent >= o->frag_total && ch->type == NETCHAN_UNRELIABLE) {
            /* unreliable: done once transmitted, free and advance past it */
            pool_put(c, o->buf);
            o->buf = NC_NOBUF;
            o->active = 0;
            while (ch->out_head != ch->out_tail &&
                   !ch->outgoing[ch->out_head].active)
                ch->out_head = (ch->out_head + 1) % NC_OUTGOING_SLOTS;
        }
        /* reliable: keep in outgoing for retransmit; out_head advances on ACK */
    }

    /* report destination address (len 0 if we have no peer yet) */
    if (to)
        *to = c->peer_addr;

    c->last_send_ms = c->now_ms;
    c->pkts_sent++;
    return pos;
}

int
netchan_service(struct netchan_conn *c, uint32_t now_ms)
{
    int next_ms = -1;

    c->now_ms = now_ms;

    /* connection handshake retry */
    if (c->state == NETCHAN_STATE_CONNECTING && !c->server) {
        uint32_t elapsed;
        int remain;

        /* netchan_connect stamps from whatever clock it had, which is 0 when
         * connect ran before any feed/send/service. Rebase to the real clock
         * on the first service instead of reading a huge elapsed. */
        if (c->connect_sent_ms == 0)
            c->connect_sent_ms = now_ms;
        elapsed = nc_ms_since(now_ms, c->connect_sent_ms);

        if (elapsed >= NC_CONNECT_RETRY_MS) {
            if (c->connect_attempts >= NC_CONNECT_RETRIES) {
                c->state = NETCHAN_STATE_CLOSED;
                c->disconnect_pending = 1;
                return NETCHAN_ERR;
            }
            ctrl_connect_init(c);
            c->connect_sent_ms = now_ms;
            c->connect_attempts++;
        }
        remain = NC_CONNECT_RETRY_MS - elapsed;
        if (remain < 0) remain = 0;
        if (next_ms < 0 || remain < next_ms) next_ms = remain;
    }

    /* redirect retransmit: resend the handoff frame on the connect cadence
     * until the client leaves or the attempt cap is reached, then CLOSED. The
     * close raises NETCHAN_EV_DISCONNECTED so the caller reaps the slot the way
     * it does for every other close it did not itself initiate; a quiet
     * transition would leak the slot. */
    if (c->state == NETCHAN_STATE_REDIRECTING) {
        uint32_t elapsed;
        int remain;

        if (c->connect_sent_ms == 0)
            c->connect_sent_ms = now_ms;
        elapsed = nc_ms_since(now_ms, c->connect_sent_ms);

        if (elapsed >= NC_CONNECT_RETRY_MS) {
            if (c->connect_attempts >= NC_CONNECT_RETRIES) {
                c->state = NETCHAN_STATE_CLOSED;
                c->disconnect_pending = 1;
                return NETCHAN_ERR;
            }
            ctrl_connect_redirect(c, c->redirect_new_id, &c->redirect_to);
            c->connect_sent_ms = now_ms;
            c->connect_attempts++;
        }
        remain = NC_CONNECT_RETRY_MS - elapsed;
        if (remain < 0) remain = 0;
        if (next_ms < 0 || remain < next_ms) next_ms = remain;
    }

    /* idle timeout */
    if (c->state == NETCHAN_STATE_CONNECTED && c->last_recv_ms > 0) {
        uint32_t idle = nc_ms_since(now_ms, c->last_recv_ms);
        int remain;

        if (idle >= c->cfg.idle_timeout_ms) {
            c->state = NETCHAN_STATE_CLOSED;
            c->disconnect_pending = 1;
            return NETCHAN_ERR;
        }
        remain = c->cfg.idle_timeout_ms - idle;
        if (next_ms < 0 || remain < next_ms) next_ms = remain;
    }

    /* keepalive ping */
    if (c->state == NETCHAN_STATE_CONNECTED && c->last_send_ms > 0) {
        uint32_t since_send = nc_ms_since(now_ms, c->last_send_ms);
        if (since_send >= NC_PING_INTERVAL_MS && c->ping_sent_ms == 0) {
            c->ping_opaque = nc_random_id();
            ctrl_ping(c, c->ping_opaque);
            c->ping_sent_ms = now_ms;
        }
        if (since_send < NC_PING_INTERVAL_MS) {
            int remain = NC_PING_INTERVAL_MS - since_send;
            if (next_ms < 0 || remain < next_ms) next_ms = remain;
        }
    }

    /* path validation: resend an unanswered challenge, abandon the candidate
     * after a few tries so a silent address never strands the connection. */
    if (c->state == NETCHAN_STATE_CONNECTED && c->path_addr.len > 0) {
        if (c->path_pending) {
            next_ms = 0;        /* a challenge is waiting to be sent */
        } else {
            uint32_t elapsed = nc_ms_since(now_ms, c->path_sent_ms);
            if (elapsed >= NC_PATH_RETRY_MS) {
                if (c->path_attempts >= NC_PATH_RETRIES) {
                    c->path_addr.len = 0;
                    c->path_attempts = 0;
                } else {
                    c->path_pending = 1;
                    next_ms = 0;
                }
            } else {
                int remain = NC_PATH_RETRY_MS - elapsed;
                if (next_ms < 0 || remain < next_ms) next_ms = remain;
            }
        }
    }

    /* retransmit for the reliable-like channels (reliable and stream); only
     * unreliable is fire-and-forget. A stream entry is kept in the outgoing
     * window the same way, so without this it would sit there unsent and never
     * be acknowledged (H-016). */
    for (int i = 0; i < NC_MAX_CHANNELS; i++) {
        struct netchan_chan *ch = c->channels[i];
        if (!ch || ch->role != 0 || ch->type == NETCHAN_UNRELIABLE) continue;

        for (int j = 0; j < NC_OUTGOING_SLOTS; j++) {
            struct nc_outgoing *o = &ch->outgoing[j];
            uint32_t timeout, elapsed;

            if (!o->active || o->sent_ms == 0) continue;

            timeout = c->cfg.retransmit_ms << (o->attempts - 1);
            if (timeout > NC_MAX_RT_MS) timeout = NC_MAX_RT_MS;
            elapsed = nc_ms_since(now_ms, o->sent_ms);

            if (elapsed >= timeout) {
                if (o->attempts >= NC_MAX_RT_ATTEMPTS) {
                    ch->state = 3; /* dead */
                    ev_push(c, NETCHAN_EV_CHAN_CLOSE, ch);
                    break;
                }
                /* re-queue for sending */
                o->frag_sent = 0;
                o->sent_ms = now_ms;
                o->attempts++;
                ch->retransmissions++;
            } else {
                int remain = timeout - elapsed;
                if (next_ms < 0 || (int)remain < next_ms)
                    next_ms = remain;
            }
        }
    }

#ifndef NETCHAN_NO_REASSEMBLY
    /* Reap partial reassemblies that have gone idle. Without this, a handful of
     * incomplete fragmented messages (ordinary unreliable loss is enough) pin
     * every frag slot and its pool buffer forever, so no later fragmented
     * message on the channel can ever be reassembled (H-005). */
    for (int i = 0; i < NC_MAX_CHANNELS; i++) {
        struct netchan_chan *ch = c->channels[i];
        if (!ch) continue;
        for (int j = 0; j < NC_FRAG_SLOTS; j++) {
            struct nc_frag_asm *f = &ch->frags[j];
            if (f->active &&
                nc_ms_since(now_ms, f->last_ms) >= NC_FRAG_TIMEOUT_MS) {
                frag_free(ch, f);
                c->frags_dropped++;
            }
        }
    }
#endif

    return next_ms;
}

/****************************************************************
 * Public API -- Channel
 ****************************************************************/

struct netchan_chan *
netchan_chan_open(struct netchan_conn *c, int type, int dir,
                 const char *content_type)
{
    struct netchan_chan *ch;
    int local_role;
    uint8_t id;

    if (c->state != NETCHAN_STATE_CONNECTED) return NULL;

    id = c->next_chan_id;
    if (c->channels[id]) return NULL;
    c->next_chan_id += 2;

    local_role = (dir == NETCHAN_DIR_SEND) ? 0 : 1;
    ch = chan_new(c, id, type, dir, local_role, content_type);
    if (!ch) return NULL;

    ctrl_channel_open(c, ch);

    if (local_role == 1) {
        /* we are receiver: send initial window update */
        ctrl_window_update(c, id, ch->recv_window);
        ch->state = 1; /* open immediately for receiver side */
    }

    return ch;
}

void
netchan_chan_close(struct netchan_chan *ch)
{
    if (!ch || ch->state >= 2) return;
    ctrl_channel_close(ch->conn, ch->id, 0);
    ch->state = 2; /* closing */
}

int
netchan_chan_id(struct netchan_chan *ch)
{
    return ch->id;
}

int
netchan_chan_type(struct netchan_chan *ch)
{
    return ch->type;
}

const char *
netchan_chan_content_type(struct netchan_chan *ch)
{
    return ch->content_type;
}

int
netchan_chan_state(struct netchan_chan *ch)
{
    return ch->state;
}

int
netchan_chan_write(struct netchan_chan *ch, const void *data, size_t len)
{
    struct nc_outgoing *o;
    size_t frag_payload;
    int next, b;

    if (!ch || ch->role != 0) return NETCHAN_ERR;
    if (ch->state == 3) return NETCHAN_ERR_CLOSED;
    if (len == 0) return 0;
    if (len > ch->conn->max_msg) return NETCHAN_ERR_TOOBIG;

    /* flow control: check window. The reliable-like types (reliable and
     * stream) are acknowledged and so track in-flight bytes; unreliable is
     * fire-and-forget and has no window. */
    if (ch->type != NETCHAN_UNRELIABLE && ch->state == 1) {
        if (ch->bytes_in_flight + len > ch->send_window)
            return NETCHAN_ERR_FLOW;
    }

    /* check send queue capacity */
    next = (ch->out_tail + 1) % NC_OUTGOING_SLOTS;
    if (next == ch->out_head)
        return NETCHAN_ERR_AGAIN;

    o = &ch->outgoing[ch->out_tail];
    b = pool_get(ch->conn);
    if (b == NC_NOBUF) return NETCHAN_ERR_NOMEM;
    memset(o, 0, sizeof(*o));
    o->buf = b;
    memcpy(pool_ptr(ch->conn, b), data, len);
    o->len = len;
    o->seq = ch->send_seq++;
    o->active = 1;

    frag_payload = max_frag_payload(ch->conn);
    o->frag_total = (uint8_t)((len + frag_payload - 1) / frag_payload);
    if (o->frag_total == 0) o->frag_total = 1;
    if (o->frag_total > NC_MAX_FRAGS) {
        pool_put(ch->conn, b);
        memset(o, 0, sizeof(*o));
        o->buf = NC_NOBUF;
        return NETCHAN_ERR_TOOBIG;
    }

    /* Track in-flight bytes for the reliable-like types so the ACK that later
     * clears this entry decrements a count it incremented. Incrementing only
     * for reliable while process_ack decremented for stream too underflowed
     * bytes_in_flight (H-016). */
    if (ch->type != NETCHAN_UNRELIABLE)
        ch->bytes_in_flight += len;

    ch->msgs_sent++;
    ch->out_tail = next;
    return (int)len;
}

int
netchan_chan_read(struct netchan_chan *ch, void *buf, size_t buflen)
{
    struct nc_recv_entry *e;
    size_t n;

    if (!ch || ch->role != 1) return NETCHAN_ERR;
    if (ch->rq_head == ch->rq_tail) return 0;

    e = &ch->recv_queue[ch->rq_head];
    n = e->len < buflen ? e->len : buflen;
    memcpy(buf, pool_ptr(ch->conn, e->buf), n);
    pool_put(ch->conn, e->buf);
    e->buf = NC_NOBUF;
    e->len = 0;
    ch->rq_head = (ch->rq_head + 1) % NC_RECV_QUEUE;

    ch->recv_buffered -= n;
    ch->need_window_update = 1;

    return (int)n;
}

/****************************************************************
 * Public API -- Events
 ****************************************************************/

int
netchan_poll(struct netchan_conn *c, struct netchan_event *ev)
{
    if (c->ev_head != c->ev_tail) {
        struct netchan_event *stored = &c->events[c->ev_head];
        /* Re-arm coalescing: once the caller has taken this channel's data
         * event, a later arrival may queue a fresh one. */
        if (stored->type == NETCHAN_EV_DATA && stored->ch)
            stored->ch->ev_data_pending = 0;
        if (ev)
            *ev = *stored;
        c->ev_head = (c->ev_head + 1) % NC_EVENT_QUEUE;
        return 1;
    }
    /* Ring drained. A pending disconnect is delivered here, once, so it is
     * never lost to a full ring; it arrives after any buffered events, which
     * lets the caller finish reading before it reaps (H-010). */
    if (c->disconnect_pending) {
        c->disconnect_pending = 0;
        if (ev) {
            memset(ev, 0, sizeof(*ev));
            ev->type = NETCHAN_EV_DISCONNECTED;
        }
        return 1;
    }
    if (ev) ev->type = NETCHAN_EV_NONE;
    return 0;
}

/****************************************************************
 * Public API -- Statistics
 ****************************************************************/

void
netchan_conn_stats(struct netchan_conn *c, struct netchan_conn_stats *s)
{
    s->rtt_ms = c->rtt_ms;
    s->rtt_min_ms = c->rtt_min_ms;
    s->pkts_sent = c->pkts_sent;
    s->pkts_recv = c->pkts_recv;
}

void
netchan_chan_stats(struct netchan_chan *ch, struct netchan_chan_stats *s)
{
    s->msgs_sent = ch->msgs_sent;
    s->msgs_acked = ch->msgs_acked;
    s->retransmissions = ch->retransmissions;
    s->msgs_recv = ch->msgs_recv;
}
