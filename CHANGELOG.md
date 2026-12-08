# Changelog

Wire compatibility holds within a minor version and no further. There is no
version negotiation on the wire, so a skew between two peers shows up as a
handshake that never completes, not as a subtle failure later.

Releases are SemVer and are tagged `vMAJOR.MINOR.PATCH`. The tag is the
release: GitHub serves a source snapshot for it, which is what
`tools/vendor.sh` fetches.

## 0.13.1 - 2026-12-08

A patch release that fixes the strict-c11 build and rounds out FreeBSD
support. No API change and no wire change.

### Fixed

- The cc-only `Makefile.simple` build failed under `-std=c11` with only
  `_POSIX_C_SOURCE` defined, because glibc hides `syscall(2)` behind
  `_DEFAULT_SOURCE`. `src/netchan.c` now requests `_DEFAULT_SOURCE` itself
  before any header, so the core builds under strict c11 regardless of the
  build's flags. The main `GNUmakefile` was unaffected.

### Added

- `nc_random_id` now draws from `arc4random` on macOS and the BSDs, matching
  the RNG wrappers in `nc_crypto`, `keystore`, and `nc_server`, instead of
  depending on `/dev/urandom` being mounted.
- `tools/freebsd-vm.sh`, which builds and runs the test suite on FreeBSD in a
  local qemu VM, so FreeBSD coverage does not depend on CI. Validated on
  FreeBSD 14.5: the cc-only build and the full `gmake run-tests` both pass.

## 0.13.0 - 2026-12-08

A preview release on the way to 1.0.0. Three strands landed since 0.12.0: the
first work toward a sharded multiplayer server (see `docs/content/sharding/`),
Lua and Free Pascal bindings over the whole C surface, and a HARDEN security
audit of the paths that read untrusted input.

### Added

- Server-side redirect, the handoff a sharded server makes when a client
  crosses a boundary. `netchan_redirect` sends a `CONNECT_REDIRECT` to a
  connected client, moves the connection to a new `REDIRECTING` state, and
  retransmits on the connect cadence so a single dropped datagram does not
  strand the handoff. When the window ends the origin reaches `CLOSED` and
  raises `NETCHAN_EV_DISCONNECTED`, so the handoff is reaped like any other
  close rather than leaking the slot. The client acts on a redirect once, so a
  retransmitted frame is idempotent. The receive side of the frame already
  existed; this fills in the sender. No wire change for this part.
- A return-routability admission cookie, so a server can prove a client
  receives at its claimed address before allocating anything for it.
  `CONNECT_INIT` now carries an optional cookie, a new `CONNECT_COOKIE` frame
  carries the challenge, and `netchan_build_cookie_challenge` builds that
  challenge datagram without a connection. A connecting client answers a
  challenge by resending its INIT with the cookie. The core only shuttles the
  cookie bytes; minting and checking them is the `nc_server` admission layer.
- `nc_server`, a multi-peer front end in its own `server/` directory. A sibling
  of the core like `discovery` and `nat`: it opens no socket and runs no timer,
  so the application still owns the loop and feeds it datagrams. It routes a
  datagram to the right peer, mints and checks the admission cookie so a cold
  INIT is answered with a challenge and a spoofed-source flood allocates
  nothing, pools its connections so there is no heap traffic once running, reaps
  closed peers, and wraps `netchan_redirect` for handoff. The cookie is keyed
  BLAKE2b over the peer address under a secret held one generation deep across a
  rotation. The chat example is reworked onto it, replacing its hand-rolled
  demux and accept loop. A new fuzz target, `fuzz_server_admit`, drives the
  admission surface. No wire change for this layer.
- Per-connection sizing. `netchan_open_sized` opens a connection with a
  `netchan_sizing` (buffer count, buffer size, channels), and
  `netchan_footprint` reports the bytes one such connection occupies, for
  budgeting an arena. A zero field takes the built-in default, so
  `netchan_open` is `netchan_open_sized` with the defaults and existing callers
  are unchanged. `nc_server_cfg` carries a sizing so a shard's pooled
  connections shrink with the profile: a small profile is about 17 KB against
  the 216 KB default. Per-channel queue depths stay compile-time for now; the
  knobs here are the buffer pool and the channel count, which hold essentially
  all of the footprint. No wire change.
- A build option, `NETCHAN_NO_REASSEMBLY`, that compiles out fragment
  reassembly for a smaller footprint and a smaller attack surface on a shard
  whose messages fit one datagram. With it set, a received fragment is dropped
  and counted rather than reassembled; the new `netchan_frags_dropped` accessor
  reports the count, and is present (reading zero) in the default build too. The
  sender still fragments, so the option is only about what a build is willing to
  receive. It removes the per-channel fragment slots, about 18 KB off the
  default connection. No wire change.
- The Lua and Free Pascal bindings now cover the full C surface. Both sit on
  one shared shim, `bindings/netchan_bind.c`, which gained the NAT helpers
  (`nc_nat`), hole punching (`nc_reach`), the WebSocket codec (`nc_ws`), the
  multi-peer server (`nc_server`), the sizing API, and the accessors that
  lagged the core: the fragment-drop count, crypto peer confirmation, and the
  server side of the interactive auth resume. A build-time check keeps every
  shim function reachable from both bindings.
- A Free Pascal backend for the microser IDL. `microser-gen.sh -l pascal`
  writes a Pascal unit beside the C pair, from the same parser and against the
  `microser.pas` runtime, so one schema serves both languages.
- A manual for the bindings. The API-reference generator now also renders the
  binding shim header, and a sync check fails the docs build if a binding stops
  covering it. See the Language bindings page.

### Changed

- Wire version bumped from `0x02` to `0x03`. `CONNECT_INIT` gained a cookie
  length byte and an optional cookie, so a `0x02` peer and a `0x03` peer will
  not complete a handshake. This is the SemVer contract for the release that
  carries it.
- A connection is now a single allocation whose per-connection pools (the
  message-buffer store, the buffer-index stack, the channel pool) live in a
  trailing block sized at open time instead of as fixed arrays inside
  `struct netchan_conn`. The connection keeps its one-allocation,
  no-heap-during-play property. ABI only; no wire change and no source change
  for a caller that uses `netchan_open`.
- The microser IDL generator is verified portable across gawk, mawk, and
  busybox awk, with a CI guard that diffs their output, and the parser now
  tolerates `key=value` written without spaces around the `=`.
- Release and vendoring integrity. The release workflow builds a source
  tarball and its `.sha256` and attaches both, and `tools/vendor.sh` verifies
  the hash before it unpacks. CI actions are pinned to commit SHAs with
  Dependabot tracking them, and the vendored third-party sources carry recorded
  digests checked on every build. See `VENDORING.md`.

### Security

- A HARDEN audit went over the surface that reads untrusted input, recorded in
  `HARDEN.md` with a runnable falsifier for each finding. It closed findings in
  the parsers (keystore, auth, discovery, and the IDL, now with fuzz targets),
  the crypto handshake decorator (a spoofed `HELLO` could wedge the responder),
  the address-migration and path-validation gate (keyed to a connection secret
  and held against displacement), connection-id generation (drawn from
  `getrandom` with a hardened fallback), the WebSocket codec (frame-rule
  enforcement and address canonicalization), and the server admission path.

## 0.12.0 - 2026-11-16

### Changed

- A connection no longer trusts a new peer address on sight. When a datagram
  arrives from an address other than the current peer, and it carries live
  traffic for a known channel, the core challenges that address with an
  unguessable nonce and moves the connection to it only once the nonce is
  echoed back. A genuine peer that has moved completes the round trip; a
  spoofed source never sees the challenge, so an attacker who learns a
  connection id can no longer redirect the flow to a victim. This replaces the
  earlier adopt-on-sight migration, which was a hijack and amplification
  primitive. It costs a migrating peer one extra round trip, and the first
  reliable message sent across the move is recovered by its ordinary
  retransmit onto the proven path.

  This adds two frames to the wire, `PATH_CHALLENGE` and `PATH_RESPONSE`, and
  bumps the wire version. A peer on 0.11 and a peer on 0.12 will not complete a
  handshake, which is the SemVer contract for a minor release.

### Added

- A `nat` layer under `nat/`, built into the default build, for reaching a
  server behind a home router. Like discovery it is a sibling of the core
  rather than a feature of it: it opens no socket and runs no timer.
  `nc_stun_build_request` / `nc_stun_parse_response` build a STUN binding
  request and read the public address back out of the reply, so a host learns
  the address a friend has to type; the caller owns the socket, the
  retransmission, and the timeout. `nc_roomcode_encode` / `nc_roomcode_decode`
  write that address as a twelve-character Crockford base-32 string with a
  12-bit check against typos, and read it back, folding the dashes, case, and
  O/I/L a person mistypes. Both speak `struct nc_addr`, the address type the
  rest of netchan trades in, so an address STUN learns or a room code decodes
  drops straight into `netchan_connect` or a `CONNECT_REDIRECT` frame; the one
  packing of an IPv4 address into an `nc_addr` now lives in `src/nc_addr.h`,
  shared by `nc_udp`, the redirect frame, and this layer. This is address
  learning, not NAT traversal: a STUN reply does not open a closed router's
  port. Opening one is the caller's, and hole punching over `CONNECT_REDIRECT`
  is the direction these helpers point at.

- A `reach` layer under `reach/`, built into the default build, that punches a
  path between two peers who both sit behind a NAT that will not forward a port.
  Once STUN has learned each peer's public address and a rendezvous has exchanged
  them, `nc_reach_session` derives the shared token, the address to punch toward,
  and which peer becomes the netchan client, the same on both sides.
  `nc_reach_build` / `nc_reach_parse` are the one small punch packet. Like the
  nat helpers it is a sibling of the core: it opens no socket and runs no timer,
  so the application owns the cadence of the punches, and it links against
  nothing but `nc_addr`. The punch opens a path; the netchan handshake and its
  path challenge are what validate the address afterwards. A symmetric NAT needs
  port prediction or a relay and is not punched through here.

## 0.11.0 - 2026-11-15

### Added

- Optional Lua and Free Pascal bindings under `bindings/`, each off by default
  and built only when asked with `make NETCHAN_LUA=1` or
  `make NETCHAN_PASCAL=1`. Both sit on one flat C shim, `netchan_bind`, that
  wraps the libraries in opaque handles and field accessors, so a binding
  never depends on a netchan struct layout. The shim covers the protocol core,
  the encrypted transport, discovery, the keystore, and the login
  conversation. Nothing in the core build changes unless a binding is enabled.

## 0.10.0 - 2026-11-14

A single-clock release. The wire format is unchanged, but the C API is not, so
a vendored copy cannot be dropped in without touching call sites.

### Changed

- `netchan_feed` and `netchan_send_next` each take a new `now_ms` argument, the
  same millisecond clock `netchan_service` already took. Before this, feed and
  send stamped receive and send times from the library's own `nc_now_ms()`
  while service compared them against the caller's `now_ms`. The two were a
  millisecond apart often enough to underflow a timer, which 0.9.4 patched with
  a per-comparison clamp. The clock is now the caller's at every entry point,
  held on the connection and read everywhere, so stamps and comparisons share
  one source. The clamp stays as a guard against a caller whose clock runs
  backward. Callers must add `now_ms` to every `netchan_feed` and
  `netchan_send_next` call. The clock must be one monotonic source that never
  runs backward across calls; it need not match any wall clock.

## 0.9.4 - 2026-11-14

A correctness release for the service timers. The wire format is unchanged,
so a vendored copy can be replaced in place.

### Fixed

- A just-connected peer could be closed at once by the idle timeout. netchan
  stamps receive, send, and ping times from its own `nc_now_ms()` read inside
  `netchan_feed`, while `netchan_service` is handed a `now_ms` the caller
  sampled separately. When the monotonic clock advanced a millisecond between
  those two reads, an unsigned `now_ms - last_recv_ms` underflowed to a huge
  idle and tripped the idle timeout immediately. The same skew could trip the
  connect-retry and keepalive timers and report a bogus RTT. All of these now
  go through `nc_ms_since`, which treats a stamp in the near future as zero
  elapsed. This showed up as an intermittent handshake failure on a loopback
  socket, where the caller's `now_ms` and the feed's clock read fall on
  opposite sides of a millisecond boundary.

## 0.9.3 - 2026-11-14

A correctness release for the connection handshake. The wire format is
unchanged, so a vendored copy can be replaced in place.

### Fixed

- A single lost `CONNECT_ACCEPT` stranded the client in `CONNECTING` forever.
  The client kept retransmitting `CONNECT_INIT`, but a server that had already
  reached `CONNECTED` ignored the duplicate and never answered again. A
  connected server now re-sends `CONNECT_ACCEPT` when its peer retransmits
  `CONNECT_INIT`, so the handshake survives a dropped accept.
- Processing `CONNECT_ACCEPT` is now idempotent. Because the server can emit the
  accept more than once, a client that received it twice pushed a second
  `NETCHAN_EV_CONNECTED` for one connection. The client now ignores the accept
  once it is `CONNECTED`.
- A `CONNECT_INIT` whose connection id did not match the established peer no
  longer overwrites `remote_id` on a connected server. A stray or spoofed init
  could otherwise redirect outgoing packets to the wrong id, which the real
  peer then rejected, breaking a live session. Only an init from the established
  peer re-sends the accept.

## 0.9.2 - 2026-08-10

A correctness release for the interactive auth method. The wire protocol and
the source API are unchanged from 0.9.1, so a vendored copy can be replaced in
place.

### Fixed

- The interactive auth arena carves `struct nc_form_field` and friends out of
  the buffer the caller supplies, and it aligned the offset within that buffer
  rather than the address the array lands at. A caller whose buffer did not
  start on a pointer boundary got misaligned structs, which UBSan reports and
  which is undefined behaviour on any target. The arena now pads from the
  address, so any buffer will do, and no alignment is asked of the caller.
  `test_nc_auth_ia` hands over a deliberately odd one.
- The same function's bounds check could overflow. `at + count * size` is now
  written as `count > (cap - at) / size`, with `at > cap` ruled out first.

### Changed

- The vendored `libiox` under `examples/` is the 0.1.0 release. It fixes timer
  and signal state that was global rather than per loop, a `POLLNVAL` busy
  spin, an unchecked `errno` in `iox_loop_run`, and timer id overflow, and it
  adds Windows support. `examples/` is not part of any vendoring layer, so
  this reaches nobody who takes netchan through `tools/vendor.sh`.

## 0.9.1 - 2026-07-27

A packaging and tooling release. The wire protocol, the source API and the
generated code for a valid schema are all unchanged from 0.9.0.

Vendoring the `auth` layer from the 0.9.0 snapshot produces a tree that does
not compile. If that is what you have, take this release instead. Nothing
else about 0.9.0 needs replacing.

### Fixed

- `tools/vendor.sh` ships `idl/`, which holds `microser.h`. `auth` includes
  that header, so a vendored `auth` referenced a file the vendoring never
  copied and the build stopped at a missing include. `auth` now depends on
  the new `idl` layer and the printed include paths list it.
- `microser-gen.awk` rejects a variant label that is neither a number nor a
  value of a declared enum. Such a label resolved to 0 in silence, so two
  typos in one message emitted two `case 0:` labels and the mistake surfaced
  as a compile error in generated code rather than as a rejected `.idl`.
  Labels that collide on the same value are rejected for the same reason.

### Added

- A `disco` layer, covering `discovery/`. `nc_beacon.c` includes
  `microser.h` too, so it depends on `idl` as `auth` does. The usage text
  had described both layers since they were written. Only the tables that
  implement them were missing.

## 0.9.0 - 2026-07-27

netchan's own wire protocol is untouched, so the core still talks to 0.8.0.
`nc_auth` gains five message types for a third login method, and the minor
version moves for that and for the source API.

Old and new peers still meet, with one limit. An 0.8.0 client ignores a method
bit it does not know, so it logs in normally against a server that still
offers publickey or password. It cannot register, and a server offering
registration and nothing else leaves it with no method it understands.

### Added

- A third `nc_auth` method, interactive, in `auth/nc_auth_ia.c`. The server
  sends a form, the client renders it, the answers come back, and the loop
  repeats until the server is satisfied. One method rather than one per
  scheme, following ssh's keyboard-interactive: registration, an emailed
  code, a one-time token and a second factor all ride it, and nothing in the
  library learns what any of them mean.
- `struct nc_form` and `struct nc_form_field`, a self-describing form of typed
  fields: text, password, email, integer, phone, bool, choice, note and link.
  A form is configuration a server operator writes, so a client renders one it
  was never compiled against. Top to bottom, one field per row, is all the
  layout it needs.
- `nc_auth_supply_method`, `nc_auth_form`, `nc_auth_submit`, `nc_auth_cancel`,
  `nc_auth_waiting`, `nc_auth_registered`, `nc_auth_offered`, and the pending
  token calls, for the client. `nc_auth_server_interactive`,
  `nc_auth_server_resume`, `nc_auth_server_token` and the `nc_auth_value_*`
  accessors, for the server.
- `nc_auth_clear`, which wipes the conversation and its buffer and tells the
  application to drop a half-finished registration. Call it whenever a session
  ends, however it ends.
- `nc_auth_frame` and `struct nc_auth_framer`, for a carrier that hands back
  bytes rather than messages. netchan's reliable channel preserves message
  boundaries and needs none of it; a TCP socket or a WebSocket does.
- `discovery/nc_beacon`, a UDP packet that says a server is here, for finding
  games on a local network. Builds and parses, and does nothing else: no
  socket, no timer, no address. Nothing in it is authenticated and nothing can
  be, which the header says at length.
- `examples/discovery/beacon_demo`, announcing and browsing over real sockets,
  including the two rules that keep a probe from being a reflector.
- `auth_client --register` and a registration form in `auth_server`, so the
  interactive method runs over a socket rather than only in a test.
- `prompt_reader_begin_visible`, for a form field that is not a secret.
- Documentation: [registration](docs/content/registration/) and
  [finding servers](docs/content/discovery/), both design pages that record
  what was rejected as well as what was built.

### Changed

- `NC_AUTH_NEED_*` gains `NC_AUTH_NEED_METHOD` and `NC_AUTH_NEED_FORM`. A
  `switch` over the enum has two new cases; a client that only does publickey
  never sees either, because the conversation suspends for a choice only when
  a server offers to make an account.
- `struct nc_auth` grows the interactive state. It is a public struct, so a
  caller that embeds one by value gets a bigger object.
- `idl` moves ahead of `auth` in `SUBDIRS`, since `nc_auth_ia.c` includes
  `microser.h` and needs `NETCHAN_IDL_INC` set at include time.

### Fixed

- `nc_auth` accepted a second form while one was still outstanding, which
  overwrites the buffer an application is part way through rendering and makes
  it submit one form's answers under another form's field names. The invariant
  was documented and unenforced; it is enforced now.

### Known gaps

- `nc_beacon_parse` and the form decoder both read from unauthenticated peers
  and neither is fuzzed. They are better candidates than `netchan_feed`, which
  is the only harness that exists.
- A meta-server announce is deliberately not signed. A signature proves a
  packet came from a key, not that the sender holds the address in it, and the
  listing site has to connect back regardless. Use HTTPS where server
  authenticity matters.

## 0.8.0 - 2026-07-26

The wire protocol is untouched. Everything here is source level, so a peer
built from this tree still talks to one built from 0.7.0. The minor version
moves because the source API does.

### Added

- `docs/coding-style.md`, the project's written C conventions, linked from the
  README. It is written to drop into another project unchanged.
- `make lint`, which checks the tree against that document: tabs, trailing
  whitespace, non-ASCII, missing final newline, `#pragma once`, per-file
  licence lines in C and in scripts, `extern` on a function declaration, bare
  `-1` returns, lines over 100 columns, a definition with its body on the
  signature line, a missing tag line, and declarations below the first
  statement of a block. It runs as its own CI job, so the conventions hold
  without a manual sweep.
- `make analyze`, a `gcc -fanalyzer` build that fails on a warning in the
  project's own code. The analyzer walks execution paths rather than matching
  patterns, so it catches what a review misses: it found a descriptor leaked
  down a failure branch in the secure-link test and a `bind` on an unchecked
  `socket` result in the UDP test, both fixed here.
- The manual is a multi-page site rather than one assembled HTML page:
  introduction, architecture, protocol overview, four tutorials, message
  encoding, protocol reference, testing and analysis, and the API reference.
  The prose was converted, not rewritten. The API reference is still generated
  from `src/netchan.h`, and `check-symbols.sh` still fails the build when prose
  names a function the header no longer declares, now across every page.
- Every documentation page carries the version it was built from. At a release
  tag that is the bare version; away from one it is the version, the commit
  count, and the abbreviated sha, so a page from an untagged build says which
  commit produced it.
- A fuzz harness for `netchan_feed`, the core's entire untrusted surface, with
  a checked-in corpus. `make run-tests` replays the corpus on every platform,
  which turns any input the fuzzer once crashed on into a regression test, and
  a CI job fuzzes for two minutes on top of that to explore new ground. Half a
  million executions found no crash.

### Changed

- Every layer now names its success and failure returns instead of returning a
  bare `0` and `-1`: `NETCHAN_OK`/`NETCHAN_ERR`, and the same pair under the
  `MC_`, `NC_UDP_`, `NC_CRYPTO_`, `NC_AUTH_`, `KS_` and `MEML_` prefixes. They
  are `#define`, so the return type stays a plain `int` and a caller that tests
  `< 0` without including the header is still correct. The values are
  unchanged. `netchan.h` and `microchan.h` kept their error causes as an enum,
  starting at `-2`.
- `nc_ws` and `microser` name only a failure value, `NC_WS_ERR` and `MS_ERR`.
  Their calls return a position or a length, where `0` is a real answer rather
  than success.
- Functions that answer a question return `bool`: `nc_crypto_ready`,
  `nc_crypto_failed`, `ks_authorized_key`, `ks_check_password`,
  `ks_user_exists`, `ks_keyfile_encrypted`, `mc_ipx_available`,
  `secure_link_up` and `auth_link_up`.
- No file carries a licence line any more, C or shell or awk. The root
  `LICENSE` is the one place the terms live, so relicensing is one edit rather
  than a sweep. The IDL compiler stopped emitting one into generated code too,
  so a regenerated codec matches.
- Declarations sit at the top of the block that uses them. Where the value
  came from a call whose order matters, or from a read a guard clause proves
  is in bounds, the type moved up and the assignment stayed put.
- Doc comments in the public headers open with `/**`, so an API description is
  distinguishable from the prose that explains a file.

### Breaking

- The `nc_auth` conversation states are renamed to `NC_AUTH_STATE_PENDING`,
  `NC_AUTH_STATE_OK` and `NC_AUTH_STATE_DENIED`. `NC_AUTH_OK` now means a call
  succeeded, which is what it means in every other layer. Code that compared
  `nc_auth_state()` against the old names has to follow, and it will not fail
  quietly: the old spellings no longer exist.
- The `nc_auth_server_cb` callbacks `check_key` and `check_password` return
  `bool` rather than `int`. An existing implementation keeps working once its
  own signature changes; the compiler flags the mismatch.
- `auth/keystore.h` guards with `KS_KEYSTORE_H` and `examples/common/sockutil.h`
  with `SU_SOCKUTIL_H`, so a vendored copy cannot collide with a host project's
  own `KEYSTORE_H` or `SOCKUTIL_H`.
- `microchan/tests/mc_memlink.{c,h}` is renamed to `memlink.{c,h}`, matching
  the `meml_` symbols it exports, and its guard is `MEML_MEMLINK_H`. The build
  library is `memlink`. This is test-only and ships to nobody, but a project
  that vendored microchan's tests has a file to rename.

## 0.7.0 - 2026-07-24

### Added

- An `idl/` layer, which brings microser back as a message encoder for a
  channel's payload. `microser.h` is the runtime, a header-only reader and
  writer for tagged fields, and `microser-gen.sh` compiles an `.idl` file into
  a C struct with an encode and a decode function. The core still names neither
  a socket nor a serialiser: netchan moves opaque bytes, and this says what
  they mean.
- A dispatch table generated from the same `.idl`, so a program routes an
  incoming datagram to a typed handler instead of switching on a tag itself. A
  channel's `content_type` is the topic, read back from its OPEN, so a channel
  can be routed before a byte of payload is read.
- A manual, built by `docs/build.sh` into one self-contained page and deployed
  to GitHub Pages on a push to main. The prose is hand written, the API
  reference is generated from `src/netchan.h`, and `check-symbols.sh` fails the
  build if the prose calls a `netchan_` function the header no longer declares.
  Diagrams are rendered to SVG at build time by mscgen and graphviz, with their
  colors swapped for `currentColor` so one file serves light and dark.

### Fixed

- The IDL compiler folded two variant fields sharing a tag number into a single
  struct member, so a union that reused a number generated code that did not
  compile. Every variant field now gets its own member and its own decode case.
  The field-number check also compared only plain fields against each other, so
  a plain field colliding with a variant or with the discriminant reached the C
  compiler as a duplicate case value. The full field set is checked now, and a
  collision is reported by name.
- A generator run with no output base wrote empty `.c` and `.h` files. The
  guard was in `BEGIN`, where `exit` still runs `END`. It is in `END` now,
  where `exit` is terminal.
- The chat server polled a peer it had just freed.

### Changed

- The IDL compiler and the API-reference generator moved out of shell
  single-quoted strings into `microser-gen.awk` and `gen-api.awk`, invoked with
  `awk -f`. Every apostrophe and quote in them was a quoting hazard, and one
  such apostrophe had already spilled part of the program to the shell. As
  ordinary source files they parse-check and pass `gawk --lint`. Generated
  output is unchanged. A vendored copy needs both files of each pair.

## 0.6.0 - 2026-07-23

### Added

- `netchan_disconnect()`: queue a DISCONNECT for the peer and enter CLOSING,
  without freeing. netchan has no socket of its own, so a caller must run one
  `netchan_send_next` cycle to put the frame on the wire, then `netchan_close`
  to free. This is the graceful-shutdown counterpart to `netchan_close`, which
  frees without telling the peer anything. It does nothing unless the session
  is CONNECTED, and the frame is best effort: it goes out once, unreliably,
  and is not retransmitted, so a lost datagram leaves the peer waiting out its
  idle timeout as before.

### Changed

- `netchan_close` no longer queues a DISCONNECT. It wrote the frame into a
  buffer the same call then freed, so nothing ever reached the wire, and the
  dead write made close read like a graceful shutdown.

### Fixed

- A repeated DISCONNECT no longer raises a second `NETCHAN_EV_DISCONNECTED`.
  Nothing in the receive path filters a duplicated or replayed datagram, so
  the frame that ended a session can arrive again and the application saw a
  second disconnect for a connection it had already torn down. Only a session
  that still believes it is live reports the news now. One that disconnected
  locally advances to CLOSED without an event, since its caller ended the
  session itself and is not waiting to be told.

- The transport wrappers closed a live connection with `netchan_close` alone,
  so nothing told the peer the link had ended and it waited out its idle
  timeout, seconds later, to notice. `secure_link_close`, `auth_link_close`,
  and the chat example now call `netchan_disconnect`, flush, then
  `netchan_close`, so a peer sees a clean shutdown at once. A program that
  copied one of these wrappers as its starting point inherited the delay; that
  is exactly how it was found downstream. The two encrypted wrappers skip the
  disconnect when their keys are not ready, since the flush would seal nothing
  and drop the frame. A session only reaches CONNECTED after its crypto
  handshake, so this never skips a disconnect a live link would have sent.

## 0.5.0 - 2026-07-20

The first tagged release. Earlier versions here describe the tree as it was
developed, not as anything anyone could name and fetch.

### Fixed

- The build passed `ar rvD`, whose `D` flag is GNU binutils only, so building
  any archive failed on macOS, and with the archiver's stderr discarded it
  failed with no message. Fixed upstream in modular-make 1.8.5, which probes
  for the flag, adds `c` so the archiver is silent unless something is wrong,
  and no longer discards its stderr. The vendored `GNUmakefile` moves from
  1.8.0 to 1.8.5.
- `nc_crypto` and `keystore` called `getrandom(2)` unconditionally, so
  neither compiled anywhere but Linux. Both now select a backend at compile
  time: `arc4random_buf` on macOS and the BSDs, `getrandom(2)` on Linux with
  a retry on `EINTR`, and `/dev/urandom` otherwise, which also covers a Linux
  kernel too old for the syscall. macOS is now built and tested in CI, which
  is how this was found.
- `nc_random_id()` fell back to an unseeded `rand()` whenever it could not
  read `/dev/urandom`, so every process produced the identical sequence of
  connection ids. That was the normal path on Windows, where the file does not
  exist, and reachable anywhere `/dev` is missing. It now asks the platform
  for real entropy, and the last-resort path mixes the clock with a stack
  address instead of calling `rand()` at all.
- Three tests read from a loopback socket without ever waiting and treated an
  empty queue as no traffic. Linux queues a loopback datagram inside
  `sendto()`, so the read always found it; macOS delivers through a separate
  context, so the reads came back empty and the tests gave up early. That
  failed the macOS CI job in `nc_udp_test` and `test_gnet`, and left
  `test_microchan` passing on a few microseconds of luck. The socket tests now
  wait for the datagram, and the protocol tests no longer use a socket at all.

### Added

- A version, and a way to get one. The project is SemVer from 0.5.0 on, the
  version is in `src/netchan.h` as `NETCHAN_VERSION_MAJOR`, `_MINOR`, `_PATCH`,
  `_STRING`, and a comparable `NETCHAN_VERSION` integer, and releases are git
  tags of the form `v0.5.0`. A release workflow refuses to publish a tag that
  disagrees with the header.
- `tools/vendor.sh`, which copies a release into another project's tree. It
  takes the layers you name plus the ones they depend on, from the source
  snapshot GitHub serves for the tag, and records what it took. It runs
  standalone or piped:

  ```sh
  curl -fsSL https://raw.githubusercontent.com/OrangeTide/netchan/v0.5.0/tools/vendor.sh \
    | sh -s -- --version v0.5.0 --layer auth
  ```
- `tests/netchan_test`: the channel accessors, including a receiver
  identifying channels by the content type carried in the peer's OPEN, and
  the truncation seam where the 64-byte field meets the 63-byte wire cap.
- Windows support for the library. The core takes its monotonic clock from
  `GetTickCount64` and its connection ids from `rand_s`; `nc_crypto` and
  `keystore` take entropy from `BCryptGenRandom`; `nc_udp.h` includes winsock2
  instead of `<sys/socket.h>`. `crypto/` and `auth/` need `-lbcrypt`, which
  the build now exports to their dependents. The core needs nothing on the
  link line, which is why it uses `rand_s` rather than the same call: a
  vendored `src/` still builds with nothing but a compiler.

  The examples are unchanged and remain POSIX. They own sockets, an event
  loop, and a terminal.
- A CI job that cross-compiles for Windows with mingw-w64 and runs every
  socket-free test binary under wine, so the entropy and clock backends are
  executed rather than merely linked. Without it this would rot unnoticed,
  which is exactly what happened to macOS.
- `netchan_chan_content_type()`, the accessor for the string given to
  `netchan_chan_open()` or carried in the peer's OPEN. It tells apart channels
  that share a netchan type, such as two reliable streams named "control" and
  "events". Never NULL; a channel opened without one reads back as "".
- `microchan/tests/mc_memlink`, an in-memory datagram link for tests:
  delivery is a function call, and loss, duplication, and reordering happen on
  a fixed count. `test_microchan` gains a check that the Go-Back-N window
  holds its line through reordering and duplication, which loopback UDP could
  not produce on demand.
- `microchan/tests/test_mc_udp`, covering the host UDP transport on its own:
  the ephemeral bind, the address packing, the return convention of a
  non-blocking recv, and that the address a datagram arrives with is usable as
  a destination.

### Changed

- `test_microchan` and `test_gnet` run over `mc_memlink` instead of loopback
  UDP. Neither the core nor the game net layer touches a socket, so the
  socket was testing nothing about them while making both tests
  platform-dependent. They are now deterministic everywhere, and `test_gnet`
  went from 1.2s to 0.3s.

- `microchan/`, a second library: the same idea with one allocation per
  connection and none after it, every buffer inside it fixed at compile time,
  Go-Back-N over an 8-message window instead of selective ack, and a core that
  fits in a 16-bit large-model DOS binary.
  Transports are IPX for MS-DOS and UDP for a host. It brings its own tests,
  the four-player `thor` game the variant exists for, and an Open Watcom
  `makefile` for the DOS target.

  It is a separate library, not a build option. Its API was renamed on import
  from `nc_*`/`NC_*`/`struct netchan` to `mc_*`/`MC_*`/`struct microchan`,
  because the two trees otherwise both define `struct nc_addr` with different
  layouts and both ship an `nc_addr.h`, `nc_udp.c/h`, and `netchan.c/h`. Same
  names, different meanings, one repository. Nothing links both.

## 0.3.0

The library is reorganised into layers, each in its own directory, and split
from the demo programs that used to sit alongside it.

### Added

- `crypto/nc_crypto`: long-term X25519 identity keys. A side that holds one
  puts its public half in the HELLO, and a second Diffie-Hellman folds it into
  the key derivation, so the first packet that opens is proof of possession.
  No signature on the wire, no extra round trip.
- `crypto/nc_crypto`: a `verify_peer` callback, called once with the peer's
  static key before any key material is derived from it. Deciding whether to
  trust a key is the application's business, not the transport's.
- `crypto/nc_crypto`: `nc_crypto_session_id()`, a 32-byte value derived from
  the same transcript as the session keys under a different label. Higher
  layers sign it to bind their authentication to one exact session.
- `auth/nc_auth`: the login conversation as a pair of state machines, with no
  socket, no netchan, and no event loop in them. Public key with a password
  fallback.
- `auth/keystore`: the five on-disk formats -- `known_hosts`, `host_key`,
  `authorized_keys`, `passwd`, and the client key file. All plain text with
  hex fields, and the key file can be sealed under an Argon2id passphrase.
- `tests/nc_crypto_test`: coverage for identity keys, for a refused peer
  sealing nothing, and for session ids differing between sessions.
- `VENDORING.md`, `CHANGELOG.md`, `LICENSE`.

### Changed

- **Wire break.** `nc_crypto`'s HELLO grew from 33 to 65 bytes: the static
  public key field is always present, zero-filled when the sender has no
  identity key, so both HELLOs are the same size and a spoofed source gets no
  amplification to abuse. A 0.3 peer cannot talk to a 0.2 peer.
- **API break.** `nc_crypto_init()` takes a `struct nc_crypto_cfg *` instead
  of two pointer arguments, so future knobs do not keep changing its
  signature. `nc_crypto_init(c, role, seed, psk)` becomes
  `nc_crypto_init(c, role, &(struct nc_crypto_cfg){ .eph_sk_seed = seed, .psk = psk })`,
  and `NULL` still selects a fresh ephemeral key and no pre-shared key.
- Sources moved into `src/`, `transport/`, `crypto/`, `auth/`,
  `third_party/`, `tests/`, and `examples/`. Includes are unchanged: every
  file still names its headers plainly and the build supplies the `-I`.
- The vendored modular-make `GNUmakefile` moved to 1.8.0.

### Removed

- The *Caves of Thor* game demo and the microser IDL it used. Both exercised
  the API rather than being part of it.
- The `nc_rtc` WebRTC gateway, which vendored mbedtls, libsrtp, and libpeer.
  It needs `cmake` and a real DTLS/SCTP stack, which is the opposite of what
  this repository is for.

## 0.2.0

- `crypto/nc_crypto`: the encrypted transport decorator. X25519 handshake,
  XChaCha20-Poly1305 per packet with a 64-bit counter nonce, and a sliding
  replay window on receive. It wraps datagrams on their way past, so the
  protocol core is not aware it exists.
- `transport/nc_ws`: a dependency-free WebSocket codec, handshake and framing,
  with no sockets of its own.
- `ws_gateway`: relays browser WebSocket clients onto an unmodified UDP server
  as ordinary peers, so a browser player and a native player share one server.

## 0.1.0

- The protocol core: multiplexed reliable, unreliable, and stream channels
  over an unreliable datagram transport, with connection migration, flow
  control, and no socket headers anywhere in it.
- `transport/nc_udp`: IPv4 and IPv6 packing into `nc_addr`, and the only file
  that names `sockaddr`.
