# Keyed migration gate (HARDEN H-004)

## The finding

The plaintext core treats the 32-bit `conn_id` as a bearer token. It is in every
datagram header in the clear, and it is the only thing the core checks before
accepting a frame. Connection migration (moving `peer_addr` to a new source
address) is gated only by a return-routability challenge: the core sends a random
nonce to the candidate address and adopts it when the nonce is echoed back. The
nonce proves the candidate can receive at that address, not that it is the
genuine peer. So anyone who has seen one datagram learns the `conn_id`, sends a
DATA frame from an address B they control, receives the challenge at B, echoes
the nonce, and the session moves to B. This is H-004.

## The decision

Two fixes were on the table: declare the bearer-id model and rely on the
`nc_crypto` decorator for all authentication, or bind the migration gate to a
secret the `conn_id` alone does not reveal. The owner chose the second: key the
migration challenge so that a party who has observed only a mid-session datagram
cannot pass it.

This does not replace `nc_crypto`. It raises the bar for the unencrypted core in
one specific window, and the limits below say exactly which. Confidentiality and
integrity of the data itself, and protection against an attacker who also saw the
connect handshake, still require the sealing decorator. That contract is
documented, not enforced: the core cannot see the decorator.

## The mechanism

A per-connection migration secret `migrate_key` (16 bytes) is established during
the handshake and never sent again:

- The server generates `migrate_key` when it accepts (`netchan_accept`), from the
  OS RNG (`nc_random_bytes`, the getrandom-backed source from H-014).
- It is carried in CONNECT_ACCEPT, which the server re-sends only while the
  client is still completing the handshake, never mid-session.
- The client stores it from the accept. Both ends now hold the same secret.

The migration challenge becomes a keyed proof rather than a bare echo:

- The challenger sends PATH_CHALLENGE with a fresh random 8-byte nonce (as
  before; the nonce gives freshness, so an old response cannot be replayed).
- The responder answers PATH_RESPONSE with `SipHash-2-4(migrate_key, nonce)`
  (8 bytes), not the raw nonce.
- The challenger recomputes `SipHash-2-4(migrate_key, nonce)` for the nonce it
  sent and adopts the candidate only if the response matches and it holds a
  migration key.

SipHash-2-4 is a small, dependency-free keyed PRF. It keeps the core's rule of
building with nothing but a compiler: the core does not link a crypto library
(that is the decorator's job), and this is not one. It is a message
authentication code over an 8-byte input under a 128-bit key, which is what the
gate needs and no more.

## Wire changes

- CONNECT_ACCEPT grows from 10 to 26 bytes: the 16-byte `migrate_key` is appended
  after the existing server id, version, and idle fields.
- PATH_CHALLENGE and PATH_RESPONSE keep their sizes (1 + 8). Only the meaning of
  the PATH_RESPONSE body changes, from the echoed nonce to the keyed MAC.

Incompatible wire changes are acceptable here (games ship in lock step).

## Fail-closed behavior

- A challenger with no migration key does not adopt a candidate.
- A responder with no migration key does not answer a challenge.

In the normal handshake both ends always hold the key by the time migration can
run (migration requires the CONNECTED state, reached only after the accept), so
these guards are defensive.

## What this does and does not protect

- Closes: an attacker who observes only a mid-session datagram (so learns the
  `conn_id` but not the handshake) can no longer pass the migration gate, because
  it cannot produce `SipHash(migrate_key, nonce)` without the key.
- Does not close: an attacker who observes the CONNECT_ACCEPT learns
  `migrate_key` and can forge the proof. An attacker on the path reads and
  tampers with the data regardless. Both are the sealing decorator's job
  (`nc_crypto`), which authenticates and encrypts every datagram and is required
  for any deployment facing untrusted peers. This is the documented contract.

## Falsifier

With a migration key in place, feed a PATH_RESPONSE that echoes the raw nonce
(the pre-fix proof) from a candidate address: the session must not migrate.
Feed a PATH_RESPONSE carrying `SipHash(migrate_key, nonce)`: it must migrate.
See HARDEN/harness/h_core_migratekey.c.
