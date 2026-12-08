# HARDEN.md: netchan

What we know about the safety and privacy of this program, written down where the code is, so
that a user, a packager or a stranger reading the repository does not have to guess. One row per
finding, open or closed. Nothing here is hidden because it is embarrassing; a closed row stays so
the id cannot come back unnoticed.

Round 1 was read at commit 200c143 on 2026-12-07 by four read-only reviewers, one per surface,
whose full reports, commands and harnesses are kept in `HARDEN/`. Severity words: BLOCK breaks a
contract the project states today (its README, its docs, its header comments); HOLD needs a
reader before it is a risk or not; WARN and NOTE are what they say; OPP is an opportunity,
something to realise rather than a risk. State: OPEN, FIXED (a commit names it), ACCEPTED (kept,
with the reason in the row), RETIRED (out of scope; the id is never reused).

## How to read the ledger

Nine tab-separated columns inside the ```` ```harden ```` block below. `where` is a path and line
in this tree. `falsifier` is the test whose passing would show the row wrong; a row with none is
an opinion, and the tooling refuses it. `back` names what the row stands on; `fwd` names the fix
(`commit:SHA`) or a plan pointer.

The four reviewers ran in parallel and numbered their own findings independently, so their reports
reuse low ids. The ledger ids here are a single global sequence. A row's `back` column names the
report file and that report's own local finding id, for example `HARDEN/server.md#H-013`; follow
it there for the Observed and Judged evidence. The map is: core.md H-001..H-016 are ledger
H-001..H-016; crypto-transport.md H-001..H-012 are ledger H-017..H-028; server.md H-013..H-022 are
ledger H-029..H-038; aux-supply-privacy.md H-013..H-037 are ledger H-039..H-063.

## What holds (so it is written down)

Every core frame handler checks its fixed and variable lengths before reading, and `chan_id` is a
`uint8` indexing a 256-entry table, so the wire parser has no direct out-of-range index; the one
memory-safety fault found (H-001) was in the fragment compaction, now fixed and guarded by a
falsifier. In the crypto decorator the AEAD tag is verified before any plaintext is returned, the
replay window advances only after authentication, nonces are per-direction 1-based counters that
refuse to wrap, directional keys block reflection, the transcript binds both ephemerals and
statics in role order plus the PSK and a label, and there is no plaintext fallback in
`nc_crypto_open`. In the server layer the admission cookie is keyed BLAKE2b over the full packed
peer address compared in constant time, so a cookie minted for one ip:port is rejected from
another (reviewer-reproduced), and a forged-source cold INIT takes no slot and allocates nothing,
so the header's "a spoofed-source flood allocates nothing" claim holds. The auxiliary parsers
(discovery beacon, STUN, reach, the auth messages, the keystore files) bound every length and
count checked this round, with no out-of-bounds read or write found in their decode paths. There
is no telemetry, and no library code logs peer addresses.

## Ledger

```harden
id	sev	state	area	claim	where	falsifier	back	fwd
H-001	BLOCK	FIXED	core	Fragment reassembly bounded each fragment's start offset against max_msg but not its own length, so a crafted fragment 0 of up to max_msg bytes passed and compaction memmoved the next fragment past the pool buffer (attacker bytes out of bounds)	src/netchan.c:1094;src/netchan.c:1162	HARDEN/harness/h_core_frag.c: ./h_core_frag prints survived (ASan heap-buffer-overflow in memmove before the fix); a fragment with data_len > max_frag_payload is rejected	HARDEN/core.md#H-001	commit:9cf9e46
H-002	BLOCK	FIXED	core	A reliable in-order DATA advances recv_seq and ACKs even when chan_recv_enqueue fails (ring full, pool empty, oversize), so the sender sees the seq acknowledged and the message is lost with no retransmit	src/netchan.c:1132;src/netchan.c:1209;src/netchan.c:707	Feed 64 in-order 1-byte reliable messages without reading them; the next ACK must carry 62, not 63 (passing means delivery was not falsely acknowledged)	HARDEN/core.md#H-002	commit:edead2b
H-003	BLOCK	FIXED	core	nc_compute_layout multiplied the pool dimensions with no overflow check, so an overflowing sizing wrapped to a small total and netchan_open_sized returned a non-NULL undersized connection, against the header's "NULL on a bad sizing"	src/netchan.c:404;src/netchan.c:1465	HARDEN/harness/h_size.c: netchan_footprint(pool_bufs=2, max_msg=2^63) returns 0 and open returns NULL, and the default sizing is still accepted	HARDEN/core.md#H-003	commit:9cf9e46
H-004	HOLD	FIXED	core	All frame authority rests on the plaintext 32-bit conn_id (a bearer token); the move-the-session-to-itself vector is now gated by a keyed proof over a per-connection secret, and the residual bearer-token trust is a documented, accepted contract that the nc_crypto decorator closes for untrusted peers	src/netchan.c:1215;HARDEN/DESIGN-migration-key.md	With a migration secret set, a PATH_RESPONSE echoing the raw nonce does not migrate the session and SipHash(migrate_key, nonce) does (harness h_core_migratekey.c); the residual bearer model is accepted and the nc_crypto contract is stated in docs/content/architecture/index.md	HARDEN/core.md#H-004	commit:8e0f394
H-005	WARN	FIXED	core	Partial fragment reassemblies never expire: 4 incomplete messages per channel pin the frag slots and their pool buffers forever, so ordinary unreliable loss eventually blocks all later fragmented messages on that channel	src/netchan.c:781;src/netchan.c:2152	After 4 partial reassemblies, advance now_ms by 60000, service, then deliver a new complete fragmented message; its delivery proves an expiry exists	HARDEN/core.md#H-005	commit:e3c981f
H-006	WARN	FIXED	core	Out-of-order reliable frames (seq in recv+1..+63) each take a pool buffer with no reaper, so 63 forged frames pin the pool and local writes then return NOMEM; the first copy of a seq wins, so forged content displaces the genuine frame	src/netchan.c:1189;src/netchan.c:466	Feed 63 out-of-order reliable frames, then attempt 32 local writes; at least 32 succeed only if the reorder buffer does not monopolise the pool	HARDEN/core.md#H-006	commit:e3c981f
H-007	WARN	FIXED	core	ACK retires reliable outgoing entries that were never transmitted (no frag_sent check), counting them acked and freeing their buffers, so a forged early ACK drops a message the sender still owed	src/netchan.c:1280	Write seq 0 but do not send it, feed ACK(0): msgs_acked must stay 0 (it becomes 1 today)	HARDEN/core.md#H-007	commit:1a81466
H-008	WARN	FIXED	core	At recv_seq wrap to 0 the ACK carries 0 meaning seq 0 received, so a duplicate of 65535 makes the sender retire an unreceived seq 0	src/netchan.c:1294	After 65536 deliveries feed a duplicate of seq 65535 and read the ACK: it must report 65535, not 0	HARDEN/core.md#H-008	commit:e3c981f
H-009	WARN	FIXED	core	Frames are not gated by role or state: a server object accepts REDIRECT, ACCEPT revives a NEW or CLOSED client (NEW has local_id 0 so conn_id 0 passes the id check), and CHANNEL_OPEN is accepted in NEW or CLOSED	src/netchan.c:884;src/netchan.c:904;src/netchan.c:1038	Feed REDIRECT to a connected server object: it consumes the frame and queues no event; feed ACCEPT to a NEW or CLOSED client: state is unchanged and no event queued; feed CHANNEL_OPEN in NEW: no channel is opened	HARDEN/core.md#H-009	commit:1a81466
H-010	WARN	FIXED	core	The event ring holds 15 usable entries and silently drops the overflow, so one datagram carrying 20 zero-length in-order DATA frames then a DISCONNECT loses the DISCONNECTED event the app needs to reap	src/netchan.c:492;src/netchan.c:2351	Feed that datagram and poll every event: DISCONNECTED must appear	HARDEN/core.md#H-010	commit:80de85e
H-011	WARN	FIXED	core	A holder of the conn_id can displace an in-flight migration candidate by rotating source addresses (each replaces the candidate and nonce), and each trigger sends up to 4 PATH_CHALLENGE datagrams to a spoofed address (a reflector)	src/netchan.c:1477	Trigger candidate C1, read its nonce, trigger C2, then echo C1's nonce from C1: C1 must be adopted (today it is not)	HARDEN/core.md#H-011	commit:cf460c8
H-012	WARN	FIXED	core	netchan_config accepts any mtu; an mtu below 15 wraps max_frag_payload so the fragment offset wraps and the reassembly bound passes for a wild offset, and an mtu below 7 underflows the control flush	src/netchan.c:1619;src/netchan.c:630	netchan_config(mtu=10) then feed a fragment: the config is refused, or no write lands outside the buffer under ASan	HARDEN/core.md#H-012	commit:1a81466
H-013	NOTE	FIXED	core	The first packet adopts peer_addr with no return-routability check (it relies on the caller's cookie), and a PATH_CHALLENGE reply is sent to peer_addr rather than the challenging address, contradicting the comment at the call	src/netchan.c:1046;src/netchan.c:1844	Feed a PATH_CHALLENGE and send: the PATH_RESPONSE is addressed to peer_addr and carries the echoed nonce (the deliberate reply-to-peer_addr behavior, now documented; reply-to-source would reflect to a conn_id holder's spoofed source)	HARDEN/core.md#H-013	commit:4d025af
H-014	NOTE	FIXED	core	When /dev/urandom is unavailable the fallback for ids and migration nonces is a clock-timed multiply XOR a stack address, which is weak and partially predictable	src/netchan.c:178;src/netchan.c:215	Built -DNETCHAN_NO_OS_RANDOM to force the fallback, 2000 drawn ids are all distinct and a nonce's two words differ (the old mixer collided within a millisecond); getrandom(2) is now the primary Linux source so the fallback is reached far less often, and it is still not cryptographic (that needs nc_crypto)	HARDEN/core.md#H-014	commit:98c5fe0
H-015	NOTE	FIXED	core	CHANNEL_OPEN does not validate dir or type, so a dir other than 0 or 1 becomes a sender role	src/netchan.c:1047	Feed CHANNEL_OPEN with dir=7: no channel is opened (c->channels[id] stays NULL)	HARDEN/core.md#H-015	commit:1a81466
H-016	NOTE	FIXED	core	STREAM channels are never retransmitted, and bytes_in_flight underflows for non-reliable types because it is only incremented for RELIABLE	src/netchan.c:2127;src/netchan.c:2268	Open a stream channel, write and send, drop the ACK, pass the timeout: retransmissions must be greater than 0	HARDEN/core.md#H-016	commit:e3c981f
H-017	BLOCK	FIXED	transport	A WebSocket frame declaring a near-2^64 payload made hdr+plen wrap, so the fully-arrived check passed, payload_len came back SIZE_MAX, and a masked frame would unmask about 2^64 bytes past the buffer	transport/nc_ws.c:303	HARDEN/harness/h_ws_len.c: a frame with a 2^64-near length returns -1 (survived); before the fix it returned 9 with payload_len SIZE_MAX	HARDEN/crypto-transport.md#H-001	commit:9cf9e46
H-018	HOLD	FIXED	crypto	A low-order peer static key (u=1) is not rejected, so the derived static-key material becomes all-zero and static-key authentication is bypassable when the app's verify hook accepts it; pinning a known key rejects it	crypto/nc_crypto.c:188	A u=1 static HELLO sets the failed flag or leaves nc_crypto_ready() at 0 (harness h_crypto_handshake.c)	HARDEN/crypto-transport.md#H-002	commit:c8530ec
H-019	HOLD	FIXED	crypto	On the responder the first unauthenticated HELLO wins, so a spoofed HELLO poisons the session, and a verify rejection latches the failed flag permanently so a later genuine HELLO cannot recover	crypto/nc_crypto.c:373;crypto/nc_crypto.c:417	A responder fed a rejected HELLO then the genuine pinned HELLO becomes ready, and the prior verify failure is cleared (harness h_crypto_retry.c); the residual first-bind in accept-any mode is closed by the nc_server admission cookie, documented in nc_crypto.h	HARDEN/crypto-transport.md#H-003	commit:efe862c
H-020	WARN	FIXED	crypto	The initiator sets have_key at key derivation, before any peer DATA has authenticated the handshake, so there is no key confirmation before it reports ready	crypto/nc_crypto.c:405;crypto/nc_crypto.h:146	ready stays keys-derived, but nc_crypto_peer_confirmed() is false until a peer DATA opens and true after, and the header draws the distinction (harness h_crypto_handshake.c)	HARDEN/crypto-transport.md#H-004	commit:c8530ec
H-021	WARN	FIXED	transport	nc_ws_frame_build shifts a size_t by 56 on a 32-bit build (undefined behaviour) and its hdr+payload_len capacity check can wrap	transport/nc_ws.c:350;transport/nc_ws.c:384	On a 32-bit build a 70000-byte payload emits the 8 length bytes 00 00 00 00 00 01 11 70 and a wrapping payload_len is refused (harness h_ws_frame.c -m32)	HARDEN/crypto-transport.md#H-005	commit:d5d0b9f
H-022	WARN	FIXED	transport	The WebSocket parser does not enforce mask-on-client, reserved bits zero, opcode validity, the 125-byte control-frame limit, or fragmentation rules	transport/nc_ws.c:288	nc_ws_frame_parse takes a role flag and rejects an unmasked client frame, a set RSV bit, an undefined opcode, a wrong-masked frame, and an over-long or fragmented control frame (harness h_ws_frame.c)	HARDEN/crypto-transport.md#H-006	commit:d5d0b9f
H-023	WARN	FIXED	transport	Beyond the new 1 MiB cap the parser still returns 0 (keep waiting) for any shorter declared length, so a peer can declare a large frame and hold the caller's buffer without ever sending the body	transport/nc_ws.c:311;transport/nc_ws.h:80	The NC_WS_MAX_PAYLOAD cap bounds per-frame buffer memory (already enforced), and the header now states the parser is stateless and the caller must apply a receive deadline for a frame that never completes; a per-connection deadline is the documented caller contract	HARDEN/crypto-transport.md#H-007	commit:d5d0b9f
H-024	NOTE	FIXED	crypto	eph_sk, static_sk, psk, tx_key and rx_key are never wiped and there is no destroy function, so session secrets linger in freed or reused memory	crypto/nc_crypto.c:280;crypto/nc_crypto.c:209	nc_crypto_destroy zeroes every secret field with crypto_wipe, and eph_sk is wiped right after derivation (harness h_crypto_handshake.c)	HARDEN/crypto-transport.md#H-008	commit:c8530ec
H-025	NOTE	ACCEPTED	crypto	A NULL cfg yields an unauthenticated NN session; accepted because it is the documented behaviour of an optional, caller-selected mode	crypto/nc_crypto.c:221	Documented: the header states NULL cfg means no authentication	HARDEN/crypto-transport.md#H-009	-
H-026	NOTE	FIXED	transport	An IPv4-mapped IPv6 source packs as family 6, so one host appears as two distinct nc_addr values, and scope_id and flowinfo are dropped	transport/nc_udp.c:27	nc_udp_from_sockaddr canonicalizes ::ffff:a.b.c.d to family 4 so it packs identically to a.b.c.d (harness h_udp_mapped.c); the dropped scope_id for link-local is documented at the call and a caller must not key identity on a link-local peer	HARDEN/crypto-transport.md#H-010	commit:d5d0b9f
H-027	NOTE	FIXED	crypto	If fill_random fails and its return is ignored the ephemeral public key is left zero; the peer rejects the zero point, so the handshake fails closed rather than open	crypto/nc_crypto.c:261;crypto/nc_crypto.c:171	nc_crypto_handshake_packet refuses to emit a zero ephemeral, so the sender fails closed too, and a peer fed one still does not become ready (harness h_crypto_handshake.c)	HARDEN/crypto-transport.md#H-011	commit:c8530ec
H-028	OPP	ACCEPTED	crypto	Ephemeral seed reuse is undetectable and reproduces the same keys and counters; a guard or a documented contract would catch misuse	crypto/nc_crypto.c:226;crypto/nc_crypto.h:60	Accepted: the struct is single-session by contract (nc_crypto.h) and keeps no cross-session state, so it cannot detect a reused seed; the caller contract that a seed must never be reused is documented	HARDEN/crypto-transport.md#H-012	-
H-029	HOLD	FIXED	server	A cookie-valid INIT with an unsupported wire version takes a slot that is never reaped, so one real address can pin all max_peers slots permanently	server/nc_server.c:534	A bad-version (0x7f) cookie INIT leaves peer_count at 0 and a later legitimate peer is still admitted; the slot is released when the handshake does not reach CONNECTED (h_server check_badversion_leak)	HARDEN/server.md#H-013	commit:3f159a6
H-030	WARN	FIXED	server	Cookie validity is counted in rotation calls, not elapsed time, so an idle server with no intervening service call accepts a cookie minted many intervals earlier	server/nc_server.c:260	A cookie minted at t=1000 is rejected after one rotation call at t=3001 (two elapsed intervals), because rotation now steps once per elapsed interval, capped at 2 (h_server check_rotate_idle)	HARDEN/server.md#H-014	commit:3f159a6
H-031	WARN	FIXED	server	Cookie rotation fails open: on a fill_random failure the old secret is kept in both generations and the timer is advanced, extending the stale-cookie window	server/nc_server.c:289	A rotation whose RNG fails commits nothing and does not advance the timer, so after recovery the elapsed-time schedule rotates twice and retires the pre-failure cookie (h_server check_rotate_failopen, RNG forced via NC_SERVER_FILL_HOOK)	HARDEN/server.md#H-015	commit:3f159a6
H-032	WARN	FIXED	server	There is no per-address admission quota, so one address that completes a single cookie round trip can fill every slot and lock a legitimate client out	server/nc_server.c:512	With max_peers_per_addr 2, three handshakes from one address leave the live count at 2 (h_server check_per_addr_cap)	HARDEN/server.md#H-016	commit:3f159a6
H-033	WARN	FIXED	server	The challenge to an unverified source is 25 bytes for a 12-byte cold INIT and is sent to the (possibly spoofed) source, a small reflector amplifier (not a stated-contract break)	server/nc_server.c:488;src/netchan.c:705	A 12-byte cold INIT draws no reply; the client pads a cold INIT to NETCHAN_INIT_MIN_BYTES and the server drops a shorter one (h_server check_amplification)	HARDEN/server.md#H-017	commit:3f159a6
H-034	NOTE	FIXED	server	The challenge ring holds 64 and drops silently when full while challenges always precede peer output in send_next, so a burst of forged INITs can starve a legitimate challenge	server/nc_server.c:616	With a peer's accept pending and four forged challenges queued, the first datagram out is the peer's; send_next now interleaves challenges with peer output (h_server check_interleave)	HARDEN/server.md#H-018	commit:3f159a6
H-035	NOTE	FIXED	server	The cookie is bound to the address but not to the INIT id, so one captured cookie admits any id from that address; adding the id to the MAC is wire-neutral since the cookie is opaque	server/nc_server.c:220	A cookie minted for id X is rejected when echoed for id Y from the same address; the MAC now covers the INIT id (h_server check_cookie_id)	HARDEN/server.md#H-019	commit:3f159a6
H-036	NOTE	FIXED	server	from->len is not validated, so len 0 yields an empty-message cookie shared by all unset addresses and a len above 20 over-reads the address array	server/nc_server.c:466	nc_server_feed with from.len 0 and with 200 both return NETCHAN_ERR and emit nothing; the len 200 over-read is gone (h_server check_len, ASan)	HARDEN/server.md#H-020	commit:3f159a6
H-037	NOTE	FIXED	server	An INIT carrying an established peer's server-minted id (cleartext on path) is routed to that peer before any cookie check, refreshing its idle timer	server/nc_server.c:497	A cold INIT bearing an admitted peer's id, replayed from a third address, does not make the peer re-send its accept; an INIT reaches a peer only from that peer's address (h_server check_init_from_match)	HARDEN/server.md#H-021	commit:3f159a6
H-038	NOTE	FIXED	server	Cold-path cost is O(max_peers): a linear slot_for_client scan per INIT and a full hash rebuild per reap	server/nc_server.c:171;server/nc_server.c:546	The slot scan and the rebuild are gone: a second table keyed by INIT id and backward-shift deletion keep the cold path O(1); the deletion keeps every surviving key on a crafted probe chain findable (h_server check_ht_delete)	HARDEN/server.md#H-022	commit:3f159a6
H-039	HOLD	FIXED	auth	A failed 8 MiB Argon2 allocation makes stretch() return an all-zero key, and ks_keyfile_generate then seals the secret under that zero key and returns KS_OK	auth/keystore.c:154;auth/keystore.c:414	keyfile_generate with a passphrase and malloc forced to fail returns KS_ERR and writes nothing	HARDEN/aux-supply-privacy.md#H-013	commit:39ffb7c
H-040	HOLD	FIXED	auth	ks_passwd_add writes user names unvalidated into a line-oriented file, so an app that registers a peer-supplied name lets "alice\nadmin" create a second account	auth/keystore.c:355;auth/nc_auth.c:298	ks_passwd_add rejects a name containing newline, carriage return, space, or NUL	HARDEN/aux-supply-privacy.md#H-014	commit:39ffb7c
H-041	WARN	FIXED	auth	The documented inbound caps (NAME 32, LABEL 128, VALUE 256, TOKEN 64) are not enforced on decode, so answers and BEGIN resume tokens up to about 2000 bytes reach the application	auth/nc_auth.h:93;auth/nc_auth_ia.c:1087	A 1000-byte answer value or a 200-byte BEGIN token is rejected	HARDEN/aux-supply-privacy.md#H-015	commit:39ffb7c
H-042	WARN	FIXED	auth	ks_keyfile_generate O_TRUNCs an existing identity key with no check, and the 0600 mode is not applied to a pre-existing file	auth/keystore.c:396;auth/keystore.c:141	Regenerating over an existing key returns KS_ERR, or leaves the file at mode 0600	HARDEN/aux-supply-privacy.md#H-016	commit:39ffb7c
H-043	WARN	FIXED	supply	tools/vendor.sh installed a fetched tarball with no digest check, so a tampered or moved upstream was taken on trust	tools/vendor.sh:206;tools/vendor.sh:218	vendor.sh fetches the release asset and its .sha256 and exits non-zero on a mismatched or missing checksum (h_supply.sh H-043)	HARDEN/aux-supply-privacy.md#H-017	commit:aa0f08e
H-044	WARN	FIXED	supply	VENDORING.md's first one-liner piped a fetched script into sh and called tags immutable, and the release body repeated a curl-into-sh	VENDORING.md:23;tools/vendor.sh:9	The docs, the vendor.sh header, and the release notes document fetch-read-run with no curl-into-sh pipe, and the "immutable" claim is gone (h_supply.sh H-044)	HARDEN/aux-supply-privacy.md#H-018	commit:aa0f08e
H-045	WARN	FIXED	supply	The release job held contents:write for the whole workflow, built and tested in the same job, and the checkout persisted the token in .git/config	.github/workflows/release.yml:19;.github/workflows/release.yml:113	Build (contents:read) and publish (contents:write, needs:build, no repo code) are separate jobs and every checkout sets persist-credentials: false (h_supply.sh H-045)	HARDEN/aux-supply-privacy.md#H-019	commit:aa0f08e
H-046	WARN	FIXED	supply	CI downloaded a roughly 150 MB Open Watcom snapshot with no checksum and keyed the cache on a tag name	.github/workflows/ci.yml:23;.github/workflows/ci.yml:314	The snapshot is verified against a pinned sha256 before extraction and the digest is in the cache key (h_supply.sh H-046)	HARDEN/aux-supply-privacy.md#H-020	commit:8c73f5d
H-047	WARN	FIXED	docs	The repository had no SECURITY file and no disclosure text, so there was no private route to report a vulnerability	SECURITY.md:1	A SECURITY.md exists and names a private reporting channel	HARDEN/aux-supply-privacy.md#H-021	commit:9cf9e46
H-048	WARN	FIXED	privacy	examples/auth/auth_client.c sends the local $USER as the default login name, contrary to the beacon header's own rule about login names	examples/auth/auth_client.c:516	Without --user the name sent is a neutral default such as "player"	HARDEN/aux-supply-privacy.md#H-022	commit:39ffb7c
H-049	NOTE	FIXED	auth	An embedded NUL inside a wire string is treated as a record boundary by next_str and value_of, a parse differential with the application's view (no bounds error)	auth/nc_auth_ia.c:264;auth/nc_auth_ia.c:620	unpack rejects a record containing a 0x00 byte	HARDEN/aux-supply-privacy.md#H-023	commit:39ffb7c
H-050	NOTE	FIXED	auth	MSG_OK is accepted at any length while METHODS and FAIL check len==2, an inconsistency a fuzzer or a buggy peer can exploit for confusion	auth/nc_auth.c:225	A 9-byte MSG_OK is rejected	HARDEN/aux-supply-privacy.md#H-024	commit:39ffb7c
H-051	NOTE	FIXED	aux	nc_reach_session trusts nc_addr.len with no check against NC_ADDR_MAX (20), so a caller-filled len above 20 over-reads the address array (in-tree callers do not do this)	reach/nc_reach.c:51;src/nc_addr.h:23	nc_reach_session with an addr len above 20 returns NC_REACH_ERR	HARDEN/aux-supply-privacy.md#H-025	commit:39ffb7c
H-052	NOTE	FIXED	aux	nc_beacon_build silently drops a 65-byte name and still returns success, so an over-long name is truncated without the caller knowing	discovery/nc_beacon.c:108	build returns NC_BEACON_ERR for a 65-byte name	HARDEN/aux-supply-privacy.md#H-026	commit:39ffb7c
H-053	NOTE	FIXED	aux	beacon_demo prints the peer-supplied name with %s, so control bytes from the LAN reach the terminal	examples/discovery/beacon_demo.c:340	Names are filtered for control bytes before printing	HARDEN/aux-supply-privacy.md#H-027	commit:39ffb7c
H-054	NOTE	ACCEPTED	privacy	The NAT room code is a reversible encoding of the public IPv4 and port with no key, so anyone with the code learns the address; accepted because the header states a room code is an address and not a secret, which is the design	nat/nc_nat.c:172	Decoding the room code requires a secret	HARDEN/aux-supply-privacy.md#H-028	-
H-055	NOTE	ACCEPTED	privacy	The beacon instance and identity key are stable identifiers visible on the LAN; accepted because a discovery beacon exists to be recognised across announces, so a stable instance is inherent, and the identity key is the server's advertised public key by design. The demo's getpid() instance is a demo choice, not library behaviour	discovery/nc_beacon.h:95;examples/discovery/beacon_demo.c:280	The instance changes per restart and is not the process id	HARDEN/aux-supply-privacy.md#H-029	-
H-056	NOTE	FIXED	auth	The keystore ignores fprintf and fclose results and returns KS_OK on a truncated or failed write	auth/keystore.c:228;auth/keystore.c:402	A write that fails mid-file returns KS_ERR	HARDEN/aux-supply-privacy.md#H-030	commit:39ffb7c
H-057	NOTE	FIXED	auth	Secret-key hex copies are left unwiped on the stack after the keystore uses them	auth/keystore.c:240;auth/keystore.c:388	crypto_wipe covers the hex buffers before the function returns	HARDEN/aux-supply-privacy.md#H-031	commit:39ffb7c
H-058	NOTE	ACCEPTED	auth	The login attempt cap of 6 is per connection, so nothing limits an attacker who reconnects to retry; accepted because the library is socketless and never sees the source address or holds state across connections, so cross-connection rate limiting belongs to the application that owns the socket	auth/nc_auth.h:79;auth/nc_auth.c:263	The library tracks failed attempts across connections from one source	HARDEN/aux-supply-privacy.md#H-032	-
H-059	NOTE	FIXED	supply	CI pinned most third-party actions by mutable tag, with only emsdk SHA-pinned, so a hijacked tag ran in CI	.github/workflows/ci.yml:33;.github/dependabot.yml:1	Every third-party action across the workflows is pinned to a 40-hex commit SHA, and dependabot.yml keeps the pins current (h_supply.sh H-059)	HARDEN/aux-supply-privacy.md#H-033	commit:8c73f5d
H-060	NOTE	FIXED	supply	pages.yml granted pages:write and id-token:write to a build job that also runs on pull_request	.github/workflows/pages.yml:75	The workflow level is contents:read and the two write scopes sit only on the deploy job (h_supply.sh H-060)	HARDEN/aux-supply-privacy.md#H-034	commit:8c73f5d
H-061	NOTE	FIXED	supply	The vendored monocypher and modular-make carried no recorded digest, so a later change could not be checked against a known-good hash	third_party/SHA256SUMS:1;module.mk:80	third_party/SHA256SUMS records the digests and make check-vendored (run in CI) verifies them (h_supply.sh H-061)	HARDEN/aux-supply-privacy.md#H-035	commit:39ee3cc
H-062	NOTE	FIXED	auth	A kdf "none" key file is not checked for the public key matching the secret key on load	auth/keystore.c:501	Loading a key file whose pk does not match its sk is rejected	HARDEN/aux-supply-privacy.md#H-036	commit:39ffb7c
H-063	OPP	FIXED	supply	No fuzz target covered the beacon, STUN, reach, auth decoders, or keystore; a FUZZ_STANDALONE target now exists for each, replayed by the suite and live-fuzzed in a CI matrix job	tests/fuzz_beacon.c;tests/fuzz_stun.c;tests/fuzz_reach.c;tests/fuzz_auth.c;tests/fuzz_keystore.c;.github/workflows/ci.yml	Each parser fuzz target builds and replays its corpus in CI (make run-tests) and runs a live libFuzzer session; reviewer-run 20s sessions were clean under ASan/UBSan	HARDEN/aux-supply-privacy.md#H-037	commit:7b8a33b
```

## Round log

- 2026-12-08, round 2 phase 5, supply chain at aa0f08e, 8c73f5d, 39ee3cc: the
  seven supply-chain rows, the last open findings on the ledger. FIXED: H-043
  and H-044 and H-045 in aa0f08e (vendor.sh verifies a hashed release asset, the
  docs drop curl-into-sh and the "immutable" claim, release.yml splits read-only
  build from a code-free publish job with persist-credentials: false), H-046 and
  H-059 and H-060 in 8c73f5d (Open Watcom snapshot sha256-checked before extract,
  every action pinned to a commit SHA with a dependabot.yml to keep them current,
  Pages write scopes moved to the deploy job), H-061 in 39ee3cc
  (third_party/SHA256SUMS plus make check-vendored in CI). One harness,
  h_supply.sh, bundles runnable shell and structural falsifiers, each verified
  discriminating by restoring the pre-fix file. An owner decision drove H-043:
  a hashed release asset, not a signature, and not the unstable on-demand
  archive. No tag was pushed and no release cut, so the release and pages
  changes take effect only when the owner next tags; signing was left for later.
  The ledger now has zero open rows.
- 2026-12-08, round 2 phase 4, server at 3f159a6: the ten server-admission rows.
  FIXED in 3f159a6: H-029 (release a slot when the handshake does not reach
  CONNECTED), H-030 (rotate the cookie secret by elapsed time, capped at two
  generations), H-031 (commit a rotation only on RNG success and leave the timer
  untouched on failure), H-032 (per-address live-peer cap, new cfg field
  max_peers_per_addr), H-033 (pad a cold INIT to NETCHAN_INIT_MIN_BYTES and drop
  a shorter one, a core change), H-034 (interleave challenges with peer output in
  send_next), H-035 (bind the cookie MAC to the INIT id), H-036 (reject an unset
  or oversized source address), H-037 (route an INIT to a peer only from that
  peer's address), H-038 (second id table and backward-shift deletion for an O(1)
  cold path). One harness, h_server.c, a unity build with one check per finding,
  each verified discriminating against the bug reintroduced into a copy of the
  fixed file. Two falsifiers (H-031, H-037) were amended to match the
  owner-chosen fix shape; the originals are recorded in HARDEN/server.md. The
  fill_random test seam is guarded by NC_SERVER_FILL_HOOK, never set in a build.
  The server surface now has no open rows; remaining on the ledger: the supply
  chain (phase 5), H-043..H-046 and H-059..H-061.
- 2026-12-08, round 2 phase 4, transport at d5d0b9f: the four transport rows.
  FIXED in d5d0b9f: H-021 (nc_ws_frame_build widens the length shift so a 32-bit
  size_t is defined, and refuses a wrapping payload_len), H-022 (nc_ws_frame_parse
  takes a role flag and enforces the RFC 6455 frame rules: mask-per-role,
  reserved bits, opcode validity, control-frame limits), H-023 (the 1 MiB cap
  bounds per-frame memory and the header now documents that the caller must apply
  a receive deadline, which a stateless parser cannot), H-026 (IPv4-mapped IPv6
  canonicalized to family 4 so one host is one nc_addr). Call sites updated
  (gateway passes NC_WS_SERVER). Harnesses h_ws_frame.c (built -m32 for H-021) and
  h_udp_mapped.c, both verified discriminating. The transport surface now has no
  open rows; remaining on the ledger: the server-admission cluster
  (H-029..H-038) and supply chain (phase 5).
- 2026-12-08, round 2 phase 4, H-019 at efe862c: spoofed-HELLO poisoning and the
  permanent failed latch. Resolved by the owner's choice of a non-latching retry
  in the library (over a document-only cookie contract). A rejected HELLO before
  keys exist no longer kills the session: consume_hello records the verdict but
  leaves have_key clear, and nc_crypto_open no longer blocks on failed, so a
  later genuine HELLO still establishes the session (for responder and initiator
  alike). The have_key gate still prevents mid-session re-key. nc_crypto_failed
  is redefined as informational. The residual accept-any first-bind is closed by
  the nc_server admission cookie, documented in nc_crypto.h. Harness
  h_crypto_retry.c, verified discriminating. The crypto surface now has no open
  rows; what remains on the ledger is the transport rows (H-021, H-022, H-023,
  H-026), the server-admission cluster (H-029..H-038), and supply chain (phase
  5).
- 2026-12-08, round 2 phase 4, crypto at c8530ec: four decorator rows resolved,
  one accepted. FIXED in c8530ec: H-018 (derive_session rejects a low-order peer
  static key, mirroring the ephemeral check), H-020 (ready kept as keys-derived,
  new nc_crypto_peer_confirmed set when a peer DATA opens, header clarified),
  H-024 (nc_crypto_destroy wipes the struct and eph_sk is wiped after
  derivation), H-027 (handshake_packet refuses a zero ephemeral so the sender
  fails closed too). ACCEPTED: H-028 (a single-session struct cannot detect seed
  reuse; the no-reuse contract is documented). Harness h_crypto_handshake.c
  covers the four fixes and was verified discriminating against the pre-fix
  low-order-static acceptance. Still OPEN in crypto: H-019 (a first spoofed
  HELLO poisons the responder and a verify rejection latches it dead), the
  owner's decision; plus the transport rows H-021, H-022, H-023, H-026 and the
  server-admission cluster, untouched this round.
- 2026-12-08, round 2 phase 4, H-004 at 8e0f394: the plaintext-conn_id trust
  model. Resolved by the owner's decision to key the migration gate (the chosen
  option over declaring the bearer model and relying on the decorator alone). A
  per-connection secret is minted at netchan_accept, carried once in
  CONNECT_ACCEPT (grown to 26 bytes), and stored by the client; the migration
  PATH_RESPONSE now carries SipHash-2-4(migrate_key, nonce) instead of the echoed
  nonce, so a party that knows only the conn_id cannot pass the gate. SipHash is
  added as small static functions, keeping the core free of a crypto-library
  link. Scope: closes the move-the-session vector against an observer of a
  mid-session datagram only; the general bearer-token trust remains a documented,
  accepted contract (untrusted peers must use nc_crypto), stated in
  docs/content/architecture/index.md and HARDEN/DESIGN-migration-key.md. The
  falsifier was amended from a decorator-assumption to the runnable keyed-gate
  check (harness h_core_migratekey.c). This closes the last open core row; the
  remaining ledger work is the crypto decorator (phase 4 proper) and supply chain
  (phase 5).
- 2026-12-08, round 2 phase 3, H-014 at 98c5fe0: weak id/nonce fallback. FIXED
  in 98c5fe0: getrandom(2) is tried first on Linux so ids and path nonces come
  from the OS even where /dev is not mounted, and the last-resort mixer (reached
  only when every OS source fails) gains a per-call counter and a splitmix64
  finalizer so it no longer repeats within a millisecond or halves a nonce. The
  mixer is still not cryptographic by design; the comment points a deployment
  that needs unguessable ids at the nc_crypto decorator. The finding moved from
  "reasoned only" to runnable: NETCHAN_NO_OS_RANDOM forces the fallback and
  harness h_core_rng.c checks for collisions and halved nonces. This closes the
  last open core robustness row; H-004 (HOLD) is the only core row left and
  awaits the threat-model decision.
- 2026-12-08, round 2 phase 3, H-013 at 4d025af: PATH_CHALLENGE reply address.
  Resolved as deliberate behavior with corrected documentation (the user chose
  this over the QUIC-style reply-to-source alternative). The PATH_RESPONSE is
  sent to peer_addr, which in a single-side migration is the challenger, so the
  echo reaches it; replying to the datagram source would turn a conn_id holder
  into a reflector. The misleading comment claiming reply-to-source was the
  actual defect and is corrected, and the first-packet peer_addr adoption is
  documented as cookie-gated. The ledger falsifier was amended: it asserted the
  reply must go to the challenge source (the behavior we deliberately did not
  adopt), so it now pins the chosen reply-to-peer_addr behavior with a runnable
  check (harness h_core_pathreply.c). Still OPEN in core: H-014 (weak fallback
  RNG, environment-dependent).
- 2026-12-08, round 2 phase 3, H-011 at cf460c8: migration-candidate
  displacement. FIXED in cf460c8: path_challenge_begin ignores a new candidate
  while a validation is in flight, so one return-routability challenge runs at a
  time and a conn_id holder can no longer rotate source addresses to reset the
  nonce (defeating a genuine candidate's echo) or aim a fresh PATH_CHALLENGE
  burst at each spoofed address. Harness h_core_migration.c reproduces the
  displacement and was verified discriminating against the pre-fix tree. Still
  OPEN in core: H-013 (path challenge reply address, hangs on the H-004
  threat-model decision) and H-014 (weak fallback RNG, environment-dependent).
- 2026-12-08, round 2 phase 3, H-010 at 80de85e: the event-ring overflow. FIXED
  in 80de85e: EV_DATA is coalesced to one queued event per channel so a data
  burst can no longer fill the 15-entry ring, and DISCONNECTED is delivered from
  a connection-level flag surfaced by netchan_poll after the ring drains rather
  than pushed into the ring, so a full ring can never swallow it. This was the
  user's ring-policy decision (coalesce plus guarantee the terminal event).
  Harness h_core_events.c reproduces the original drop. Still OPEN in core:
  H-011 (migration candidate displacement), H-013 (path challenge reply
  address), H-014 (weak fallback RNG); the first two hang on the H-004
  threat-model decision, H-014 is environment-dependent.
- 2026-12-08, round 2 phase 3 continued at e3c981f: four more core robustness
  rows. FIXED in e3c981f: H-005 (netchan_service reaps a partial reassembly idle
  past NC_FRAG_TIMEOUT_MS), H-006 (out-of-order reliable frames may take at most
  half the pool, so the send path is never starved), H-008 (the ACK reports
  recv_seq - 1 with 16-bit wrap, gated by recv_started, so it is 65535 not 0
  after the wrap and is never sent before the first delivery), H-016 (stream
  channels are retransmitted and tracked in bytes_in_flight like reliable, only
  unreliable is fire-and-forget). Harness h_core_resource.c runs one
  discriminating check per finding under ASan/UBSan; survived on the fixed tree.
  Still OPEN in core: H-010 (event ring drops DISCONNECTED), H-011 (migration
  candidate displacement), H-013 (path challenge reply address), H-014 (weak
  fallback RNG). The first three are the ones the user is deciding on; H-014 is
  environment-dependent. Not done here: crypto handshake (phase 4), supply chain
  (phase 5).
- 2026-12-08, round 2 phase 3 at 1a81466: core robustness. FIXED in edead2b:
  H-002, the one BLOCK (a full reliable receiver over-acked a dropped message);
  the receive path no longer advances recv_seq or acks when the enqueue fails,
  so the sender's retransmit carries the backpressure. See
  HARDEN/DESIGN-reliable-backpressure.md and harness h_core_backpressure.c.
  FIXED in 1a81466: H-007 (an ACK with attempts==0 cannot retire an unsent
  entry), H-009 (an ACCEPT drives only a CONNECTING or REDIRECTING client, a
  REDIRECT to a server object queues no event, a CHANNEL_OPEN is ignored
  outside CONNECTED), H-012 (mtu clamped to NC_MIN_MTU=48), H-015 (CHANNEL_OPEN
  rejects an out-of-range type or direction). Harness h_core_gating.c runs one
  check per finding under ASan/UBSan; survived on the fixed tree. The H-009
  falsifier was amended: the fix consumes and ignores an out-of-state frame
  rather than returning a protocol error, matching how the other frame handlers
  already treat unsolicited frames; the recorded test now asserts no event and
  no channel rather than a protocol error. Still OPEN in core: H-005 (frag
  reaper), H-006 (reorder pool pinning), H-008 (seq-wrap ack 0), H-010 (event
  ring drops DISCONNECTED), H-011 (migration candidate displacement), H-013
  (path challenge reply address), H-014 (weak fallback RNG), H-016 (stream
  retransmit and bytes_in_flight underflow). Not done here: the crypto handshake
  rows (phase 4) and the supply-chain rows (phase 5).
- 2026-12-08, round 2 phase 2 at 39ffb7c: closed the keystore, auth, and aux
  parser findings. FIXED in 39ffb7c: H-039, H-040, H-041, H-042, H-049, H-050,
  H-051, H-052, H-056, H-057, H-062 (keystore and auth input validation and
  fail-closed), H-048 and H-053 (example privacy). ACCEPTED with reasons in the
  row: H-054 (a room code is an address, not a secret, by design), H-055 (a
  discovery beacon is meant to be recognised, so a stable identifier is
  inherent), H-058 (cross-connection rate limiting belongs to the application
  that owns the socket, which this socketless library never sees). Unit tests
  added for the keystore name injection and the overwrite refusal; the phase 1
  fuzzers stayed clean. Not done here: the core robustness rows (phase 3), the
  crypto handshake rows (phase 4), and the supply-chain rows (phase 5).
- 2026-12-08, round 2 phase 1 at 7b8a33b: parser fuzz coverage (H-063 FIXED).
  Added FUZZ_STANDALONE targets for the beacon, STUN, reach, auth, and keystore
  decoders, each with a small checked-in corpus, wired into the suite and a CI
  matrix job. All five were fuzzed locally 20 to 25 s under ASan/UBSan with
  clang 18 (115k to 3M runs), no crash: evidence for the round-1 reading that
  these parsers bound their reads. No new findings. The remaining aux rows are
  correctness and policy, not memory safety, and are phase 2 work.
- 2026-12-07, round 1 at 200c143: 63 rows (3 BLOCK, 4 HOLD, 20 WARN, 34 NOTE, 2 OPP). 4 fixed in
  commit 9cf9e46: H-001 (fragment compaction heap overflow) and H-003 (sizing multiply overflow)
  in the core, H-017 (WebSocket 64-bit length wrap) in the transport, and H-047 (no SECURITY.md).
  Harnesses in HARDEN/harness built against the real src/netchan.c and transport/nc_ws.c under
  ASan/UBSan; each prints survived on the fixed tree. Reviewers reproduced several server and
  crypto findings in scratch harnesses (noted per report) that were not copied into the repo this
  round. Not checked this round, said plainly in the reports: no end-to-end fuzzing of the auth
  interactive method or the keystore file formats; the crypto handshake was read, not run under a
  test vector set; the CI and supply-chain findings are code-and-config reads, not executed; and
  the many core robustness findings (H-002, H-005..H-016) are reasoned from the lines, not yet
  reproduced with a committed harness.
