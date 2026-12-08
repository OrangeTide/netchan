/* netchan.h : multiplexed UDP channels for game networking */

#ifndef NETCHAN_H
#define NETCHAN_H

#include <stdint.h>
#include <stddef.h>
#include "nc_addr.h"

/****************************************************************
 * Version
 ****************************************************************/

/*
 * SemVer, and the release tag is this string with a "v" in front. The
 * release workflow refuses to publish a tag that disagrees with what is
 * written here, so a vendored copy can be identified from its source alone.
 *
 * The wire protocol is versioned separately and does not move with this:
 * compatibility holds within a minor version and no further. See
 * CHANGELOG.md.
 */
#define NETCHAN_VERSION_MAJOR 0
#define NETCHAN_VERSION_MINOR 12
#define NETCHAN_VERSION_PATCH 0
#define NETCHAN_VERSION_STRING "0.12.0"

/** The version as one comparable integer, e.g. 0.5.0 is 500. Use it to
 *  compile against more than one release: NETCHAN_VERSION >= 500. */
#define NETCHAN_VERSION (NETCHAN_VERSION_MAJOR * 10000 + \
                         NETCHAN_VERSION_MINOR * 100 + \
                         NETCHAN_VERSION_PATCH)

/****************************************************************
 * Constants
 ****************************************************************/

enum {
    NETCHAN_RELIABLE,
    NETCHAN_UNRELIABLE,
    NETCHAN_STREAM,
};

enum {
    NETCHAN_DIR_SEND,
    NETCHAN_DIR_RECV,
};

enum {
    NETCHAN_STATE_NEW,
    NETCHAN_STATE_CONNECTING,
    NETCHAN_STATE_CONNECTED,
    NETCHAN_STATE_CLOSING,
    NETCHAN_STATE_CLOSED,
    /* A server-side connection that has issued a redirect and is retransmitting
     * it until the client leaves or the attempt cap is reached, then CLOSED. */
    NETCHAN_STATE_REDIRECTING,
};

enum {
    NETCHAN_EV_NONE,
    NETCHAN_EV_CONNECTED,
    NETCHAN_EV_DISCONNECTED,
    NETCHAN_EV_REDIRECT,
    NETCHAN_EV_CHAN_OPEN,
    NETCHAN_EV_CHAN_CLOSE,
    NETCHAN_EV_DATA,
};

/*
 * Success and generic failure are macros so the return type stays a plain
 * int and the values are fixed: a caller that tests < 0 without including
 * this header is still right. The causes are an enum because they are a set.
 */
#define NETCHAN_OK  (0)
#define NETCHAN_ERR (-1)

enum {
    NETCHAN_ERR_NOMEM  = -2,
    NETCHAN_ERR_AGAIN  = -3,
    NETCHAN_ERR_CLOSED = -4,
    NETCHAN_ERR_FLOW   = -5,
    NETCHAN_ERR_PROTO  = -6,
    NETCHAN_ERR_TOOBIG = -7,
};

/****************************************************************
 * Types
 ****************************************************************/

struct netchan_conn;
struct netchan_chan;

struct netchan_cfg {
    unsigned mtu;
    unsigned chan_window;
    unsigned idle_timeout_ms;
    unsigned retransmit_ms;
};

struct netchan_event {
    int type;
    struct netchan_chan *ch;
    struct nc_addr redirect_addr;
    uint32_t redirect_conn_id;
};

struct netchan_conn_stats {
    uint32_t rtt_ms;
    uint32_t rtt_min_ms;
    uint32_t pkts_sent;
    uint32_t pkts_recv;
};

struct netchan_chan_stats {
    uint32_t msgs_sent;
    uint32_t msgs_acked;
    uint32_t retransmissions;
    uint32_t msgs_recv;
};

/****************************************************************
 * Configuration
 ****************************************************************/

void netchan_cfg_default(struct netchan_cfg *cfg);

/****************************************************************
 * Connection lifecycle
 ****************************************************************/

struct netchan_conn *netchan_open(int server);

/** Per-connection sizing. A connection is one allocation whose footprint is set
 * here at open time, so a shard can size for the players it chose to support
 * rather than a compile-time maximum. A zero field takes the built-in default,
 * so a caller sets only what it wants to change. */
struct netchan_sizing {
    int    pool_bufs;   /* message buffers in the pool */
    size_t max_msg;     /* bytes per buffer, and the largest message buffered */
    int    max_chan;    /* channels open at once */
};

/** Fill in the built-in defaults, the sizing netchan_open uses. */
void netchan_sizing_default(struct netchan_sizing *s);

/** Open a connection with an explicit sizing. Pass NULL for the defaults, which
 * is exactly what netchan_open does. Returns NULL on a bad sizing or on an
 * allocation failure. */
struct netchan_conn *netchan_open_sized(int server,
                                        const struct netchan_sizing *sizing);

/** The bytes one connection of this sizing occupies: the single allocation
 * netchan_open_sized makes. For sizing an arena of pooled connections, or for a
 * footprint budget. Pass NULL for the default sizing. */
size_t netchan_footprint(const struct netchan_sizing *sizing);

/** Queue a DISCONNECT for the peer and enter CLOSING, without freeing.  Run one
 * netchan_send_next cycle afterward to transmit it, then netchan_close to free.
 * A graceful shutdown that saves the peer an idle timeout.
 *
 * Does nothing unless the connection is CONNECTED, so calling it twice, or on
 * a session that never finished its handshake, is safe and queues nothing.
 * The state is CLOSING afterward, and advances to CLOSED without an event if
 * the peer's own DISCONNECT arrives before netchan_close.
 *
 * Best effort.  DISCONNECT is one unreliable control frame and netchan does
 * not retransmit it.  If that datagram is lost, or the caller never runs the
 * send cycle, the peer falls back to its idle timeout as before. */
void netchan_disconnect(struct netchan_conn *c);
void netchan_close(struct netchan_conn *c);
void netchan_config(struct netchan_conn *c, const struct netchan_cfg *cfg);
int netchan_state(struct netchan_conn *c);
uint32_t netchan_id(struct netchan_conn *c);

/** Fragments dropped because they could not be reassembled. Always zero unless
 * the library was built with NETCHAN_NO_REASSEMBLY, which compiles the
 * reassembly path out: such a build drops a fragmented message and counts it
 * here rather than putting it back together. */
uint32_t netchan_frags_dropped(struct netchan_conn *c);

int netchan_connect(struct netchan_conn *c, const struct nc_addr *addr);
int netchan_accept(struct netchan_conn *c);

/** Hand a connected server-side session off to another address, the move a
 * sharded server makes when a client crosses a boundary. Queues a
 * CONNECT_REDIRECT carrying `to` and `new_conn_id`, then enters REDIRECTING and
 * retransmits it on the connect cadence until the client leaves or the attempt
 * cap is reached, at which point the connection reaches CLOSED and raises
 * NETCHAN_EV_DISCONNECTED so the caller reaps it the usual way.
 *
 * `new_conn_id` is an application hint carried to the client unchanged; the core
 * does not consume it, since a reconnect mints its own id. `to` must be a packed
 * IPv4 (len 7) or IPv6 (len 19) address. Refused unless the connection is a
 * server-side connection in the CONNECTED state. */
int netchan_redirect(struct netchan_conn *c, const struct nc_addr *to,
                     uint32_t new_conn_id);

/** The largest return-routability cookie the core will carry on a CONNECT_INIT
 * or a CONNECT_COOKIE. The admission layer chooses the actual size at or below
 * this. */
#define NETCHAN_COOKIE_MAX 32

/** The smallest CONNECT_INIT datagram a client sends. A cold INIT is padded up
 * to this floor so it is never smaller than the challenge a server returns for
 * it. A server drops any INIT below the floor, so a spoofed-source flood cannot
 * turn the server into an amplifier: the reply is smaller than the request. The
 * value matches NC_MIN_MTU and exceeds the 25-byte challenge. */
#define NETCHAN_INIT_MIN_BYTES 48

/** Build a CONNECT_COOKIE challenge datagram into buf, without a connection, so
 * a server can answer a cold CONNECT_INIT without allocating anything. client_id
 * is the id read from that INIT (netchan_peek_id). The client's feed routes the
 * frame to its connecting connection, which echoes the cookie on its next INIT.
 * Returns the datagram length, or NETCHAN_ERR if cookie_len exceeds
 * NETCHAN_COOKIE_MAX or buf is too small. */
int netchan_build_cookie_challenge(void *buf, size_t buflen, uint32_t client_id,
                                   const uint8_t *cookie, size_t cookie_len);

/** Read the cookie out of a CONNECT_INIT datagram, for an admission layer that
 * must decide before allocating a connection. Returns the cookie length (0 for
 * a well-formed cold INIT with no cookie), copying up to outmax bytes into out,
 * or NETCHAN_ERR if the datagram is not a CONNECT_INIT or is malformed. */
int netchan_peek_cookie(const void *pkt, size_t len, uint8_t *out, size_t outmax);

/** Re-initialise a connection object in place so a pool can reuse it without
 * freeing and re-allocating. Equivalent to the state of a fresh netchan_open,
 * on memory the caller still owns. */
void netchan_reset(struct netchan_conn *c, int server);

/****************************************************************
 * Packet I/O -- application owns the UDP socket
 ****************************************************************/

/** Extract connection ID from a raw packet without full parsing. */
uint32_t netchan_peek_id(const void *pkt, size_t len);

/*
 * Clock contract. netchan_feed, netchan_send_next, and netchan_service each
 * take now_ms, a count of milliseconds from a fixed point. The three must
 * draw it from one monotonic source that never runs backward across calls
 * (CLOCK_MONOTONIC or the like). It need not match any wall clock or the
 * library's own internal reads; it only has to be consistent with itself.
 * Every send, receive, and timer stamp is kept and compared on this one
 * clock, so a timer measures real elapsed time no matter when each call ran.
 */

/** Feed a received datagram into the connection. `from` is the transport
 *  address it arrived from (NULL if the transport has no source address).
 *  `now_ms` is the current time on the caller's clock (see Clock contract). */
int netchan_feed(struct netchan_conn *c, const void *pkt, size_t len,
                 const struct nc_addr *from, uint32_t now_ms);

/** Get next outgoing packet. Returns byte count, 0 when nothing pending.
 *  `to` receives the peer's transport address. `now_ms` is the current time
 *  on the caller's clock (see Clock contract). */
size_t netchan_send_next(struct netchan_conn *c, void *buf, size_t buflen,
                         struct nc_addr *to, uint32_t now_ms);

/** Service timers. `now_ms` is the current time on the caller's clock (see
 *  Clock contract). Returns ms until the next needed call, or NETCHAN_ERR
 *  when idle. */
int netchan_service(struct netchan_conn *c, uint32_t now_ms);

/****************************************************************
 * Channel API
 ****************************************************************/

struct netchan_chan *netchan_chan_open(struct netchan_conn *c,
                                     int type, int dir,
                                     const char *content_type);
void netchan_chan_close(struct netchan_chan *ch);
int netchan_chan_id(struct netchan_chan *ch);
int netchan_chan_type(struct netchan_chan *ch);
/** The channel's content-type string, as given to netchan_chan_open() or as
 * carried in the peer's OPEN. Use it to tell apart channels that share a
 * netchan type, e.g. two reliable streams named "control" and "events".
 * Never NULL: a channel opened without one reads back as "". */
const char *netchan_chan_content_type(struct netchan_chan *ch);
int netchan_chan_state(struct netchan_chan *ch);

/** Queue a datagram or stream bytes for sending. Returns bytes queued. */
int netchan_chan_write(struct netchan_chan *ch, const void *data, size_t len);

/** Read next datagram or stream bytes. Returns bytes read, 0 if empty. */
int netchan_chan_read(struct netchan_chan *ch, void *buf, size_t buflen);

/****************************************************************
 * Events -- call after netchan_feed to drain the event queue
 ****************************************************************/

int netchan_poll(struct netchan_conn *c, struct netchan_event *ev);

/****************************************************************
 * Statistics -- for congestion detection and diagnostics
 ****************************************************************/

void netchan_conn_stats(struct netchan_conn *c, struct netchan_conn_stats *s);
void netchan_chan_stats(struct netchan_chan *ch, struct netchan_chan_stats *s);

#endif /* NETCHAN_H */
