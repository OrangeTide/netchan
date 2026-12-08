# HARDEN harnesses

Each harness reproduces one finding and runs its falsifier. Build from the
repository root so `src/...` and `transport/...` resolve. The core has no
dependency beyond libc; the crypto harnesses also need `third_party/monocypher`.

A harness that includes a real `.c` directly (a unity build) carries its own
copy of that translation unit and does not link the normally-built library.

## Expected output after the fixes in round 1

Every harness below prints `survived` (or returns 0) on the fixed tree. While
the finding was open it instead tripped the sanitizer or returned the bad value
noted per harness.

## h_core_frag.c  (core H-001, fragment reassembly compaction overflow)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_frag.c -o h_core_frag
./h_core_frag
```

Feeds two crafted DATA fragments whose sizes pass the per-fragment offset bound
but whose compaction destination runs past the pool buffer. A one-buffer pool
puts the store at the end of the allocation so the overflow lands in an ASan
redzone (discriminating). Open: `AddressSanitizer: heap-buffer-overflow ... in
memmove`. Fixed: `survived`.

## h_ws_len.c  (crypto-transport H-001, WebSocket 64-bit length overflow)

```
cc -g -fsanitize=address,undefined -I transport \
    HARDEN/harness/h_ws_len.c transport/nc_ws.c -o h_ws_len
./h_ws_len
```

Parses a frame declaring a near-2^64 payload. Open: returns 9 with
`payload_len` SIZE_MAX (the wrap passed the fully-arrived check). Fixed: returns
-1, `survived`. The masked form is deliberately not exercised; it would spin
~2^64 iterations, which is the bug, not a test to run.

## h_size.c  (core H-003, sizing multiplication overflow)

```
cc -g -fsanitize=address,undefined -I src \
    HARDEN/harness/h_size.c src/netchan.c -o h_size
./h_size
```

Asks for a sizing whose `pool_bufs * max_msg` overflows size_t. Open:
`netchan_open_sized` returns a non-NULL undersized connection. Fixed: footprint
0 and open NULL, and the default sizing is still accepted; `survived`.

## h_core_backpressure.c  (core H-002, reliable over-ack on a full receiver)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_backpressure.c -o h_core_backpressure
./h_core_backpressure
```

Feeds 64 in-order one-byte reliable messages to a receiver that never drains.
The ring holds 63. Open: `recv_seq` reached 64 and the ACK reported 63,
acknowledging the dropped 64th. Fixed: `recv_seq` is 63 and the ACK reports 62;
`survived`.

## h_core_gating.c  (core H-007, H-009, H-012, H-015, frame role/state gating)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_gating.c -o h_core_gating
./h_core_gating
```

Runs one check per finding: an ACK cannot retire an unsent entry (H-007); an
ACCEPT cannot revive a NEW or CLOSED client and a REDIRECT fed to a server
object queues no event and a CHANNEL_OPEN is ignored outside CONNECTED (H-009);
a tiny mtu is clamped to the floor (H-012); a CHANNEL_OPEN with an out-of-range
direction opens no channel (H-015). Open: the matching check prints a diagnostic
and the program returns non-zero. Fixed: `survived`.

## h_core_resource.c  (core H-005, H-006, H-008, H-016, receive-side resources)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_resource.c -o h_core_resource
./h_core_resource
```

Runs one check per finding: a partial reassembly is reaped after it goes idle so
four stuck partials do not pin every frag slot (H-005); out-of-order reliable
frames cannot drain the whole pool, leaving at least half for the send path
(H-006); the ACK reports 65535 rather than 0 at the 16-bit sequence wrap
(H-008); a stream channel is retransmitted when its ACK is lost (H-016). Open:
the matching check prints a diagnostic and the program returns non-zero. Fixed:
`survived`.

## h_core_events.c  (core H-010, event-ring overflow drops DISCONNECTED)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_events.c -o h_core_events
./h_core_events
```

Feeds one datagram of 20 zero-length in-order reliable DATA frames followed by a
DISCONNECT, then polls every event. Open: the 20 data events filled the 15-entry
ring and the DISCONNECTED event was dropped (`data events=15 disconnect=0`).
Fixed: the data events coalesce to one and the disconnect is delivered from the
poll sideband (`data events=1 disconnect=1`), `survived`.

## h_core_migration.c  (core H-011, migration-candidate displacement)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_migration.c -o h_core_migration
./h_core_migration
```

Starts a path challenge for candidate C1, reads its nonce, then presents a
second candidate C2 while C1 is still in flight, then has C1 echo its original
nonce. Open: C2 displaced C1 and reset the nonce, so C1's echo did not match and
the session did not migrate (`DISPLACED`). Fixed: the in-flight validation owns
the slot, so C1's echo still matches and the session migrates to C1,
`survived`.

## h_core_pathreply.c  (core H-013, PATH_CHALLENGE reply address)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_pathreply.c -o h_core_pathreply
./h_core_pathreply
```

Pins the deliberate behavior H-013 was resolved to keep: a PATH_RESPONSE is sent
to peer_addr, not to the challenge's source, so a conn_id holder cannot make the
responder reflect to a spoofed source. Feeds a PATH_CHALLENGE, then checks the
next datagram is addressed to peer_addr and carries the echoed nonce. A change
to reply-to-source would address it elsewhere and trip this; `survived` while
the documented behavior holds.

## h_core_rng.c  (core H-014, last-resort id/nonce fallback)

```
cc -g -fsanitize=address,undefined -DNETCHAN_NO_OS_RANDOM -iquote src -I src \
    HARDEN/harness/h_core_rng.c -o h_core_rng
./h_core_rng
```

Built with -DNETCHAN_NO_OS_RANDOM so nc_random_id cannot reach getrandom,
/dev/urandom, or rand_s and must use its last-resort mixer. Draws 2000 ids and
checks for any collision, and checks that the two halves of a path nonce differ.
Open: the old mixer was a bare millisecond clock XOR a fixed stack address, so
calls within the same millisecond repeated (`ID COLLISION`) and a nonce's two
words were identical (`NONCE HALVED`). Fixed: a per-call counter and splitmix64
finalizer stop the repetition, `survived`. This proves the fallback no longer
repeats; it does not and cannot prove the output is cryptographic, which is why
an unguessable id needs the nc_crypto decorator.

## h_core_migratekey.c  (core H-004, keyed migration gate)

```
cc -g -fsanitize=address,undefined -iquote src -I src \
    HARDEN/harness/h_core_migratekey.c -o h_core_migratekey
./h_core_migratekey
```

With a migration secret set and a challenge in flight to candidate B, feeds two
PATH_RESPONSEs: the raw nonce echoed back (what a conn_id holder can produce) and
SipHash(migrate_key, nonce) (the keyed proof). Open: the raw echo migrated the
session (`raw-nonce echo migrated the session`). Fixed: only the keyed proof
migrates, `survived`. See HARDEN/DESIGN-migration-key.md.

## h_crypto_handshake.c  (crypto H-018, H-020, H-024, H-027)

```
cc -g -fsanitize=address,undefined -I crypto -I third_party \
    HARDEN/harness/h_crypto_handshake.c crypto/nc_crypto.c \
    third_party/monocypher.c -o h_crypto_handshake
./h_crypto_handshake
```

Black-box against the public nc_crypto API. Checks: a HELLO carrying a low-order
static key (u=1) does not derive a session, while a valid static does (H-018);
the initiator is not peer-confirmed until a DATA from the peer opens (H-020);
nc_crypto_destroy wipes tx_key, rx_key, and static_sk (H-024); a zero ephemeral
public is refused by nc_crypto_handshake_packet (H-027). Open: the H-018 check
let the low-order static derive a session; the others lacked the accessor,
destructor, or guard entirely. Fixed: `survived`.

## h_crypto_retry.c  (crypto H-019, spoofed HELLO must not wedge the responder)

```
cc -g -fsanitize=address,undefined -I crypto -I third_party \
    HARDEN/harness/h_crypto_retry.c crypto/nc_crypto.c \
    third_party/monocypher.c -o h_crypto_retry
./h_crypto_retry
```

A responder pins a client key. An attacker HELLO with a wrong static arrives
first and is rejected, then the genuine HELLO with the pinned key arrives. Open:
the first rejection latched the session dead and the open() gate refused the
genuine HELLO, so the responder never became ready. Fixed: the rejection is
informational and the genuine HELLO establishes the session, `survived`.
Verified discriminating against the restored failed-gate.

## h_ws_frame.c  (transport H-021, H-022)

```
cc -m32 -g -fsanitize=address,undefined -I transport \
    HARDEN/harness/h_ws_frame.c transport/nc_ws.c -o h_ws_frame32
./h_ws_frame32
```

Build 32-bit to exercise H-021: a 70000-byte frame must emit the 8 length bytes
00 00 00 00 00 01 11 70, and a payload that would wrap hdr+payload_len must be
refused. Open (32-bit): the size_t shift of 56 is undefined (UBSan reports it)
and the top length bytes are wrong. H-022 (any build): the parser rejects an
unmasked client frame, a reserved bit, an over-long control frame, and a
wrong-masked frame for the role, while a valid masked client frame parses.
Fixed: `survived`. The 64-bit build runs the H-022 checks but does not
discriminate H-021.

## h_udp_mapped.c  (transport H-026)

```
cc -g -fsanitize=address,undefined -I transport -I src \
    HARDEN/harness/h_udp_mapped.c transport/nc_udp.c -o h_udp_mapped
./h_udp_mapped
```

Packs 1.2.3.4:5000 as a plain IPv4 sockaddr and as an IPv4-mapped IPv6 sockaddr
(::ffff:1.2.3.4) and checks the two nc_addr values are identical. Open: the
mapped form packed as family 6, len 19, differing from the family-4 len 7
(`MISMATCH`). Fixed: both canonicalize to family 4, `survived`.

## h_server.c  (server H-029..H-038, admission cluster)

```
cc -g -fsanitize=address,undefined -DNC_SERVER_FILL_HOOK \
    -I server -I src -I third_party \
    HARDEN/harness/h_server.c src/netchan.c third_party/monocypher.c -o h_server
./h_server
```

A unity build: it includes `server/nc_server.c` directly (so it reaches the
static cookie and hash helpers) and links the core and monocypher as separate
translation units. Built with `-DNC_SERVER_FILL_HOOK`, a test-only seam in
`fill_random` that routes entropy through `nc_server_fill_hook`, which the
harness defines so a rotation RNG failure can be forced. The macro is never set
in a production build.

One check per finding. Open: the matching check prints a diagnostic and the
program returns non-zero; H-036 additionally trips ASan (a 200-byte over-read in
`cookie_with`). Fixed: `survived`.

- H-029: a cookie-valid INIT with version 0x7f is admitted, rejected by the
  core (stays NEW), and its slot is released, so a later legitimate peer is
  admitted. Open: the bad INIT pins a slot (count 1).
- H-030: with the rotation interval 1000 ms, a cookie minted at t=1000 is
  rejected after a single rotation call at t=3001 (two elapsed intervals). Open:
  one rotation per call keeps it in the previous generation, accepted.
- H-031: a rotation whose RNG fails must not advance the timer. The harness
  forces one failure, then recovers and rotates twice on the elapsed-time
  schedule, which retires the mint secret. Open: the failed rotation advanced
  the timer, so the secret is still in the previous generation, accepted.
- H-032: with max_peers_per_addr 2, three handshakes from one address leave the
  live count at 2. Open: all three are admitted (count 3).
- H-033: a hand-built 12-byte cold INIT draws no challenge. Open: it enqueues a
  25-byte challenge, an amplifier. The real client pads its INIT to the floor.
- H-034: with a peer's accept pending and four forged-source challenges queued,
  the first datagram out is the peer's (addressed to the peer). Open: a queued
  challenge precedes it.
- H-035: a cookie minted for id X from an address is rejected when echoed for id
  Y from the same address. Open: it verifies for any id (bound to the address
  only).
- H-036: nc_server_feed returns NETCHAN_ERR for from.len 0 and for from.len 200
  and sends nothing. Open: both are accepted, and len 200 over-reads a[].
- H-037: a cold INIT bearing an admitted peer's id, replayed from a third
  address, does not make that peer re-send its accept. Open: it is routed to the
  peer, which re-accepts to its own address.
- H-038: ht_insert/ht_find/ht_remove on a crafted probe chain (four keys in one
  bucket) keep every surviving key findable after a head and a middle deletion.
  Open: a naive clear without backward shift loses the keys past the hole. The
  O(1) claim itself (no slot scan, no rebuild) is established by inspection;
  this check guards the backward-shift deletion the rework introduced.

## h_supply.sh  (supply chain H-043..H-046, H-059..H-061)

```
sh HARDEN/harness/h_supply.sh
```

Not a C harness: the supply-chain findings live in `tools/vendor.sh`, the three
workflows, and the vendored-digest file, so the falsifiers are runnable shell
and structural checks over the repository. Needs git, tar, sha256sum, and curl
or wget. Prints `survived` and exits 0 on the fixed tree; prints a `FAIL [id]`
line and exits non-zero while a finding is open.

One check per finding:

- H-043: build a `file://` release mirror from the checkout, with a tarball and
  its `.sha256`. `vendor.sh` must accept the correctly-hashed download and must
  reject it once the published hash is tampered.
- H-044: no `curl | sh` pipe remains in `VENDORING.md`, `release.yml`, or
  `vendor.sh`.
- H-045: `release.yml` has a `build` and a `publish` job, `publish` sets
  `needs: build`, and every checkout in the release and pages workflows sets
  `persist-credentials: false`.
- H-046: the Open Watcom install step runs `sha256sum -c` before `tar -xJf`.
- H-059: every third-party `uses:` across the workflows is pinned to a 40-hex
  commit SHA.
- H-060: `pages.yml` grants no `pages: write`/`id-token: write` at the workflow
  level (comments aside), and both sit under the `deploy` job.
- H-061: `make check-vendored` passes on the clean tree, and `sha256sum -c`
  rejects a vendored file with one byte flipped.

Each check was confirmed discriminating by restoring the pre-fix version of its
file (or removing `third_party/SHA256SUMS`) and seeing the matching `FAIL`
appear.
