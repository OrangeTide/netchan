/* nc_server.h : a multi-peer front end for a netchan server.

  A sibling of the core, like discovery and nat: it opens no socket and runs no
  timer of its own. The application still owns the socket and the loop, feeds
  each datagram in, and pulls datagrams to send out. What this layer adds is the
  machinery a server otherwise hand-rolls: routing a datagram to the right peer,
  admitting a new one behind a return-routability cookie so a spoofed-source
  flood allocates nothing, a fixed pool of connections so there is no heap
  traffic once it is running, reaping closed peers, and a handoff that wraps
  netchan_redirect.

  The admission cookie is keyed BLAKE2b over the peer's address under a server
  secret that rotates, held one generation deep so a cookie in flight across a
  rotation still verifies. A cold CONNECT_INIT is answered with a challenge and
  nothing is allocated; only an INIT that echoes a valid cookie takes a slot. */

#ifndef NC_SERVER_H
#define NC_SERVER_H

#include "netchan.h"

struct nc_server;

struct nc_server_cfg {
    int      max_peers;         /* capacity; connections are pooled to this */
    int      max_peers_per_addr;/* live-peer cap per source address, 0 = default
                                 * (max(1, max_peers/8)); stops one address from
                                 * filling the pool */
    unsigned idle_timeout_ms;   /* applied to each admitted peer, 0 = default */
    unsigned cookie_rotate_ms;  /* cookie secret rotation interval, 0 = default */

    /* Per-peer sizing for the pooled connections, so a shard that supports
     * small-footprint clients pays for them rather than the compile-time
     * maximum. A zero field takes the core default; see netchan_sizing. */
    struct netchan_sizing sizing;
};

void nc_server_cfg_default(struct nc_server_cfg *cfg);

/** Create a server with a fixed pool of max_peers connections, all allocated
 * now, so nothing here calls the heap afterward. Returns NULL on a bad cfg or
 * an allocation or entropy failure. */
struct nc_server *nc_server_create(const struct nc_server_cfg *cfg);
void nc_server_destroy(struct nc_server *srv);

/** Feed one inbound datagram. Routes it to an existing peer, admits a new one
 * if it carries a valid cookie, or answers a cold INIT with a challenge and
 * allocates nothing. The caller owns the socket and passes its monotonic
 * millisecond clock. Returns 0, or NETCHAN_ERR on a bad argument. */
int nc_server_feed(struct nc_server *srv, const void *pkt, size_t len,
                   const struct nc_addr *from, uint32_t now_ms);

/** Pull the next outgoing datagram: a queued cookie challenge, or a peer's own
 * output. Fills *to with its destination. Returns the length, or 0 when none
 * remains. Call it in a loop after feed and after service. */
size_t nc_server_send_next(struct nc_server *srv, void *buf, size_t buflen,
                           struct nc_addr *to, uint32_t now_ms);

/** Run every peer's timers and rotate the cookie secret. Closed peers are
 * recycled once their events have been drained through nc_server_poll. */
void nc_server_service(struct nc_server *srv, uint32_t now_ms);

/** Drain the next event from any peer. Sets *conn to the peer it came from and
 * fills *ev. Returns 1 if an event was returned, 0 if none remain. A conn
 * pointer stays valid until the next nc_server_poll, _service, or _feed. */
int nc_server_poll(struct nc_server *srv, struct netchan_conn **conn,
                   struct netchan_event *ev);

/** Hand a peer off to another shard. Wraps netchan_redirect; see it. */
int nc_server_redirect(struct nc_server *srv, struct netchan_conn *conn,
                       const struct nc_addr *to, uint32_t new_conn_id);

/** Live peer count, for the application and for metrics. */
int nc_server_peer_count(struct nc_server *srv);

#endif /* NC_SERVER_H */
