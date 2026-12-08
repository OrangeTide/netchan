# HARDEN: crypto and transport codecs

## HEADER

- Surface: cryptographic transport and framing codecs (nc_crypto, nc_ws, nc_udp)
- Commit: 200c143
- Files:
  - crypto/nc_crypto.c (408 lines), crypto/nc_crypto.h
  - transport/nc_ws.c (363 lines), transport/nc_ws.h
  - transport/nc_udp.c (64 lines), transport/nc_udp.h
  - third_party/monocypher.h and monocypher.c, read for API and wipe behaviour only
- Nothing in the repo was edited.
- Reproduction harness: scratch program under the session scratchpad, compiled against the real crypto/nc_crypto.c, transport/nc_ws.c and third_party/monocypher.c. It is not in the repo.

## OBSERVED

### Key agreement and derivation (nc_crypto.c)

- eph_sk from fill_random or cfg->eph_sk_seed: nc_crypto.c:226-231.
- fill_random backends and fallback: nc_crypto.c:50-88. getrandom loop, then /dev/urandom, returns NC_CRYPTO_ERR on failure.
- DH ee: nc_crypto.c:167. Zero check on dh_ee only: nc_crypto.c:171-174.
- DH is and si: nc_crypto.c:176-186. No zero or low-order check on these results.
- Peer static key taken from HELLO: nc_crypto.c:341-345. Zero means "no key" (nc_crypto.c:343, is_zero32).
- Verification hooks run before derivation: nc_crypto.c:347-359 (require_peer_static, then verify_peer, then derive_session).
- Ephemeral ordering and role ordering of statics: nc_crypto.c:188-193.
- Transcript hash (BLAKE2b, 32 bytes, label byte last): nc_crypto.c:126-144. Labels: nc_crypto.c:43-45.
- Session id uses LABEL_SID: nc_crypto.c:195-196. Directional keys: nc_crypto.c:197-208.
- have_key is set at nc_crypto.c:209, at derivation time, before any DATA has been authenticated.
- Temporaries wiped: nc_crypto.c:212-216. Long-lived fields (eph_sk, static_sk, tx_key, rx_key, psk) are never wiped. There is no destroy function in nc_crypto.h.
- Config defaults: nc_crypto.c:221-234. NULL cfg gives a fresh OS ephemeral, no PSK, no static key, no verify hook, no require flag.
- HELLO handling: only the first HELLO is consumed, nc_crypto.c:376-377. Later HELLOs return 0 and are ignored. Failure is latched in c->failed (nc_crypto.c:348, 354, 358), and open refuses everything once failed (nc_crypto.c:365).
- No plaintext path: nc_crypto_open returns NC_CRYPTO_ERR for DATA without keys (nc_crypto.c:386-387) and for any type byte other than HELLO or DATA (nc_crypto.c:407).

### Nonce, seal, open (nc_crypto.c)

- Seal: refuses when not ready (nc_crypto.c:292), when out is too small (nc_crypto.c:294), and at counter UINT64_MAX (nc_crypto.c:296-297).
- Counter is incremented before use, so it starts at 1: nc_crypto.c:299.
- Nonce is 24 bytes, counter in bytes 0-7 big-endian, rest zero: nc_crypto.c:300-301. Packet carries the counter at out+1: nc_crypto.c:304.
- AEAD call: crypto_aead_lock with NULL associated data, nc_crypto.c:306-307. Packet type byte is not part of the associated data.
- Open: length check nc_crypto.c:386, ct_len computed nc_crypto.c:388, cap check nc_crypto.c:389-390. Counter read from packet nc_crypto.c:392. Nonce rebuilt from packet counter nc_crypto.c:393-394.
- Tag verified by crypto_aead_unlock at nc_crypto.c:396-398. Replay check runs after the tag check, nc_crypto.c:400.
- Replay window: nc_crypto.c:311-335. 64-bit mask, counter 0 rejected (nc_crypto.c:317).
- Wiping on replay: nc_crypto.c:401.
- Monocypher aead_read: plaintext is written only when the MAC matches (monocypher.c:2921-2925), and the auth key and MAC are wiped (monocypher.c:2926-2927).

### Caller-controlled values trusted before auth

- Before the tag check the open path trusts only: len, pkt[0], and the packet counter (read at nc_crypto.c:392 and used for nonce construction). ct_len is derived from len and compared to cap (nc_crypto.c:388-390) before authentication. No attacker-controlled length is used as a buffer bound before the tag check.

### nc_ws (RFC 6455 codec)

- SHA-1 and base64 are fixed-size per call: accept_key writes into char akey[32] (nc_ws.c:139-149, output 28 chars plus NUL).
- Key length from the client is unbounded: nc_ws.c:140-146 hashes key_len bytes with no cap.
- Header-end scan over the whole request, no size cap: nc_ws.c:199-203. find_header is bounded by req_len: nc_ws.c:154-187.
- Accept response written with snprintf and checked: nc_ws.c:221-228.
- Client verify: nc_ws.c:252-271. Status must start with "HTTP/1.1 101" (nc_ws.c:265).
- Frame length parse: nc_ws.c:285-300. 7-bit, 16-bit (nc_ws.c:290-293), 64-bit (nc_ws.c:294-300). The 64-bit value is accumulated into uint64_t plen with no top-bit check.
- Mask bytes: nc_ws.c:301-302 add 4 to hdr when masked.
- Bounds check: nc_ws.c:303 is `if (len < hdr + plen) return 0;`. The sum hdr + plen is computed in uint64_t and can wrap.
- Unmask loop: nc_ws.c:307-311, runs plen iterations.
- Result: payload_len = (size_t)plen (nc_ws.c:315), return (long)(hdr + plen) (nc_ws.c:316).
- Opcode and FIN read at nc_ws.c:312-313. No check on RSV bits, opcode validity, mask bit on incoming frames, control-frame length, or fragmentation. No maximum frame size anywhere in the file.
- Build: 64-bit length form for payload_len > 0xffff (nc_ws.c:328-329, 339-343). Shift `payload_len >> (56 - i * 8)` at nc_ws.c:342. Capacity check at nc_ws.c:334 is `cap < hdr + payload_len`.

### nc_udp

- from_sockaddr: memset of the whole nc_addr first (nc_udp.c:13). Family and salen checked before each struct read (nc_udp.c:17-18, 27-28). Port copied as stored in sockaddr, which is network order (nc_udp.c:23, 33).
- IPv4 writes len 7, IPv6 writes len 19 (nc_udp.c:20, 30). a[] is NC_ADDR_MAX = 20 bytes (src/nc_addr.h:23), so both fit.
- IPv4-mapped IPv6 addresses are packed as family 6. sin6_flowinfo and sin6_scope_id are dropped (nc_udp.c:29-33).
- to_sockaddr: memset of the output (nc_udp.c:43). Accepts only exact len 7 with tag 4, or exact len 19 with tag 6 (nc_udp.c:47, 55). Returns sizeof(struct) or 0.

## JUDGED

### H-001: ws frame parser accepts a wrapped 64-bit payload length

- Sev: BLOCK
- Claim: nc_ws_frame_parse accepts frames whose 64-bit length is so large that hdr + plen wraps past 2^64. It returns success with a payload_len near SIZE_MAX. The header says the function returns -1 on protocol error, and this input is a protocol error, so the stated contract is broken. The masked form also runs an unmask loop of about 2^64 iterations over memory outside the buffer.
- Lines: transport/nc_ws.c:298-303, 307-316. Contract text: transport/nc_ws.h:80-86.
- Scenario: a remote peer sends a 10-byte header `82 7f ff ff ff ff ff ff ff ff` (unmasked, length 2^64-1), with len = 10. Preconditions: the caller hands the bytes to nc_ws_frame_parse. Result: reproduced. The call returns 9 and sets payload_len = 18446744073709551615. A caller that trusts payload_len reads or copies past the buffer. For the masked form (mask bit set, hdr = 14), hdr + plen wraps to 13, the check passes for len >= 13, and the unmask loop writes buf[14 + i] for i up to 2^64-1. Masked form reasoned from the lines, not run.
- Falsifier: a frame with a 64-bit length above the caller's cap, or one whose hdr + plen overflows, is rejected with 0 or -1 and payload_len is never set. The harness run above shows the current code does not do this, so a PASS on that check would falsify the claim.
- Fix shape: compare in the other direction before adding. Reject if plen > len - hdr (with len >= hdr checked first), and reject plen > (uint64_t)SIZE_MAX or any value that does not fit size_t. Return -1 for the top-bit-set or overflowing case, which matches the header contract. Add a payload cap parameter so that the caller bounds the allocation as well.

### H-002: low-order static key in a HELLO is accepted, so the static-key authentication claim fails for it

- Sev: HOLD
- Claim: derive_session refuses a low-order ephemeral (dh_ee zero) but does not refuse a low-order peer static key. With a static key such as u = 1, dh_is or dh_si is the all-zero value, which the attacker can compute. The attacker can then derive the same session keys as the initiator. The header says only the holder of the identity secret can derive the keys, and that is false for this input. The failure is conditional on the application's verify hook accepting the bogus key (for example accept-any, a TOFU that records the first key seen, or require_peer_static with a permissive hook). A pinned-key verify hook rejects it.
- Lines: crypto/nc_crypto.c:169-174 (zero check on dh_ee only), 176-186 (is and si computed unchecked), 343-345 (peer static stored). Contract: crypto/nc_crypto.h:33-40 and 51-58, and nc_crypto.c:152-155.
- Scenario: preconditions: initiator with require_peer_static = 0 or 1 and a permissive verify hook. Attacker sits between the two peers and answers the initiator's HELLO with its own ephemeral and the static pk u = 1. Result: reproduced: the initiator's nc_crypto_open on that HELLO returns 0, and nc_crypto_ready becomes 1, with no check on the static key. Reasoned from the lines: because dh_is = X25519(eph_I, u=1) is zero, and dh_ee = X25519(attacker_eph_sk, eph_I) is known to the attacker, the attacker can compute every derivation input, so it derives the initiator's tx and rx keys. Key derivation step not run.
- Falsifier: a HELLO whose static pk is a low-order point (u = 1, or the other small-order u values) is rejected before derive_session, with nc_crypto_failed() returning true. Also: with a permissive hook, a session derived from such a HELLO must not be ready. The current code fails both checks, so a PASS on either would falsify the claim. A pinned-key hook that rejects the unknown key is a discriminating control: it should show the claim holds when pinning is used.
- Fix shape: after reading the peer static key, reject any non-zero value whose X25519 result against the local ephemeral or static secret is all zero. The simplest form is a check on dh_is and dh_si with is_zero32 that sets c->failed, mirroring the dh_ee check at nc_crypto.c:171.

### H-003: a spoofed HELLO that arrives first poisons the responder session

- Sev: HOLD
- Claim: the responder binds its session to the first HELLO it accepts, and it does not authenticate the HELLO before that. Any off-path sender who can spoof the initiator's source address can send a HELLO first. Without a verify hook, the responder derives keys for the attacker, and the real initiator's DATA never opens. With a verify hook that rejects the attacker's key, the failure is latched in c->failed and the session is dead for good. This is an availability attack, not a key compromise.
- Lines: crypto/nc_crypto.c:376-377 (first HELLO wins), 351-356 (verify failure latches failed), 365 (open refuses once failed), 392-398 (no key confirmation, so the responder never learns the first HELLO was bogus). Contract: nc_crypto.h:60-64 (single session, fresh nc_crypto for a new session).
- Scenario: preconditions: UDP, responder with no static key or with a verify hook, attacker can spoof the initiator address. Result: reasoned from the lines. The spoofed HELLO is accepted as the session. The later genuine HELLO is ignored (nc_crypto.c:376). The genuine DATA fails the tag check, and the responder stays not ready until the application makes a new nc_crypto.
- Falsifier: a responder fed a bogus HELLO followed by the genuine HELLO and then genuine DATA should still open the genuine DATA. A PASS would falsify the claim. Also: a verify hook that rejects the bogus key should not latch failed permanently if a later genuine HELLO arrives. The current code does latch, so a PASS there would falsify.
- Fix shape: the library cannot authenticate an anonymous HELLO before derivation, so the realistic fix is at the caller. Keep a responder from latching on a single unverified HELLO, for example by only latching failed on a verified rejection and letting a later HELLO retry, or by requiring a cookie round trip (the admission cookie in nc_server is the pattern already in the tree). State the limit in nc_crypto.h.

### H-004: initiator reports ready before the responder has proved anything

- Sev: WARN
- Claim: derive_session sets have_key during the initiator's handshake. nc_crypto_ready becomes true when the initiator has sent its HELLO and has received a HELLO, but no DATA has been authenticated by the peer. The first data the initiator seals is sent under keys that only the claimed peer can read, which is fine for confidentiality. The application may still treat ready as "the peer is live and authenticated", which is not established. There is no key confirmation message.
- Lines: crypto/nc_crypto.c:209 (have_key set at derivation), 269-271 (ready returns have_key). Contract: nc_crypto.h:146-147 says "True once the session keys are derived and DATA can flow", which matches the code. README.md:227-238 describes authentication as "the first packet that opens is proof of possession", which applies to the responder's proof, not to the initiator's ready state.
- Scenario: reasoned from the lines. An initiator with a pinned key still reports ready after receiving a HELLO. Data it seals is sent before any packet has opened. An attacker holding no secret can still receive that data only if it has the derived keys, which needs H-002 or the initiator's own derivation, so this is mainly an authentication-timing gap.
- Falsifier: an initiator that has received a HELLO and has never received a valid DATA packet should report not ready if the contract says ready means peer proven. The current code reports ready, so a PASS on that test falsifies the claim.
- Fix shape: either document that ready means keys derived, or add a key confirmation: the responder's first DATA (or an explicit empty DATA) must open before the initiator sets a ready flag.

### H-005: frame_build shifts a size_t by 56 bits on 32-bit targets

- Sev: WARN
- Claim: on a 32-bit size_t, the 8-byte length loop shifts payload_len by up to 56 bits, which is undefined behaviour, and the high bytes of the length field are not defined. The payload_len > 0xffff branch is taken for any payload above 65535 bytes, so this is reachable on 32-bit builds for ordinary sizes. Also the capacity check hdr + payload_len can wrap for a huge payload_len.
- Lines: transport/nc_ws.c:339-343 (shift at 342), 328-334 (cap check with wrap risk at 334).
- Scenario: reasoned from the lines. On a 32-bit target, a 70000-byte payload builds the 8-byte length with an undefined shift in the top four bytes. On 64-bit targets the shift is in range and the field is correct. The harness used a 64-bit build and does not reproduce the 32-bit case.
- Falsifier: a 32-bit (or simulated 32-bit) build of nc_ws_frame_build with a 70000-byte payload must produce length bytes 00 00 00 00 00 01 11 70. A different result, or a sanitizer report on the shift, falsifies the claim. The 64-bit build producing the correct bytes is not a falsifier for this claim.
- Fix shape: widen the shift operand to uint64_t before shifting, and reject payload_len > SIZE_MAX - hdr before adding.

### H-006: ws frame parser does not enforce RFC 6455 frame rules

- Sev: WARN
- Claim: nc_ws_frame_parse does not check the mask bit on incoming client frames, does not check RSV bits, does not validate opcodes, does not limit control-frame payloads to 125 bytes, and does not reassemble fragments. Continuation frames are returned as ordinary frames. A server that depends on the header comment ("servers ... read masked client frames") gets no protection from the parser itself.
- Lines: transport/nc_ws.c:287 (mask bit read, not enforced), 312-313 (opcode and FIN read, no validation), 301-316 (no control-frame length check). Contract: transport/nc_ws.h:17-29 describes the server side reading masked client frames.
- Scenario: reasoned from the lines. A peer sends an unmasked frame, an RSV-set frame, or a ping with a 200-byte payload, and nc_ws_frame_parse returns it as a normal frame. Whether this matters depends on the gateway code, which is out of this surface.
- Falsifier: a server-side caller must reject an unmasked client frame, an RSV bit, or a control frame with payload above 125 bytes. The current parser returns these as valid frames, so a PASS on the parser for these inputs falsifies the claim only if the claim is restated as "the parser enforces" rather than "the caller must enforce".
- Fix shape: add a flags argument (expect_mask, max_payload) or a validating wrapper that returns -1 for the RFC violations listed above.

### H-007: no frame size cap, so an incomplete huge frame is buffered indefinitely

- Sev: WARN
- Claim: nc_ws_frame_parse returns 0 for any frame whose declared length exceeds the bytes present, with no maximum. A peer can declare a 2^62-byte frame and send bytes slowly. The caller must keep buffering until the cap it chose is reached. The parser provides no cap of its own.
- Lines: transport/nc_ws.c:303-304 (return 0 with no limit check).
- Scenario: reasoned from the lines. A peer declares plen = 2^40 with len = 12 and sends nothing more. The parser returns 0 each time. Memory use depends entirely on the caller's buffer policy.
- Falsifier: a parser given a declared length above a cap must return an error without waiting for more bytes. The current code returns 0, so a PASS on that test falsifies the claim.
- Fix shape: add a max_frame parameter, return -1 when plen exceeds it, and document the caller's buffer size.

### H-008: long-lived secrets are not wiped

- Sev: NOTE
- Claim: crypto_wipe is applied to the transient DH outputs and derived keys in derive_session, but not to eph_sk, static_sk, psk, tx_key or rx_key stored in struct nc_crypto. No destroy function exists, so a caller cannot wipe them through the API.
- Lines: crypto/nc_crypto.c:212-216 (temporaries only). Struct: crypto/nc_crypto.h:95-105. No destructor in crypto/nc_crypto.h.
- Scenario: reasoned from the lines. A process that frees or reuses the struct leaves session and identity secrets in memory.
- Falsifier: after a destroy call (if one existed) the secret fields read as zero. No such call exists, so the claim is stated as a gap, and a PASS would require adding one.
- Fix shape: add nc_crypto_destroy that wipes all secret fields. Also consider wiping eph_sk right after derive_session, which is never used again.

### H-009: unauthenticated default configuration

- Sev: NOTE
- Claim: a NULL cfg, or a cfg with no static key and no verify hook, produces an unauthenticated NN session with no warning. This is documented, so it is not a stated-contract break. It is noted because it is the default.
- Lines: crypto/nc_crypto.c:221-234. Contract: crypto/nc_crypto.h:33-49 and 128-131.
- Scenario: nc_crypto_init(&c, role, NULL) yields a session that an on-path attacker can impersonate. Reproduced in the sense that the code path is taken, and documented as such.
- Falsifier: a NULL-cfg session that refuses a peer with no static key would falsify the claim. The current code accepts it.
- Fix shape: none required by contract. Consider a require flag that defaults on in examples.

### H-010: UDP address packing drops IPv6 scope and flow fields and does not canonicalize IPv4-mapped addresses

- Sev: NOTE
- Claim: nc_udp_from_sockaddr packs IPv4-mapped IPv6 (::ffff:a.b.c.d) as family 6, so the same peer can appear as two distinct nc_addr values depending on the socket family. It also drops sin6_scope_id, so link-local addresses cannot round-trip. Any code that keys identity or admission on nc_addr bytes sees two keys for one host.
- Lines: transport/nc_udp.c:27-33 (family 6 packing, scope and flowinfo dropped), 55-61 (round trip without scope).
- Scenario: reasoned from the lines. A dual-stack server sees 192.0.2.1 as family 4 on one socket and ::ffff:192.0.2.1 as family 6 on another.
- Falsifier: packing an IPv4-mapped sockaddr_in6 must produce the same bytes as the IPv4 sockaddr_in. The current code does not, so a PASS would falsify the claim.
- Fix shape: canonicalize mapped addresses to family 4 on pack, and decide whether scope_id belongs in the wire format.

### H-011: no handling for an all-zero eph_sk when the random source fails and the return is ignored

- Sev: NOTE
- Claim: if fill_random fails, nc_crypto_init returns NC_CRYPTO_ERR before computing eph_pk, so eph_pk stays zero. A caller that ignores the return and sends nc_crypto_handshake_packet sends an all-zero ephemeral. The peer rejects it through the zero check on dh_ee (nc_crypto.c:171), so this fails closed.
- Lines: crypto/nc_crypto.c:226-231, 171-174.
- Scenario: reasoned from the lines, and the zero-check path was exercised only by reading.
- Falsifier: a peer that receives an all-zero ephemeral must not become ready. The current code gives that result. A PASS on a peer that becomes ready would falsify the "fails closed" reading.
- Fix shape: none required. The fail-closed reading is what holds here. A caller-side check of the init return value is still good practice.

### H-012: eph_sk_seed reuse is not detectable

- Sev: OPP
- Claim: when cfg->eph_sk_seed is set, the same seed produces the same ephemeral. Reusing it for a second session with a peer that presents the same ephemeral reuses directional keys and counters. The header says this must not be done, but the library cannot check it.
- Lines: crypto/nc_crypto.c:226-227. Contract: crypto/nc_crypto.h:60-64.
- Scenario: reasoned from the lines. Two sessions built from one seed produce the same tx keys when the peers match.
- Falsifier: two nc_crypto_init calls with the same seed and peers must produce different session ids. They produce the same ones, so a PASS would falsify the claim.
- Fix shape: none required. Consider a seed-reuse warning in the test helpers only.

## What holds

- AEAD and nonce: the tag is checked before any plaintext is returned, and the replay window is updated only after authentication (nc_crypto.c:396-403). monocypher writes plaintext only on MAC match (monocypher.c:2921-2925). Nonces are per-direction 1-based counters with a refusal at UINT64_MAX (nc_crypto.c:296-301), so nonce reuse needs a reused key, which requires the caller to reuse a seed.
- Directional keys and roles: the initiator and responder use distinct i2r and r2i keys (nc_crypto.c:202-208), so reflecting a packet back fails the tag check.
- Transcript binding: both ephemerals (sorted), both statics in role order, the PSK and the label are hashed into every output (nc_crypto.c:126-144, 195-200).
- No plaintext fallback: nc_crypto_open has no branch that returns plaintext without keys (nc_crypto.c:365-407). A downgrade to an unauthenticated path needs a configuration choice on the receiver, not a packet from the attacker.
- Low-order ephemeral: dh_ee is checked against zero (nc_crypto.c:171-174).
- Fill_random is fail-closed: getrandom, then /dev/urandom, and NC_CRYPTO_ERR on failure (nc_crypto.c:50-88).
- ws accept key: the base64 output fits char akey[32] (nc_ws.c:148, 220), and the 101 response is written with a bounded snprintf (nc_ws.c:221-228).
- ws 16-bit length path: the 16-bit length and mask offsets are bounded by the len checks (nc_ws.c:290-293, 303).
- udp: sockaddr fields are read only after family and salen checks (nc_udp.c:17-18, 27-28), output is zeroed first (nc_udp.c:13, 43), so no uninitialized padding reaches nc_addr.

## Reproduction status

- Reproduced with the real code (scratch harness, compiled from crypto/nc_crypto.c, transport/nc_ws.c and third_party/monocypher.c, not in the repo):
  - H-001 unmasked form: returns 9 with payload_len = SIZE_MAX.
  - H-002 acceptance step: initiator accepts a u = 1 static key, open returns 0, ready = 1.
- Reasoned from the lines only:
  - H-001 masked form (wrap and out-of-bounds unmask loop).
  - H-002 key-derivation step for the attacker.
  - H-003 (poisoning), H-004 (ready timing), H-005 (32-bit shift, needs a 32-bit build), H-006, H-007, H-008, H-009, H-010, H-011, H-012.
- Harness-reproducible next: H-003 (two HELLOs against a responder), H-004 (ready after HELLO only), H-005 (32-bit build or -fsanitize=undefined on -m32), H-006 and H-007 (crafted frames), H-010 (sockaddr pack comparison), H-012 (same seed twice).

## Round 2 phase 4 (at c8530ec)

Four crypto decorator rows are resolved; one is accepted.

- H-018 (ledger H-018, FIXED c8530ec): derive_session now rejects a low-order
  peer static key. After the role-based DH block it checks the DH computed from
  the peer's static key (dh_is for the initiator, dh_si for the responder) and
  sets NC_CRYPTO_ERR if it is the all-zero value, mirroring the dh_ee check. A
  u=1 HELLO no longer derives a session. Harness h_crypto_handshake.c, verified
  discriminating against the pre-fix acceptance.
- H-020 (ledger H-020, FIXED c8530ec): ready is left as "keys derived" (the
  contract the header always stated), and a separate nc_crypto_peer_confirmed is
  added, set the first time a DATA from the peer opens under the session keys.
  The header now says plainly that ready is not proof the peer holds the keys
  and that an application needing that proof must gate on peer_confirmed.
- H-024 (ledger H-024, FIXED c8530ec): nc_crypto_destroy wipes the whole struct,
  and eph_sk is wiped right after derive_session since it is never used again.
- H-027 (ledger H-027, FIXED c8530ec): nc_crypto_handshake_packet refuses to
  emit an all-zero ephemeral public, so a failed init whose return the caller
  ignored fails closed on the sending side as well as the receiving side.
- H-028 (ledger H-028, ACCEPTED): a reused eph_sk_seed cannot be detected by a
  single-session struct that keeps no cross-session state. The caller contract
  that a seed must never be reused is documented in the header; a detector would
  belong in a test helper, not the library.

Still open in this surface: H-019 (responder poisoned by a first spoofed HELLO,
and a verify rejection latches the session dead), which is the owner's decision.

## Round 2 phase 4, H-019 (at efe862c)

- H-019 (FIXED, efe862c): resolved by the owner's choice of a non-latching retry
  in the library (over a document-only cookie contract). consume_hello no longer
  kills the session on a rejection: it records the verdict in c->failed (cleared
  on each fresh HELLO) but leaves have_key clear, so a later acceptable HELLO
  still establishes the session. nc_crypto_open no longer refuses everything once
  failed is set, so a rejected HELLO does not block the next one; the have_key
  gate still ignores a HELLO once keys are derived, preserving the no-mid-session-
  re-key property. nc_crypto_failed is now informational, not fatal, and the
  header says so. This covers both the responder (a spoofed first HELLO) and an
  initiator fed a spoofed responder HELLO. The residual first-bind in accept-any
  mode (no verify hook) is fundamental to an anonymous HELLO and is closed by the
  nc_server admission cookie, now documented in nc_crypto.h. Harness
  h_crypto_retry.c, verified discriminating against the pre-fix latch.

The crypto surface now has no open rows.

## Round 2 phase 4, transport at d5d0b9f

- H-021 (ledger H-021, FIXED d5d0b9f): nc_ws_frame_build widens payload_len to
  uint64_t before the 8-byte-length shift, so a 32-bit size_t no longer triggers
  an undefined shift or wrong high bytes, and it refuses a payload_len that would
  wrap hdr + payload_len. Harness h_ws_frame.c, built -m32, verified
  discriminating (UBSan flags the pre-fix shift and the length bytes are wrong).
- H-022 (ledger H-022, FIXED d5d0b9f): nc_ws_frame_parse gained an unsigned flags
  argument and enforces RFC 6455 framing from the first two bytes: reserved bits
  zero, a defined opcode, the mask bit matching the role (NC_WS_SERVER expects a
  masked client frame, a client expects unmasked), and control frames
  unfragmented and at most 125 bytes. Violations return -1 before any payload is
  buffered. Call sites updated: the ws_gateway passes NC_WS_SERVER, the client
  path passes 0. Harness h_ws_frame.c.
- H-023 (ledger H-023, FIXED d5d0b9f): the NC_WS_MAX_PAYLOAD cap (1 MiB), added in
  round 1, already bounds how much a caller buffers for one frame. The remaining
  concern, a legal-length frame whose body never arrives, cannot be solved by a
  stateless parser. The header now states the cap bounds memory but not time and
  that a caller reading an untrusted peer must apply its own receive deadline.
  This is the documented caller contract.
- H-026 (ledger H-026, FIXED d5d0b9f): nc_udp_from_sockaddr canonicalizes an
  IPv4-mapped IPv6 address (::ffff:a.b.c.d) to a family-4 nc_addr, so a dual-stack
  server does not see one host as two keys. The dropped sin6_scope_id (so a
  link-local address does not round-trip) is documented at the call; a caller
  must not key identity on a link-local peer. Harness h_udp_mapped.c, verified
  discriminating against the pre-fix family-6 packing.

The transport surface now has no open rows.
