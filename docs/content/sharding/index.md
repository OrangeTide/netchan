---
title: Sharding and handoff
weight: 17
abstract: What a sharded MMO server asks of netchan, what the core already gives it, and the server-side redirect that makes zone handoff a first-class move.
category: design
draft: false
---

netchan was built for small, often trusted groups: a game a friend hosts, a
handful of peers on a LAN. A sharded MMO is a different animal. It faces the
open internet, it carries a few hundred clients per shard, and a player crosses
from one shard to another without logging out. This note records what that use
case asks of netchan, what the core already answers, and where the first piece
of new work is.

## What the core already answers

The connection model is a good fit. A client link wants two kinds of traffic at
once: position and world state, which are fine to lose because a newer snapshot
is on its way, and chat, inventory, and control, which are not. netchan's
multiplexed reliable and unreliable channels carry both over one connection, and
the reliable side uses a selective-ack reorder buffer rather than go-back-N, so
one lost datagram does not stall the rest. That is the shape an action game
wants.

Confidentiality and login are decorators the core never sees. `nc_crypto` adds
an X25519 handshake and XChaCha20-Poly1305 per packet, and `nc_auth` runs an
ssh-shaped login that offers a public key or a password. For an MMO these
authenticate the client to the shard and the shard to the client, but the
account database, the session tokens, and a player's identity across shards stay
the application's to build. netchan gives the pipe and the handshake, not an
account system.

The sizing is comfortable at this scale. A connection is a single allocation
whose pools are fixed inside it, so a few hundred of them is a few hundred
allocations and no per-packet heap traffic. The demux a server does, reading the
connection id from a datagram with `netchan_peek_id` and finding the matching
connection, is a linear scan in the example server. Over a few hundred
connections at a few thousand packets a second that is a couple of million
comparisons a second, which is free, so the example's scan is nothing to rewrite
at this scale. A real server layer would not scan at all, and the reason is in
the next section: the server mints the connection id, so the lookup is a direct
index, not a search.

## What the use case still asks for

Three things the core does not yet give are the ones a public shard actually
needs.

**Admission that a flood cannot abuse.** The example server opens a connection,
a full allocation, the first time it sees a datagram whose id matches no current
peer. On a trusted LAN that is fine. On the open internet it is a lever: a
spoofed-source flood opens connections for addresses that will never answer,
filling the peer table and the memory behind it, and there is no cheap way to
say no. The fix is a stateless return-routability gate, a cookie the server
signs over the client's address and a rotating secret, so the server holds no
per-attempt state until the client has proved it can receive at the address it
claims. The path challenge added for migration in 0.12 already proves the
mechanism; admission is the same idea moved to the front of the handshake. This
is the piece that turns the hand-rolled peer table into a server layer worth
sharing between shards.

That layer owns the lookup, and it should be a direct index from the first line,
not a scan that is optimized later. The server mints the connection id it hands
each client, so it owns the key space: encode the peer's slot in the low bits of
the id and keep random bits above, and demux becomes `peers[id & mask]` followed
by a compare of the full id, which rejects a stale or forged id in the same
step. A hash keyed on the raw id works too. Either way the constant-time lookup
is a handful of lines that come with the layer, not a separate task to defer.
Demux keys on the id, never the source address, so several clients behind one
NAT are told apart and a first `INIT`, which carries the client's own id and
matches nothing, falls through to the admission path.

**Bandwidth that stays inside a budget.** netchan has per-channel flow-control
windows and reports round-trip time and retransmit counts, but it runs no
congestion controller. A shard sending each of a few hundred clients a stream of
area-of-interest snapshots has to decide how much to send and when, and today
that decision lives in the application, driven by the stats the core reports. A
controller could move into the core later if every server ends up writing the
same one, but at first it belongs in the shard.

**Handoff as a real move.** When a player crosses a shard boundary their session
has to continue on another server without a visible reconnect. That is the one
place the core already has a frame shaped for the job, and it is the subject of
the rest of this note.

## The first step: server-side redirect

netchan inherited a redirect from its microchan ancestor, meant there for
handing a client off from a lobby to the host that will run the match. The wire
frame `CONNECT_REDIRECT` and the client side of it are already in the core: a
client that receives one raises a `NETCHAN_EV_REDIRECT` event carrying the
address to continue at and a connection-id hint. What is missing is the sending
half. There is no way for a server to say "continue over there." Filling that in
is the smallest change that makes shard handoff a first-class operation, and it
needs no new wire format.

### What exists

The frame is `[0x03][new_id: u32 little-endian][addr_type: u8][address][port: u16
big-endian]`, which is twelve bytes for IPv4 and twenty-four for IPv6. The bytes
after `new_id` are exactly the `nc_addr` packing, so the decoder copies them
straight. `process_connect_redirect` reads the frame, and `ev_push_redirect`
hands the application the address and the id as a `NETCHAN_EV_REDIRECT`. A client
reconnects with `netchan_connect`, which mints its own fresh connection id, so
`new_id` is not consumed by the core handshake. It is an application hint: the
value a shard and its neighbor agreed on out of band, which the client presents
to the target in its first message so the target can match it to the session it
pre-arranged.

### What to add

The sending side mirrors the accept frame that already exists.

- A frame builder, `ctrl_connect_redirect(c, new_id, to)`, that writes the tag,
  the id, and the packed address into the control buffer the same way
  `ctrl_connect_accept` writes its frame.
- A public entry point, `int netchan_redirect(struct netchan_conn *c, const
  struct nc_addr *to, uint32_t new_conn_id)`. It refuses unless the connection
  is a server-side connection in the connected state, queues the redirect, and
  moves the connection to a new `REDIRECTING` state.
- Retransmission, because a redirect is a state-changing control message and a
  single send that is dropped would strand the handoff, which is the failure the
  project already decided a handshake must survive. `netchan_service` re-queues
  the redirect on the ordinary retransmit cadence while the connection is
  `REDIRECTING`, bounded by the same attempt cap the connect handshake uses. The
  posture here is the one QUIC takes with its own close: the control message is
  best effort, and a bounded retransmit plus an independent timeout is enough.
  There is no explicit redirect-ack on the wire; the client migrating away is the
  implicit acknowledgement, and the retransmit window is the backstop. An ack
  frame could be added later if that proves too loose, but it is not needed for a
  first cut.
- An explicit, observed close, so the handoff does not leak a connection. When
  the retransmit window ends the origin moves to `CLOSED` and raises
  `NETCHAN_EV_DISCONNECTED`, the same event every other close the application did
  not itself initiate already raises. This matters because a server reaps a peer
  on that event: it is what tells the application to call `netchan_close` and
  free the slot. A quiet transition to `CLOSED` would leave the slot marked
  active forever. The event fires when `REDIRECTING` concludes, not when
  `netchan_redirect` is called, because the connection has to stay alive to
  retransmit. So the origin's lifetime after a redirect is bounded, a handful of
  attempts at the connect cadence, and then it is reaped through the ordinary
  path. QUIC leans on its own timer to drop state here; netchan leans on the
  event because the application owns the slot.

The client side needs almost no core change. The application already receives
the event. The recommended flow is to open a new connection, call
`netchan_connect` to the redirect address, and carry `redirect_conn_id` as the
session hint the target shard is waiting for. Two robustness points belong here.
The core should suppress a duplicate redirect event, since the retransmit means
the client can receive the frame several times and must act once, the same way
the handshake already treats a repeated INIT or ACCEPT as idempotent. And the
client should keep its origin connection until it is actually connected to the
target, rather than tearing down the moment the redirect arrives, so a lost
redirect or an unreachable target does not drop the player into nothing. That
overlap, and the hysteresis a player who walks back and forth across a boundary
needs, are the application's to own, but the player only crosses without a
visible drop if they are there.

### Security

A redirect moves a client to a new server, so it is exactly the frame an
attacker would want to forge. Two things keep it safe. It is honored only on an
established connection, and when that connection is encrypted the frame is
authenticated, so an off-path attacker cannot inject one. And the event hands
the decision to the application, which is the right place to check that the
target is a shard the player is actually allowed to be sent to, against the
backend that arranged the handoff. A production MMO should run encrypted and
pre-authorize the target rather than following an arbitrary redirect.

### Cost

One connection state, a builder of a few lines, a public function of a dozen or
so, a few lines in the service routine for the bounded retransmit, a guard that
drops a duplicate redirect, and the tests: a handoff round trip for IPv4 and
IPv6, a dropped first redirect that the retransmit recovers, the origin reaching
`CLOSED` with a `NETCHAN_EV_DISCONNECTED` the server can reap on, a duplicate
redirect that raises the client event only once, a redirect refused on a client
or a non-connected connection, and the malformed-frame cases the decoder's
length checks already guard. No new per-connection memory beyond the control
buffer that already exists, and no wire-version bump, because the frame id is
already allocated and every client already decodes it.

## Where this leaves the roadmap

Finishing the redirect is the first step because it de-risks the sharding model
early and is small and self-contained. The admission cookie and the server layer
it lives in come next, since that is what lets a shard face untrusted clients at
all. The layer's constant-time demux is part of building it, not a later item,
as the admission section explains. What genuinely can wait is start-time sizing
of the per-connection pools, which does not bite until a shard is much larger
than a few hundred, and congestion control, which stays in the application until
it is clear every shard writes the same one.
