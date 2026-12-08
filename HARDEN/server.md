# HARDEN: server admission and routing (nc_server)

## HEADER

- Surface: server admission and routing layer (nc_server)
- Commit: 200c143
- Files in scope: server/nc_server.c (510 lines), server/nc_server.h
- Read for contract only: src/netchan.c (process_connect_init, netchan_feed, netchan_service, netchan_reset, conn_init, netchan_build_cookie_challenge, netchan_peek_id, netchan_peek_cookie, netchan_send_next), src/netchan.h, src/nc_addr.h, third_party/monocypher.c (crypto_verify16, crypto_wipe)
- Nothing in the repo was edited.
- Reproduction harness: four scratch programs under /tmp/claude-1000/s/263558217660/scratchpad/harden/ (leak.c, control.c, cookie_probe.c, idle_replay.c), compiled with ASan and UBSan against server/nc_server.c, src/netchan.c and third_party/monocypher.c. Not in the repo.
- Finding ids: crypto-transport.md already uses H-001 through H-012, so the ids here start at H-013. Renumber as needed.
- Existing tests (tests/nc_server_test.c, tests/fuzz_server_admit.c) were not read.

## OBSERVED

### Cookie construction and check

- Cookie is crypto_blake2b_keyed, 16 bytes, key = secret_cur (32 bytes), message = from->a over from->len bytes. nc_server.c:179-184.
- The MAC input is the transport address only. It does not include the INIT client id, a nonce, or an epoch. nc_server.c:179-184.
- Mint: cookie_make uses secret_cur. nc_server.c:186-191. Called on any cookie-less or failing INIT, nc_server.c:394-397.
- Check: length must equal 16 (nc_server.c:199). Compared with crypto_verify16 against secret_cur (202), then against secret_prev if have_prev (204-208). Comparison is constant time per monocypher.c:159.
- Cookie is not consumed on use. A valid cookie can be presented any number of times while its generation is held.
- Secret creation: fill_random at nc_server_create, nc_server.c:301. Failure returns NULL (302-303).
- Rotation: cookie_rotate, nc_server.c:212-227. Runs at most once per call: at entry of nc_server_feed (369) and nc_server_service (469). No catch-up loop. Sequence: secret_prev = secret_cur (221), have_prev = 1 (222), secret_cur = fill_random (223). On fill_random failure, secret_cur = secret_prev (224), so both generations equal the old secret. last_rotate_ms is reset on either path (225).
- Rotation interval: DEFAULT_ROTATE_MS 30000 (nc_server.c:34), used when cfg value is 0 (278-279).
- Wipe: nc_server_destroy wipes secret_cur and secret_prev, nc_server.c:322-323. The discarded previous generation during rotation is overwritten by memcpy at line 221, not wiped.
- fill_random, nc_server.c:42-80:
  - Windows: BCryptGenRandom, status must equal 0 (46-48).
  - macOS and BSD: arc4random_buf, no failure return (50-51).
  - Linux: getrandom loop, retries EINTR, breaks on other errors (59-68). Returns FILL_OK only if off == n (69-70).
  - Fallback: fopen /dev/urandom, fread must return n bytes (73-78).
  - Other POSIX: /dev/urandom only.

### Cold-INIT path (allocation and work per datagram)

- nc_server_feed, nc_server.c:358-420, in order:
  1. Rotate (369).
  2. id = netchan_peek_id, which is the header conn id (370). Returns 0 for len < 5 (netchan.c:1633).
  3. ht_find(id) (373). If found and used, netchan_feed to that peer and return (374-377).
  4. netchan_peek_cookie (381). Returns NETCHAN_ERR for non-INIT or malformed, and the datagram is dropped (382-383). Otherwise returns cookie length (0 for cold).
  5. slot_for_client(id) scans all max_peers slots (387, body 336-345). Found: feed to that peer, return (388-391).
  6. If clen == 0 or cookie_check fails: cookie_make, chal_enqueue, return (394-399). No slot taken.
  7. Otherwise: free_top == 0 returns 0 (403-404). Pop freelist (405), netchan_reset (406), optional netchan_config (407-412), netchan_feed (413, return value ignored), netchan_accept (414, return value ignored), used = 1 (415), client_id = id (416), live++ (417), ht_insert(netchan_id(conn)) (418).
- Allocation: nc_server.c calls malloc/calloc only in nc_server_create (274-284). No allocation in feed or send.
- Per-datagram work on the cold path: up to 2 keyed BLAKE2b in cookie_check and 1 in cookie_make, plus one linear scan of slots at line 387.
- Challenge ring: CHAL_QUEUE 64 (nc_server.c:33). chal_enqueue, lines 231-243. Keeps one entry empty. Full: silent return (237-238). Entries hold an nc_addr, client_id and cookie. Drained only by nc_server_send_next (432-443).
- Challenge wire size: netchan_build_cookie_challenge writes 7-byte header, frame type, length byte, cookie: 7 + 2 + 16 = 25 bytes (netchan.c:1605-1623, cookie_len passed as COOKIE_LEN = 16).
- Cold INIT size: header 5 (netchan.c:29) + frame 7 (netchan.c:1643-1652) = 12 bytes with no cookie.
- Challenge destination: *to = c->to = from, the unverified source address (nc_server.c:438-439).

### Send ordering

- nc_server_send_next, nc_server.c:422-460: challenges first (432-443). A challenge that does not fit buflen is skipped (442). Then round-robin over used slots from send_cursor (446-458), cursor advanced on success (455).
- netchan_send_next writes *to only if to is non-NULL (netchan.c:1893-1894), so NULL to is safe.

### Slot lifecycle and capacity

- Freelist: freelist[i] = max_peers-1-i (297), free_top = max_peers (299). Pop at 405 guarded by 403. Push in reap_slot at 353.
- reap_slot, nc_server.c:347-356: netchan_reset (350), used = 0 (351), client_id = 0 (352), push (353), live-- (354), ht_rebuild (355).
- Reap is called only from nc_server_poll, and only when netchan_poll returns 0 and netchan_state == NETCHAN_STATE_CLOSED (496-497). It is not called from service or feed.
- nc_server_poll walks slots from poll_cursor, skipping unused slots (487-488). Returns the conn pointer for the peer that had an event (491). nc_server.h:61-62 says that pointer is valid until the next poll, service or feed.
- nc_server_service, nc_server.c:462-473: rotate, then netchan_service on used slots. Does not reap.
- Server-side idle timeout in netchan_service applies only to NETCHAN_STATE_CONNECTED (netchan.c, "idle timeout" block). The CONNECTING retry branch is client-only (`!c->server`). A server-side connection in NEW or CONNECTING has no timer that closes it.

### Hash table (id -> slot)

- Struct and sizing: hent {key, slot, used}; ht_cap = next_pow2(2 * max_peers) (nc_server.c:283). Load is at most 0.5 because entries correspond to used slots, of which there are at most max_peers.
- ht_find, nc_server.c:126-142: probe bounded by ht_cap (133).
- ht_insert, nc_server.c:144-160: unbounded for(;;), relies on the load bound for a free entry (150-159). No duplicate-key check.
- ht_rebuild, nc_server.c:166-175: clears and reinserts every used slot's netchan_id. O(ht_cap + max_peers) per reap.
- Insert keys: netchan_id(conn), which is the server-minted local_id. netchan.c:815 sets local_id = nc_random_id() on the server's first INIT, in process_connect_init. The client's INIT id is stored as remote_id (814).
- Lookup keys from the wire: peek_id (370) is the header conn id. For INIT datagrams that is the client's own local_id (netchan.c:1793 writes c->local_id on INIT from the client side).
- ht_find (373) does not check `from`.
- netchan_id on a conn whose INIT was never accepted returns 0, because conn_init memsets the struct (netchan.c:1437). Insert at 418 then uses key 0.

### Wire-trusted inputs

- Header conn id (nc_server.c:370): used as a lookup key before any check.
- Header conn id on INIT (370) and frame client id (netchan.c:806): used for slot_for_client (387) and stored as client_id (416).
- Frame version (netchan.c:807-808): checked in netchan_feed, after the slot has been taken at nc_server.c:403-415.
- Cookie bytes and length (381, 394): length byte checked in netchan_peek_cookie (netchan.c:1638-1657); cookie_check requires length 16 (nc_server.c:199).
- from (nc_server.c:366-367): checked for NULL only. len is not checked against 0 or NC_ADDR_MAX (20, src/nc_addr.h:23). Provided by the application's socket code, not from the wire.

### Established-peer path

- Non-INIT datagram with server id routes to the peer (nc_server.c:373-377). netchan_feed checks conn_id == local_id for non-INIT (netchan.c:1680).
- INIT datagram whose header id matches an established peer's local_id, or whose client id matches a slot's client_id, goes to that peer's netchan_feed with the attacker's `from` (nc_server.c:373-377, 387-391). netchan_feed skips the conn_id check for INIT (netchan.c:1680), does not check `from` against peer_addr for INIT (only validate_migration on DATA or ACK frames can start a path challenge, netchan.c:1346-1364, 1687-1692), and sets last_recv_ms for every accepted datagram (netchan.c:1701).

## JUDGED

### H-013: a cookie-valid INIT with a wrong protocol version pins a slot permanently

- Sev: HOLD
- Claim: one real source address that completes one cookie round trip can occupy up to max_peers slots permanently by sending cookie-bearing INITs with an unsupported version and distinct INIT ids. Slots are never reaped, so admission from every address fails until the process restarts.
- Lines: nc_server.c:403-418 (slot taken, feed and accept results ignored at 413-414, used = 1 at 415, key inserted at 418); netchan.c:808 (version rejected before any state change), netchan.c:815-816 (state changes only after the version check); nc_server.c:496-497 (reap requires CLOSED); netchan_service idle timer applies only to CONNECTED.
- Scenario: Preconditions: the attacker has a real source address that receives the challenge. No spoofing. Steps: obtain a cookie for that address, then send max_peers INITs with version != NC_VERSION (0x03), each with a distinct INIT id and the cookie. Result: each INIT takes a slot and ends in NEW. nc_server_peer_count reaches max_peers. A legitimate client from another address is refused (nc_server.c:403-404). After an hour of service and poll, the count is unchanged.
  - Reproduced: leak.c prints peer_count=2 after two bad-version INITs, 2 for a legitimate client attempt, and 2 after one hour of service and poll.
  - Control: control.c, identical but with version 0x03, reaches CONNECTED. After one hour idle, poll reaps both and peer_count is 0. This shows the reap path works and the leak is specific to the non-CONNECTED path.
- Falsifier: after two cookie-bearing INITs with version 0x7f from address A, nc_server_peer_count must be 0 at once and still 0 after an hour of service and poll, and a legitimate peer must be admitted afterward. Passing proves the claim wrong. Current result: count 2 at each step, so the claim holds.
- Fix shape: check the frame version (and frame shape) before taking a slot. netchan_peek_cookie already reads the INIT frame, so it can also check the version byte at offset 6 of the frame. In nc_server_feed, release the slot and do not mark it used if netchan_feed or netchan_accept fails. Also have nc_server_service close and reap server-side connections that stay in NEW or CONNECTING past a bound.

### H-014: cookie validity is counted in rotation events, not time, so an idle server accepts an old cookie

- Sev: WARN
- Claim: a cookie minted at time T is accepted at time T + N rotation intervals if the server made no feed or service call in between, because rotation runs at most once per call and only when called.
- Lines: nc_server.c:212-227 (one rotation per call, time comparison only at call time), nc_server.c:369 and 469 (the only rotation triggers).
- Scenario: Preconditions: the attacker captured a cookie for address A (on path to A, or an observer on A's traffic). The server is idle, with no feed or service calls, for about 100 rotation intervals. Steps: the server minted a cookie at t = 1000 (interval 1000 ms). The next call is feed of an INIT with that cookie from A at t = 101000. Rotation runs once and moves the old secret to prev. The cookie verifies against prev. Result: admitted.
  - Reproduced: idle_replay.c prints accepted (count 1). The same cookie is rejected at t = 3002 in cookie_probe.c after two rotation calls.
- Falsifier: replay the same cookie at t = 101000 with no intervening call. Rejection proves the claim wrong. Current result: accepted, so the claim holds.
- Fix shape: rotate by elapsed time, not by call. Loop while now - last >= interval and rotate once per elapsed interval, capped at 2. Alternatively put a coarse epoch in the MAC input and check the current and previous epoch against the cookie's stated epoch, so the validity window is time-based.

### H-015: rotation fails open when fill_random fails

- Sev: WARN
- Claim: when fill_random fails during rotation, the secret is not replaced and both generations hold the same old secret, so a cookie minted before the failure verifies for as long as the failure continues.
- Lines: nc_server.c:212-227, specifically 221 (prev = cur), 223 (fill_random), 224 (cur = prev on failure), 225 (timer reset regardless).
- Scenario: Preconditions: fill_random fails at a rotation point. On Linux that needs getrandom to fail or be unavailable (ENOSYS) and fopen("/dev/urandom") to fail (for example EMFILE). Result: the timer resets, the secret does not change, and cookies minted before the failure keep verifying. Reasoned from the lines. The file has no seam for injecting failure.
- Falsifier: build with fill_random stubbed to fail for 10 consecutive rotations. A cookie minted before the first failure must be rejected while the stub is failing. Acceptance is consistent with the claim. Rejection proves the claim wrong.
- Fix shape: treat a failed rotation as a closed failure. Stop issuing challenges and admitting new peers until a rotation succeeds, or keep the rotation timer unchanged so the next call retries immediately. Do not silently keep the secret.

### H-016: no per-address admission quota, so one cookie can fill the pool from one address

- Sev: WARN
- Claim: a single real source address that completes one cookie round trip can occupy every pooled slot. The cookie is not consumed, and the dedup is by INIT id only, so the same cookie admits a new peer for each distinct INIT id.
- Lines: nc_server.c:387-391 (dedup by client_id only), 394-399 (cookie check does not record use), 403-418 (admission with no per-address count).
- Scenario: Preconditions: one real address, one cookie round trip. Steps: send INITs with distinct INIT ids and the cookie, each completing the handshake. Result: up to max_peers slots from one address. Legitimate peers are then refused (nc_server.c:403-404) until those peers are reaped.
  - Reproduced: cookie_probe.c admits 0x4003 and 0x4004 from address A with one cookie, and the count rises with each distinct id.
- Falsifier: fill max_peers slots with legitimate handshakes from A, then admit a legitimate client B. Admission of B proves the claim wrong. Current result: B refused, so the claim holds.
- Fix shape: cap live peers per source address (or per source address per window). Bind a cookie to one INIT id (see H-019). Reserve some capacity so an established address cannot take the whole pool.

### H-017: the unverified-source challenge is 25 bytes for a 12-byte request, with no cap

- Sev: WARN
- Claim: a spoofed-source flood of cold INITs makes the server send a 25-byte challenge for each 12-byte request, to the spoofed address, with no rate limit or padding requirement. The header comment does not claim anti-amplification, so this is a reflector, not a contract break.
- Lines: nc_server.c:396-398 and 431-443 (challenge queued and sent to from); netchan.c:1605-1623 (challenge is 7 + 2 + 16 = 25 bytes); netchan.c:29 and 1643-1652 (cold INIT is 5 + 7 = 12 bytes).
- Scenario: Preconditions: any sender can forge a source address. Steps: send cold INITs at rate R with forged sources. Result: the victim receives about 2.08 R bytes per second of challenges, at a rate limited only by the app's send loop and the 64-entry ring. Measured: leak.c prints challenge len=25 for a 12-byte INIT.
- Falsifier: a 12-byte cold INIT produces a reply of 12 bytes or less, or the server sends no reply to an address that has not completed an exchange. Passing proves the claim wrong. Current result: 25 bytes, so the claim holds.
- Fix shape: rate-limit challenges per source prefix, or shorten the challenge (for example an 8-byte tag). Requiring padded INITs (as QUIC does) is a protocol change and would need netchan.c work, which is acceptable here because games ship in lock step.

### H-018: the challenge ring drops silently when full, and challenges always precede peer output

- Sev: NOTE
- Claim: when the 64-entry ring is full, a legitimate cold INIT gets no challenge at all. The ring is drained only by the app's send loop, and each drain sends queued challenges before any peer datagram.
- Lines: nc_server.c:231-243 (full returns silently at 237-238), 432-443 (challenges first), 33 (CHAL_QUEUE 64).
- Scenario: Preconditions: 63 forged cold INITs arrive before the app calls send_next. Steps: a legitimate client B sends a cold INIT. Result: chal_enqueue drops it. B's netchan retries its INIT on its connect cadence, so admission is delayed, not lost. Separately, an established peer's datagram waits behind up to 63 queued challenges in each drain.
- Falsifier: fill the ring with 63 forged INITs, then feed a cold INIT from B, then drain with send_next counting datagrams to B. Expected zero. Any challenge to B means the ring does not drop it and the claim is false.
- Fix shape: interleave challenges with peer output in send_next (for example one challenge per N peer datagrams) so established traffic is not behind a flood. For the drop, a per-source limit on what enters the ring (see H-017) keeps legitimate entries available.

### H-019: the cookie is not bound to the INIT id, so one cookie admits any id from the same address

- Sev: NOTE
- Claim: a cookie minted for INIT id X from address A verifies for INIT id Y from A. The MAC input is only the address.
- Lines: nc_server.c:179-184 (MAC input is addr only), 193-210 (check has no id input), 394-399 (check does not see the id).
- Scenario: Observed. cookie_probe.c admits ids 0x4003 and 0x4004 from the same address with one cookie. Binding to the address is intact (see What holds), so a cookie is still useless from another address. The gap only lets one round trip admit several ids (H-016).
- Falsifier: a cookie minted for id X from A must be rejected for id Y from A. Acceptance proves the claim. Current result: accepted, claim holds.
- Fix shape: include the 32-bit INIT id in the MAC input alongside the address. The cookie is opaque to the client (netchan.c:1618-1621 and 1633-1657 copy bytes without interpreting them), so this changes nothing on the wire.

### H-020: nc_server_feed and nc_server_send_next accept nc_addr with len 0 or len above NC_ADDR_MAX

- Sev: NOTE
- Claim: from->len is not checked. len 0 means "unset" (src/nc_addr.h:26), and the cookie is then a MAC over an empty message, so all unset-address peers share one cookie. len above 20 makes cookie_with read beyond a[NC_ADDR_MAX] (src/nc_addr.h:23-27), since len is uint8_t and can be up to 255.
- Lines: nc_server.c:366-367 (NULL check only), 179-184 (addr->a read for addr->len bytes), netchan.c:1687 and 1697 (len > 0 treated as set).
- Scenario: The input comes from the application's socket layer, not the wire. A transport that reports len 0 for every datagram would make every source share one cookie with no binding. A len above 20 is a read overrun, which ASan reports.
- Falsifier: nc_server_feed with from.len = 0 and with from.len = 200 must return NETCHAN_ERR and emit no challenge. If either is accepted, the claim holds. Passing proves the claim wrong.
- Fix shape: reject len == 0 and len > NC_ADDR_MAX at nc_server_feed entry with NETCHAN_ERR, in the same style as the length checks in netchan_redirect.

### H-021: an INIT with an established peer's id is routed to that peer before any cookie check

- Sev: NOTE
- Claim: a cookie-less cold INIT whose header id equals an admitted peer's server local_id, or whose INIT id equals the peer's client id, is delivered to that peer from the attacker's address. This refreshes the peer's last_recv_ms, which suppresses its idle timeout, and the peer re-sends its accept to its real peer_addr.
- Lines: nc_server.c:370-377 (id lookup, no `from` check, no INIT special case), 387-391 (slot_for_client, no `from` check); netchan.c:1680 (conn_id check skipped for INIT), netchan.c:1701 (last_recv_ms set for any accepted datagram), netchan.c:816-826 (CONNECTED re-accept branch sends to peer_addr, not `from`).
- Scenario: Preconditions: the attacker knows the victim's INIT id or server local_id. Both are sent in clear: the INIT id in the victim's INIT, and local_id in every server header. An on-path observer has them. An off-path attacker does not. Result: the victim's idle timer is refreshed and it sends an extra accept. Reasoned from the lines. Harness-ready but not run.
- Falsifier: admit peer P with INIT id X from address A, then send a cold INIT with id X from address Z with no cookie. If the gate runs first, Z receives a challenge and P's last_recv_ms is unchanged. A challenge to Z shows the gate ran first and the claim is false. No challenge and a refreshed timer prove the claim.
- Fix shape: for INIT-flagged datagrams, route to an established peer only when `from` matches peer_addr, or run the cookie gate before routing. Do not update last_recv_ms from an INIT.

### H-022: per-datagram CPU and per-reap work scale with max_peers

- Sev: NOTE
- Claim: each datagram that misses the id table does a linear scan of all slots (slot_for_client), and each reap rebuilds the whole hash table. Cold-path cost therefore grows with the configured max_peers, which may be up to 1 << 20.
- Lines: nc_server.c:336-345 and 387-391 (scan), 166-175 and 355 (rebuild), 347-356 (reap).
- Scenario: Preconditions: max_peers configured high, and a flood of cold INITs. Result: about max_peers comparisons per datagram before the cookie gate, and a full rebuild on every reap. Reasoned from the lines, not measured. The fixed bound is configuration, not attacker input.
- Falsifier: time nc_server_feed on a cold INIT with max_peers = 64 and with max_peers = 1 << 20 and no admitted peers. If per-call time is flat within noise, the claim is false.
- Fix shape: keep a second table keyed by INIT id for the retransmit dedup, so the cold path is O(1). Use backward-shift deletion on reap instead of a full rebuild.

## OPPORTUNITIES

- OPP: slot_for_client and ht_rebuild are both linear in max_peers. The fixes in H-022 remove both.
- OPP: the discarded previous secret is overwritten by memcpy (nc_server.c:221), not wiped. Using crypto_wipe on a temporary would make the rotation consistent with destroy (322-323). Low value, since the secret is overwritten within the struct.

## What holds

- The cookie is a keyed BLAKE2b over the full packed nc_addr (family, address and port, per nc_addr.h), so a cookie for one address does not verify from another. cookie_probe.c: a cookie minted for A is rejected from B when the port differs and from C when the IP differs (both count 0).
- The comparison uses crypto_verify16 (monocypher.c:159, neq0 over an XOR accumulation), which does not branch on the data.
- The secret comes from fill_random at create, and create fails closed on failure (nc_server.c:301-303). Every fill_random path either fills all n bytes or returns FILL_ERR (nc_server.c:42-80). Windows checks the status, arc4random cannot fail, the getrandom loop exits only when off == n, and the /dev/urandom fallback requires got == n.
- Two generations are held as designed on the call-driven path. cookie_probe.c: a cookie is accepted after one rotation and rejected after two.
- Forged cold INITs allocate nothing. The cookie gate (nc_server.c:394-399) runs before the slot is taken (403-418), and the challenge is built on the stack from the INIT id without a connection (netchan.c:1605-1623). Only create and destroy call malloc and free.
- The hash table cannot be driven by the client to a hash flood. Insert keys are server-minted local_id values from nc_random_id (netchan.c:815). The client-chosen INIT id only probes (ht_find), which is bounded by ht_cap (nc_server.c:133). Load is at most 0.5, so ht_insert terminates.
- Freelist invariant holds. An index is on the freelist if and only if its slot is unused: initialized at 297-299, cleared with used = 0 before the push in reap_slot (351-353), and popped only under free_top > 0 (403-405). Double reap is prevented because poll checks used before reaping (487-488).
- Reap happens only after a peer's events are drained and its state is CLOSED (nc_server.c:496-497). The conn-pointer lifetime is documented (nc_server.h:61-62). The conn is reset with netchan_reset before reuse (350, 406).
- A NULL `to` is safe on the send path (nc_server.c:438-439 guard; netchan.c:1893-1894 guard).
- nc_server_destroy wipes both secrets (322-323).
- Established-peer routing is consistent with the core: a non-INIT datagram whose conn id does not match local_id is rejected by netchan_feed (netchan.c:1680).

## Reproduction status

- Reproduced with the scratch harness (ASan and UBSan clean on each run): H-013 (leak.c, with control.c), H-014 (idle_replay.c), H-016 and H-019 (cookie_probe.c), H-017 size measurement (leak.c output).
- Harness-ready but not run: H-018 (fill ring with 63 forged INITs, then drain), H-020 (len 0 and len 200 feed), H-021 (established-peer id routing).
- Reasoned only, needs a seam or measurement: H-015 (needs a stubbed fill_random), H-022 (needs timing with max_peers 64 and 1 << 20).
- No BLOCK. The header claim "a spoofed-source flood allocates nothing" holds: a forged-source INIT with no valid cookie takes no slot. H-013 and H-016 need a real source address, which is outside the spoofed-source claim.

## ROUND 2 (fixes), commit 3f159a6

All ten findings are fixed. The reviewer's scratch programs are superseded by
one in-repo harness, HARDEN/harness/h_server.c, a unity build over
server/nc_server.c with one check per finding (build line in
HARDEN/harness/README.md). Each check was confirmed to discriminate by
reintroducing its bug into a copy of the fixed file and seeing the check fail.
The ledger ids H-013..H-022 here map to ledger rows H-029..H-038.

### What changed in the code

- H-036: nc_server_feed rejects from->len 0 or above NC_ADDR_MAX before any
  cookie work, so the oversized over-read of a[] is gone.
- H-035: the cookie MAC now covers the 32-bit INIT id as well as the packed
  address (cookie_with), so a cookie is bound to one id. Wire-neutral: the
  cookie stays opaque to the client.
- H-030, H-031: cookie_rotate steps once per elapsed interval (capped at two),
  so an idle server retires an old cookie by time, and it draws the new secret
  first and commits only on success, leaving both secrets and the timer
  untouched on an RNG failure. The discarded previous secret is now wiped.
- H-029: after netchan_accept, nc_server_feed keeps the slot only when the conn
  reached CONNECTED; otherwise it resets the conn and returns the slot, so a
  bad-version or malformed INIT cannot pin a slot.
- H-032: a new cfg field, max_peers_per_addr (default max(1, max_peers/8)),
  caps live peers from one source address.
- H-034: nc_server_send_next interleaves challenges with peer output, trying one
  then the other and alternating which goes first, so neither starves.
- H-037: an INIT is routed to an admitted peer only when it comes from that
  peer's recorded address; otherwise it is dropped (no feed, no timer refresh).
- H-038: a second hash table keyed by the client INIT id replaces the linear
  slot_for_client scan, and ht_remove does backward-shift deletion in place of
  ht_rebuild, so the cold path is O(1). reap_slot removes from both tables.
- H-033 (core): ctrl_connect_init pads a cold INIT to NETCHAN_INIT_MIN_BYTES
  (48), and nc_server_feed drops an INIT below that floor, so the reply is never
  larger than the request.

### Amended falsifiers

Two falsifiers were rewritten because the owner-chosen fix changed the
observable behavior; the original text is kept here for the record.

- H-015 (ledger H-031). Original: "a pre-failure cookie is rejected during the
  failing window." That describes a fail-closed design. The chosen fix instead
  commits nothing and does not advance the timer, so a pre-failure cookie still
  verifies while the RNG is down, but the next successful call rotates at once
  rather than a full interval later. The new falsifier forces one RNG failure,
  then recovers and rotates on the elapsed-time schedule, and checks that the
  pre-failure cookie is retired. The old falsifier would never pass under this
  design and did not discriminate the timer-advance bug.
- H-021 (ledger H-037). Original: the spoofed INIT "produces a challenge to that
  third address and does not refresh the victim's timer." The chosen fix drops a
  known-id INIT from a non-matching address outright (no challenge), which is
  the more conservative choice: an unauthenticated id is never allowed to open a
  second mapping. The new falsifier checks the essential property, that the
  spoofed INIT does not make the victim re-send its accept.

### Still not covered

- The O(1) claim in H-038 is argued by inspection (slot_for_client and
  ht_rebuild are gone); the harness exercises the backward-shift deletion the
  rework introduced, not wall-clock timing at max_peers 2^20.
- The two OPPORTUNITIES are closed in passing: slot_for_client and ht_rebuild
  are removed (H-038), and the discarded previous secret is now wiped on
  rotation.
