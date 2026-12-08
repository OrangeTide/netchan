# HARDEN: auxiliary parsers, supply chain, privacy, reporting

## HEADER

- Surface: auxiliary untrusted-byte parsers (discovery beacon, STUN and room code, hole-punch packet, login state machine, interactive auth, key-file formats), supply chain (vendor.sh, VENDORING.md, CI workflows), privacy (what leaves the machine), and reporting (disclosure route).
- Commit: 200c143
- Files in scope:
  - discovery/nc_beacon.c (257 lines), discovery/nc_beacon.h
  - nat/nc_nat.c (233 lines), nat/nc_nat.h
  - reach/nc_reach.c (128 lines), reach/nc_reach.h
  - auth/nc_auth.c (388 lines), auth/nc_auth.h, auth/nc_auth_int.h
  - auth/nc_auth_ia.c (1226 lines), read by triage: arena and unpack, decode_form, decode_answers, value_of, client and server message handlers, framer
  - auth/keystore.c (520 lines), auth/keystore.h
  - idl/microser.h (bounds helpers used by every parser), src/nc_addr.h (nc_addr layout)
  - tools/vendor.sh (275 lines), VENDORING.md (194 lines)
  - .github/workflows/ci.yml, release.yml, pages.yml
  - examples/discovery/beacon_demo.c and examples/auth/auth_client.c, read for privacy only
- Nothing in the repo was edited.
- No harness was compiled or run. The brief limits writes to this file, so every scenario below is reasoned from the lines. Each entry says which ones a standalone harness can reproduce and how.
- Ids are provisional. HARDEN/crypto-transport.md already exists in this tree with ids up to H-012, so these start at H-013 and will need renumbering when the rounds are merged.

## OBSERVED

### Parsers

Discovery beacon (discovery/nc_beacon.c)

- :62 rejects `len < 5 || len > NC_BEACON_MAX` before any byte is read. NC_BEACON_MAX is 512 (discovery/nc_beacon.h:56).
- :64-69 checks the 4-byte magic and accepts only kind 1 (ANNOUNCE) or 2 (PROBE).
- :159 loop runs while `pos < end`. :160 reads one tag byte only inside that bound.
- :166-169 length-prefixed fields go through `ms_read_bytes(p, pos, end, &data, 0xffff, &dlen)`. idl/microser.h:237-251 checks `pos + 2 > end`, then `pos + dlen > end || dlen > dmax`.
- :171-177 name and contact go through `take_str` (:137-146), which rejects when `(size_t)n + 1 > dstlen`. Destination sizes are name[65] and contact[65] (nc_beacon.h:96-97), so 64 bytes is the ceiling and the NUL is always written.
- :179-183 key requires `dlen == 32` exactly.
- :194-196 and :212-214 read 16-bit and 32-bit values through ms_read_u16 and ms_read_u32 (microser.h:161-167, 182-188), which both check the remaining bytes.
- :225-227 unknown wire types go to ms_skip (microser.h:259-276). Wire types above 4 return MS_ERR (-1).
- :248-254 probe parse reads only field 1 (game) and skips the rest.
- Build side, :108-118: `bounded_len(b->name, sizeof(b->name))` returns up to 65. A full 65-byte name fails `n <= NC_BEACON_MAX_NAME` at :109 and is dropped without error.
- Wire contents: announce carries game, wire, major, minor, port, players, capacity, modes, flags, instance, name, contact, and the 32-byte identity key (nc_beacon.h:85-98). Probe carries only the game id (:133). No hostname, username, MAC, or local IP field exists in the struct.

STUN binding response and room code (nat/nc_nat.c)

- :110-117 requires `len >= 20`, type 0x0101, magic cookie, and a memcmp of the 12-byte transaction id.
- :121-122 computes `body = 20 + be16(len field)` and clamps `end = min(body, len)`. Attributes are read from byte 20 onward.
- :123 loop is `i + 4 <= end`. :128 rejects an attribute where `i + 4 + alen > end`, then breaks.
- :83 for mapped addresses requires `len >= 8` and family 0x01 (IPv4). The XOR path at :87-90 uses the cookie.
- :140 advances `i += 4 + ((alen + 3) & ~3)`. The next iteration re-checks the bound.
- Room code encode, :172-193: requires outlen >= 15 (:180). Packs `ipv4 << 16 | port` into 48 bits, appends a 12-bit check, emits 12 base-32 symbols with dashes after the 4th and 8th (:186-190).
- Room code decode, :212-233: skips `-` and space, folds case and O/I/L look-alikes (:197-210), and returns error at the 13th symbol (:225-226). Requires exactly 12 symbols and a matching check (:229). Result is an IPv4 nc_addr.

Hole-punch packet (reach/nc_reach.c)

- :86 build requires outlen >= 16. :88 accepts only kinds 1 and 2.
- :112 parse requires `len >= 16`, :116 magic, :119 kind, :125 memcmp of 8 token bytes at offset 8. NC_REACH_TOKEN_LEN is 8 and NC_REACH_PACKET_LEN is 16 (reach/nc_reach.h:89-90).
- :51-55 rejects `len == 0` on either address and identical addresses.
- :70-73 hashes `&lo->len` (1 byte) and `lo->a` for `lo->len` bytes. Nothing checks `len <= NC_ADDR_MAX`. src/nc_addr.h:23 sets NC_ADDR_MAX to 20 and :25-28 declares `uint8_t len; uint8_t a[NC_ADDR_MAX]`.
- :74-75 writes the 8-byte token from FNV-1a output. The header says it is not a trust check (reach/nc_reach.h:147-148).

Login state machine (auth/nc_auth.c)

- :369-388 nc_auth_feed: :376 rejects `len < 1` and any state other than PENDING. :380 picks cap `NC_FORM_MAX_MSG` (2000) for bulk types (MSG_IA_FORM, MSG_IA_SUBMIT, per nc_auth_int.h:29) and `NC_AUTH_MAX_MSG` (256) otherwise. :381-382 rejects `len > cap`. :385-386 sets state DENIED on any error.
- Client: :79-92 nc_auth_start copies the user name (length from strlen, at most 64 since nc_auth_client_init used strncpy at :44-45).
- Client :204-206 MSG_METHODS requires `len == 2`. :225-227 MSG_OK has no length check and only reads msg[0]. :229-231 MSG_FAIL requires `len == 2`.
- Server :293-309 MSG_HELLO: :296 requires `len >= 2` and `!greeted`. :298-300 requires `ulen <= 64` and `len == 2 + ulen`. :301-302 copies and NUL-terminates. The bytes are not otherwise checked, so a name may contain space, newline, or any other byte.
- Server :311-334 MSG_PUBKEY requires `len == 97` (:316). Verifies the signature over a digest bound to the session id (:325-326), then calls check_key.
- Server :336-362 MSG_PASSWORD: :343-345 requires `plen <= 127` and `len == 2 + plen`. :350-351 copies into `char pass[128]` and NUL-terminates. Client side caps the password at 127 (:187-191).
- Attempt counting: :263-272 nc_auth_i_server_deny increments `tries` (field at nc_auth.h:319). Limit is NC_AUTH_MAX_TRIES = 6 (nc_auth.h:79). The counter lives in the per-connection struct.

Interactive auth (auth/nc_auth_ia.c)

- Primitives: sink_put (:163-183) checks `n <= 0xffff` and capacity. arena_str (:216-229) checks `used + n + 1 <= cap`. arena_array (:236-249) checks alignment and `count <= (cap - at) / size`.
- unpack (:255-276): :264-265 needs two bytes for each length prefix. :266 reads a 16-bit length. :268-269 checks `pos + slen <= len`. :270 copies through arena_str. No check for NUL bytes inside a record.
- next_str (:279-283) is `s + strlen(s) + 1`, so record stepping depends on NUL terminators written by arena_str.
- decode_form (:388-518):
  - :402-433 loop over outer tags. Non-bytes wire types and unknown fields go to ms_skip (:408-412, :425-428). Known bytes fields use ms_read_bytes with dmax 0xffff (:430-432).
  - :435-443 copies title and note into the caller buffer through the arena.
  - :446-449 unpacks the field blob. `end` is set to `ar.used`.
  - :451 count_records (:373-385) counts K_TYPE, K_ERROR, and K_OPTION records by key prefix.
  - :452-453 rejects `nf > NC_FORM_MAX_FIELDS` (24, nc_auth.h:91). The `ne` and `nopt` counts are not checked against a limit. They are bounded only by the arena, which is the caller buffer.
  - :455-459 carves fields, errors, and option arrays from the arena and rejects if any fails.
  - :466-473 K_TYPE increments `fi` and memsets the entry. Because `nf` is the same count, `fi < nf` holds.
  - :498-504 K_OPTION rejects past NC_FORM_MAX_OPTIONS (16). :514-516 stores counts as uint8.
  - NC_FORM_MAX_NAME (nc_auth.h:93), NC_FORM_MAX_LABEL (:94; enforced only on the server's send_wait at nc_auth_ia.c:987-988), NC_FORM_MAX_VALUE (:95), and NC_FORM_MAX_ERRORS (:96) are defined. A grep of auth/ finds no inbound check against NAME or VALUE. ERRORS appears only in a comment at nc_auth.h:231.
- decode_answers (:581-612): :591-602 loop. The F_ANSWERS blob goes to ms_read_bytes (:596). :608-609 unpacks. No per-value or per-count limit is applied.
- value_of (:620-642) walks records with `s < end` and next_str. It returns the first VALUE after a matching NAME.
- Client MSG_IA_FORM (:869-892): :870 drops while cancelling. :872 requires an outstanding method. :886-887 rejects a second form while one is pending. :888 decodes.
- Client MSG_IA_WAIT (:894-931): :907-915 parses note and token with ms_read_bytes and skip. :916-919 copies the token only when `tlen <= NC_FORM_MAX_TOKEN` (64), otherwise it is silently ignored. :920-928 copies the note through the arena.
- Server MSG_IA_BEGIN (:1073-1116): :1079-1080 requires `greeted` and no method in progress. :1081-1093 parse loop with ms_read_u8 for method (:1085-1086) and ms_read_bytes for token (:1087-1088). :1094-1095 accepts only REGISTER or INTERACTIVE. :1096 checks the method is offered. :1104-1110 passes the token to `iacb.resume` with `tlen` as received. No cap is applied to this token. The client-side and outbound paths do cap at 64 (:756, :965, :992, :811-813).
- Server MSG_IA_SUBMIT (:1118-1132): decode_answers, then submit, then `crypto_wipe(a->buf, a->strings)` (:1127-1128).
- Server MSG_IA_CANCEL (:1134-1141): requires `len == 1`.
- Framer (:1178-1226): :1203 rejects a push when `n > cap - len`. :1216-1217 needs `len >= 2`. :1219-1220 rejects a zero length. :1221-1222 returns 0 while the frame is incomplete, with no comparison of `need + 2` to `cap`. A frame larger than the buffer therefore stalls until the next push overflows the capacity check and returns ERR. The header documents this at nc_auth.h:631-633.

Key store (auth/keystore.c)

- ks_random (:49-87): BCryptGenRandom on Windows, arc4random_buf on BSD and Apple, getrandom with /dev/urandom fallback on Linux.
- stretch (:154-180): Argon2id with 8192 blocks and 3 passes (:39-40). :171-176 mallocs 8 MiB. On failure :173-175 comment says "Failing closed beats deriving a guessable key", then `memset(out, 0, 32)` and `return`. The function is `void`, so callers cannot see the failure.
- Callers of stretch: ks_check_password :346 (always runs, comment at :341-345), ks_passwd_add :364 (ignores result), ks_keyfile_generate :414 (ignores result, then seals with `key`, :418), ks_keyfile_load :512 (ignores result, then unlocks, :517).
- open_private (:140-152): `open(path, flags, 0600)`. The mode argument applies only when the file is created.
- ks_host_key (:237-259): reads an existing file (:244). Otherwise generates a key, opens with `O_WRONLY | O_CREAT | O_TRUNC` (:252), and writes hex. :255-257 writes and fcloses without checking the return values. Secret hex is held in `char hex[KS_LINE]` (:240) and not wiped.
- ks_passwd_add (:355-377): no validation of `user`. :373 writes `"%s %s %s\n"` with `user` verbatim. :362 random salt, :364 stretch.
- ks_keyfile_generate (:383-437): :392 seed from ks_random. :396 `open_private(path, "w", O_WRONLY | O_CREAT | O_TRUNC)` with no existence check. :402-404 magic and pk. :406-425 encrypted path (salt at :409-413, stretch at :414, aead_lock at :418, fixed zero nonce at :417). :427-429 plaintext path writes sk hex. :428 and :388 keep sk hex in `char hex[161]` with no wipe. :432 fclose unchecked. Returns KS_OK at :436.
- keyfile_scan (:441-475) and keyfile_load (:489-520): :502 for kdf "none" decodes sk and returns 0 without checking pk against sk. :509-510 returns -2 without a passphrase.
- keystore.h:84-86 documents ks_keyfile_generate as "write it to path with mode 0600". The doc does not say the file is replaced.
- Reading: ks_known_host, ks_authorized_key, ks_user_exists, ks_check_password read with `fgets(line[512])` and `sscanf("%511s ...")`. Widths fit the buffers. Lines longer than 511 bytes are split by fgets.

Bindings: bindings/netchan_bind.c:802-832 forwards ks_known_host_add, ks_authorized_key, ks_check_password, ks_passwd_add, and ks_user_exists directly to the caller.

### Supply chain

vendor.sh (tools/vendor.sh)

- :25-27 REPO, BASE_URL, and API_URL can be overridden by environment variables.
- :168-173 with `--version latest` (the default at :29), fetches the tag from `$API_URL/repos/$REPO/releases/latest` and parses it with sed (:170-171).
- :175-178 prefixes "v" if missing. The value is not validated before it is placed in the URL at :188.
- :107-117 fetch uses `curl -fsSL` or `wget -qO`. Nothing else.
- :188-191 downloads `$BASE_URL/$REPO/archive/refs/tags/$VERSION.tar.gz` to `$TMP/src.tar.gz`.
- :194 `tar -xzf` into `$TMP`. :199-205 finds the directory containing `src/netchan.h`. No check for symlinks or other members.
- :212-219 with `--force`, reads the previous layer list from `DEST/VENDORED.md` and `rm -rf`s the matching layer paths.
- :221-230 copies each layer with `cp -R`, after `rm -rf` of the destination.
- :233 copies LICENSE. :237-252 writes VENDORED.md, recording Version and Source (the URL) and Layers.
- Grep for sha, digest, checksum, signature, gpg, or minisig across tools/vendor.sh and VENDORING.md: no matches. The only "digest" hit is in a different context. No hash is pinned or verified.

VENDORING.md

- :8-16 says the tag is the release mechanism and "GitHub builds the archive on demand".
- :18-26 the first one-liner is `curl -fsSL https://raw.githubusercontent.com/OrangeTide/netchan/main/tools/vendor.sh | sh -s -- --layer auth ...`. It pulls the script from `main`.
- :34-38 says "For a repeatable build, name the release and take the script from that same tag ... A tag names an immutable commit, so the script you run ... cannot change under you."
- :40-44 gives the tag-pinned two-step form (download, read, run).
- :145-158 Monocypher 4.0.2, "Local changes: none". No digest recorded for any vendored file. Same for GNUmakefile (modular-make 1.8.5, :182-189).

Workflows (.github/workflows/)

- ci.yml:10-11 top-level `permissions: contents: read`. No job overrides. No `secrets.` reference in the file.
- ci.yml:20 `OW_RELEASE: 2026-07-13-Build`.
- ci.yml:233-281 job `dos`: :244 actions/cache@v6 keyed at :247 by `open-watcom-${OW_RELEASE}`. :254 `curl -fsSL "$url/$OW_RELEASE/ow-snapshot.tar.xz" | tar -xJ -C ~/open-watcom`. No checksum.
- ci.yml:122 upload-artifact@v4 (fuzz job). ci.yml:277 upload-artifact@v6 (dos job). ci.yml:290 setup-emsdk is pinned to a full commit SHA with a `# v16` comment. Other actions use tags: checkout@v6 (lines 30, 55, 78, 99, 136, 207, 238, 288), cache@v6 (244).
- ci.yml:131-193 job `vendorable` runs `vendor.sh` against a file:// mirror built from the checkout (NETCHAN_VENDOR_BASE_URL), so CI exercises the fetch path without a hash step either.
- release.yml:17-18 top-level `permissions: contents: write`. One job, `release` (:21-23).
- release.yml:26 actions/checkout@v6 with default settings. No `persist-credentials: false`.
- release.yml:45-48 step "Build and test" runs `make` and `make run-tests` in the job that holds the write-scoped token.
- release.yml:60-end runs `gh release create` with GH_TOKEN from `github.token`. Notes are written to a file (comment at :53-58 says ${{ }} is kept out of the script).
- release.yml:78 writes a notes block with `curl -fsSL https://raw.githubusercontent.com/$GITHUB_REPOSITORY/$TAG/tools/vendor.sh | sh -s -- --version $TAG` into every release body.
- pages.yml:23-26 top-level `permissions: contents: read, pages: write, id-token: write`. Applies to the `build` job (:35-64), which also runs on `pull_request` (:19).
- pages.yml:66-78 `deploy` job holds `needs: build` and `if: startsWith(github.ref, 'refs/tags/v')`.

### Privacy

- Beacon fields: see Parsers above. No hostname, username, MAC, or local IP in the struct or in the packet body.
- nc_beacon.h, comment block after the struct, states that the patch version and the administrator's login name are deliberately left out. It also says the identity key "authenticates nothing on its own".
- nc_beacon.h:95 `instance` is "a random number chosen at startup". nc_beacon.h:98 `key` is the server's identity public key.
- examples/discovery/beacon_demo.c:280 sets `instance` to `getpid()`. :224-238 fills name, and sets contact to a fixed string. :340 prints `b->name` with `%s` to stdout. :117-120 enumerates local interface addresses with getifaddrs.
- examples/auth/auth_client.c:516 `getenv("USER")`. :520 `c.user = env_user ? env_user : "player"`. This becomes the MSG_HELLO name (nc_auth.c:79-92).
- Library logging: `grep printf|fprintf|perror|syslog` over src, transport, discovery, nat, reach, auth, crypto returns only transport/nc_ws.c:221 and :240 (snprintf into HTTP response buffers), src/netchan.c:677 (snprintf into a field), and keystore.c writes to files. No library code writes peer addresses or names to a log.
- Telemetry: grep for telemetry, analytics, sentry, and http(s) URLs over *.c, *.h, *.sh (excluding docs and _build) returns only the vendor.sh URLs and license text. No network I/O exists in the library sources in scope.
- nat/nc_nat.h:124-126 defines the room code. No key or secret goes into it.

### Reporting

- `find . -iname '*security*'` (excluding .git, _build, _out): no results.
- No CONTRIBUTING file. No SECURITY file.
- grep -i for "vulnerab", "disclos", "security@" over *.md: no reporting text. README.md contains no "security" heading. docs/content/registration and docs/content/sharding mention security as a design topic, not a reporting route.

### Tests and fuzzing

- tests/fuzz_netchan_feed.c and tests/fuzz_server_admit.c exist. CI fuzz job (ci.yml:94-130) builds only fuzz_netchan_feed.
- No fuzz target exists for the beacon parser, STUN parser, reach parser, the auth message decoders, or keystore.

## JUDGED

Summary (provisional ids, severity, claim, where, falsifier):

| id | sev | claim | where | falsifier |
|---|---|---|---|---|
| H-013 | HOLD | A failed Argon2 allocation returns an all-zero key and keyfile_generate seals the secret under it | auth/keystore.c:154-180, 414-418 | keyfile_generate with a passphrase returns KS_ERR and writes no file when the 8 MiB allocation fails |
| H-014 | HOLD | ks_passwd_add writes user names unvalidated into a line-oriented file, so an app that passes a peer name can create other accounts | auth/keystore.c:355-377; auth/nc_auth.c:298-302 | ks_passwd_add rejects names containing newline, CR, space or NUL with KS_ERR and leaves the file unchanged |
| H-015 | WARN | Inbound caps for field name, label, value, error text and resume token are documented but not enforced on decode | auth/nc_auth.h:93-97; nc_auth_ia.c:1087-1110, 412-511, 591-612 | A 1000-byte answer value or a 200-byte BEGIN token is rejected |
| H-016 | WARN | keyfile_generate truncates an existing identity key without a check, and the old file mode survives | auth/keystore.c:396, 141-152; keystore.h:84-86 | Generating over an existing file returns KS_ERR and leaves it unchanged, or the mode is 0600 afterward |
| H-017 | WARN | vendor.sh installs a fetched tarball with no digest or signature check | tools/vendor.sh:188-194, 237-252 | vendor.sh aborts when the tarball's sha256 differs from a value pinned in the script |
| H-018 | WARN | VENDORING.md recommends piping main into sh, and says a tag is immutable, with no hash | VENDORING.md:23-26, 34-38; release.yml:78 | The documented one-liner pins a tag and verifies a hash |
| H-019 | WARN | release job holds a write token during make and leaves it in .git/config | .github/workflows/release.yml:17-18, 26, 45-48 | The publish step is a separate job with contents: write and checkout sets persist-credentials: false |
| H-020 | WARN | CI downloads a 150 MB toolchain snapshot with no checksum, cached under a tag-named key | .github/workflows/ci.yml:244-254 | The download step verifies a pinned sha256 before tar |
| H-021 | WARN | No SECURITY file and no disclosure route | repository root | A SECURITY.md exists and names a private channel (GitHub private reporting or a mailbox) |
| H-022 | WARN | auth_client sends the local $USER as the default login name | examples/auth/auth_client.c:516-520 | Without --user the MSG_HELLO name is "player" |
| H-023 | NOTE | A NUL inside a length-prefixed string is treated as a record boundary | auth/nc_auth_ia.c:264-272, 279-283, 374-384, 620-641 | unpack rejects any record containing 0x00 |
| H-024 | NOTE | MSG_OK accepts any length | auth/nc_auth.c:225-227 | An MSG_OK of length 1 and one of length 9 do not both reach OK |
| H-025 | NOTE | nc_reach_session trusts nc_addr.len | reach/nc_reach.c:51-75; src/nc_addr.h:23-28 | peer->len > 20 returns NC_REACH_ERR |
| H-026 | NOTE | Beacon build silently omits a name of 65 or more bytes | discovery/nc_beacon.c:108-110 | nc_beacon_build returns an error for a full 65-byte name |
| H-027 | NOTE | The beacon demo prints the peer's name with %s, so control bytes reach the terminal | examples/discovery/beacon_demo.c:340; nc_beacon.c:171-172 | Names are filtered to printable characters before printing |
| H-028 | NOTE | The room code is a reversible encoding of the public IPv4 and port | nat/nc_nat.c:172-233; nat/nc_nat.h:124-126 | The code needs a key or secret to decode |
| H-029 | NOTE | Beacon instance and identity key are stable per-host identifiers on the broadcast domain | discovery/nc_beacon.h:95, 98; beacon_demo.c:280 | Instance changes on every restart and is not derived from the PID |
| H-030 | NOTE | Key store write and close return values are ignored, so a short write reports success | auth/keystore.c:228-229, 256-257, 373-374, 402-432 | A write error (for example a full disk) makes the function return KS_ERR |
| H-031 | NOTE | Secret key hex copies are not wiped | auth/keystore.c:240-255, 388-429, 446-472 | crypto_wipe covers the hex buffers |
| H-032 | NOTE | Login attempt cap is per connection, not per peer or per account | auth/nc_auth.h:79, 319; nc_auth.c:263-272 | The library refuses further attempts across connections from one peer |
| H-033 | NOTE | Actions are pinned by mutable tags, with mixed pinning levels | ci.yml:122, 277, 290; all workflows | Every third-party action is pinned to a full commit SHA |
| H-034 | NOTE | pages.yml gives pages and id-token write permission to the build job | .github/workflows/pages.yml:23-26, 35-64 | The write permissions are scoped to the deploy job |
| H-035 | NOTE | Vendored third-party code has no recorded digest | VENDORING.md:145-158, 182-189 | A digest file exists for monocypher and modular-make |
| H-036 | NOTE | kdf "none" key files are not checked for pk matching sk | auth/keystore.c:501-502 | keyfile_load rejects a file whose pk does not derive from sk |
| H-037 | OPP | No fuzz target covers the beacon, STUN, reach, auth decoders, or keystore | tests/ (fuzz_netchan_feed.c, fuzz_server_admit.c only); ci.yml:94-130 | A fuzz target for one of these parsers exists in tests/ and runs in CI |

### H-013 HOLD: failed Argon2 allocation yields an all-zero key that is used to seal the secret

- Claim: stretch() has no failure return. On malloc failure it writes 32 zero bytes and returns, and ks_keyfile_generate then seals the 64-byte secret key with that zero key and reports KS_OK. The comment at keystore.c:173 says the design is to fail closed.
- Lines: auth/keystore.c:154-180 (stretch, failure at :171-175), :414-418 (generate seals with key), :512-517 (load unlocks with key), :364 (passwd_add stores the hash), :346 (check_password).
- Scenario: Preconditions: a host where a 8 MiB allocation fails (constrained memory), and ks_keyfile_generate is called with a non-empty passphrase. Result: the file is written with kdf argon2id, a random salt, and an AEAD ciphertext whose key is 32 zero bytes. Anyone can unseal it with the zero key, so the passphrase protects nothing. A later load with the right passphrase on a host where malloc works gets return -2 (bad passphrase), because the real key differs from zero. For passwd_add under the same failure, the stored hash is 32 zero bytes. Login for that account can never succeed, and nothing reports the error. Reasoned from the lines.
- Falsifier: Build keystore.c with monocypher.c and link with `-Wl,--wrap=malloc` so that a request of 8388608 bytes returns NULL. Call ks_keyfile_generate with a passphrase. The current code returns KS_OK and writes the file, so a result of KS_ERR with no file discriminates the finding. Harness-reproducible.
- Fix shape: Make stretch return an int. Propagate failure from ks_keyfile_generate, ks_keyfile_load, ks_passwd_add, and ks_check_password, and wipe any partial output. Remove the zero fill. Keep the 8 MiB buffer, or use a stack-free fallback that still fails closed.

### H-014 HOLD: user names are written unvalidated into a line-oriented credential file

- Claim: ks_passwd_add writes the user name as-is with "%s %s %s\n". The server side accepts any byte in a MSG_HELLO user name up to 64 bytes. An application that registers the peer's name therefore lets a single registration write an extra account line.
- Lines: auth/keystore.c:355-377, specifically :373. auth/nc_auth.c:298-302 copies name bytes without checking them. bindings/netchan_bind.c:826 forwards the call unchanged.
- Scenario: Preconditions: a server application passes the peer-supplied user name (from nc_auth_user) to ks_passwd_add, and the server allows self-registration. The attacker registers the name "alice\nadmin" with password P. The file gets the line "alice" (ignored by the parser, which needs three tokens) and then "admin SALT HASH(P)". ks_user_exists("admin") is true, and ks_check_password("admin", P) returns true. If admin already exists, the earlier line wins, so the impact is pre-creating the account on a fresh store. Reasoned from the lines. The in-tree examples do not call ks_passwd_add, so this depends on app wiring, and that is why the severity is HOLD and not BLOCK.
- Falsifier: ks_passwd_add returns KS_ERR for any user containing '\n', '\r', ' ', or NUL, and leaves the file unchanged. The current code writes a second line. Harness-reproducible with keystore.c and a temp file.
- Fix shape: Validate names in ks_passwd_add and ks_authorized_key (and ks_known_host_add) against a character set (for example [A-Za-z0-9_.-], length 1 to 64). Reject everything else. Document the rule in keystore.h.

### H-015 WARN: documented inbound caps for names, labels, values, errors, and tokens are not enforced

- Claim: nc_auth.h documents NC_FORM_MAX_NAME 32, NC_FORM_MAX_LABEL 128, NC_FORM_MAX_VALUE 256 ("one submitted answer"), NC_FORM_MAX_ERRORS 500, and NC_FORM_MAX_TOKEN 64 ("a resumption or bearer token"). The decoders enforce only the 2000-byte message cap and the arena size, so a peer can send far larger values. Application code that sizes buffers from these constants can overflow.
- Lines: auth/nc_auth.h:93-97, :231. Inbound paths: nc_auth_ia.c:412-511 (decode_form: no per-field cap), :591-612 (decode_answers: no per-value cap), :1087-1110 (BEGIN token: no cap, passed to iacb.resume with tlen). Client WAIT token is capped at :916. NC_FORM_MAX_NAME and NC_FORM_MAX_VALUE are not referenced anywhere in auth/.
- Scenario: Preconditions: an authenticated session (for the answer path) or any peer that can reach the login (for the BEGIN token). A client submits one answer of about 1900 bytes, or a BEGIN with a 1900-byte token. The arena accepts it because the caller buffer is large enough, and the application's submit or resume callback receives it. If that application copies into a 256- or 64-byte array, it overflows. The library itself does not overflow. Reasoned from the lines.
- Falsifier: decode_answers returns NC_AUTH_ERR for a value longer than NC_FORM_MAX_VALUE, and nc_auth_i_ia_server does not call submit. Current code calls submit. Harness-reproducible with a stub submit callback that records the length.
- Fix shape: In decode_answers, reject values longer than NC_FORM_MAX_VALUE. In decode_form, reject names over NC_FORM_MAX_NAME, labels and notes over NC_FORM_MAX_LABEL, error text over the ERRORS budget. In BEGIN, reject tokens over NC_FORM_MAX_TOKEN, matching the client side.

### H-016 WARN: keyfile_generate replaces an existing identity file and keeps its old mode

- Claim: ks_keyfile_generate opens the target with O_TRUNC and no existence check. The 0600 mode applies only when the file is created, so a regenerate over an existing 0644 file leaves it readable by others. The header says the file is written "with mode 0600".
- Lines: auth/keystore.c:396 (open with O_TRUNC), :141-143 (mode argument only on create), :409-413 (random failure after truncation leaves a partial file), keystore.h:84-86 (documented mode).
- Scenario: Preconditions: a caller invokes ks_keyfile_generate on a path that already holds a key. Result: the old identity is destroyed without warning. If the old file was 0644, the new secret key is also 0644. If ks_random fails at :410 after the truncate, the file is left with the magic and pk only, and the old key is gone. Reasoned from the lines.
- Falsifier: Create a file with mode 0644, call ks_keyfile_generate on it, and stat it. The current code returns KS_OK with mode 0644 and new contents, so a mode of 0600 or a KS_ERR with unchanged contents discriminates. Harness-reproducible in a temp dir.
- Fix shape: Open with O_EXCL for generation and return KS_ERR if the file exists, or add an explicit overwrite flag. Call fchmod(fd, 0600) after open. Write to a temp name and rename into place.

### H-017 WARN: vendor.sh trusts the network for the tarball and does not verify a hash

- Claim: vendor.sh fetches the source archive for a tag, unpacks it, and copies its directories into the project. It does not check a digest or signature, and nothing pins one. The VENDORED.md it writes records only the URL.
- Lines: tools/vendor.sh:188-194 (fetch and tar), :199-205 (locate source directory by file presence only), :221-230 (copy), :237-252 (VENDORED.md records Source URL, no digest). :168-173 resolves "latest" from the GitHub API, which is also unverified. No match for sha, digest, checksum, or signature in the file.
- Scenario: Preconditions: a repository tag is re-pointed, the account that publishes releases is compromised, or a mirror is set through NETCHAN_VENDOR_BASE_URL (VENDORING.md:49-50). Result: a tarball with altered src/ or crypto/ code is accepted, copied, and recorded as the version. The script exits 0. Scope note: HTTPS protects the transfer, not the content, so the trust is in GitHub and the tag. Harness-reproducible with a shell run: create a tarball with an altered src/netchan.h, point NETCHAN_VENDOR_BASE_URL at file:// with a matching tree, and run with --version. The copy succeeds, which confirms no check.
- Falsifier: vendor.sh exits non-zero when the sha256 of the fetched tarball differs from a value pinned in the script or passed with a flag. The current script has no such step, so a successful copy from a tampered tarball discriminates.
- Fix shape: Ship a table of tag to sha256 in the repo (or in the release notes and VENDORING.md). Verify the tarball before tar. Record the digest in VENDORED.md. Consider a detached signature (for example minisign or an SSH signature over the tag). Validate --version against `^v[0-9]+\.[0-9]+\.[0-9]+$` before building the URL.

### H-018 WARN: docs recommend an unverified pipe into sh, and describe tags as immutable

- Claim: VENDORING.md's first one-liner pipes the script from main into sh. The release body (release.yml:78) repeats a tag-pinned pipe into sh. Both are unverified. The text at :34-36 says a tag "names an immutable commit ... cannot change under you", but the doc itself says at :11-12 that GitHub builds the archive on demand, and git tags can be moved or deleted unless protected. The doc also gives no hash to check against.
- Lines: VENDORING.md:11-12, :23-26, :34-38; vendor.sh:9-18 (its own header makes the same claim as the doc, saying the URL "points at an immutable commit"); release.yml:78.
- Scenario: A reader who follows the first example runs whatever is on main at that moment. A reader who follows the release-body command runs the script from a tag, but a moved tag changes it with no record. Reasoned from the lines.
- Falsifier: The first documented command pins a tag and a digest. It pins main, so the falsifier fails for the current text, and that is the discriminating result. Harness-reproducible only in the sense that the text can be checked with grep.
- Fix shape: Replace the main example with a tag plus a checksum verify step. Remove the "immutable" claim, or state it only when tags are protected in repository settings. Make the release-body command match the checked form.

### H-019 WARN: the release job runs repo code with a write token that is left in the git config

- Claim: release.yml sets `contents: write` for the whole workflow, and the only job, `release`, runs `make` and `make run-tests` in the same job as the publish step. actions/checkout defaults to persisting the token in .git/config, so the build can read the write token. The job is reachable from a tag push or from workflow_dispatch. Neither is reachable from a fork pull request.
- Lines: .github/workflows/release.yml:17-18 (permissions), :21-23 (single job), :26 (checkout, no persist-credentials), :45-48 (make), :60-end (gh release create with GH_TOKEN).
- Scenario: Preconditions: someone with push access tags a commit whose Makefile or test code does something unexpected, or a build step is compromised. Result: the build step can read the write token and create a release or move a tag. This is limited, because a tag push already needs write access. The exposure is still wider than the one step that needs it. Reasoned from the lines, using the documented default of actions/checkout.
- Falsifier: release.yml splits the build into a read-only job and a publish job with `needs: build` that holds `contents: write`, and checkout uses `persist-credentials: false`. The current file has one job and no persist-credentials setting, so the falsifier fails for the current text.
- Fix shape: Two jobs. `build` has `contents: read` and runs make and tests. `publish` has `needs: build`, `contents: write`, and only downloads the artifacts it needs. Set `persist-credentials: false` on every checkout.

### H-020 WARN: the DOS toolchain download is unverified and its cache key is a tag name

- Claim: The dos job downloads a roughly 150 MB snapshot and extracts it with no checksum. The cache key is `open-watcom-${OW_RELEASE}`, a tag-like name that can be reused. A poisoned download is then cached and reused.
- Lines: .github/workflows/ci.yml:20 (OW_RELEASE), :244 (cache), :247 (key), :250 (install only on miss), :254-255 (curl | tar -xJ, no digest).
- Scenario: Preconditions: the upstream release asset is replaced or the upstream repository is compromised. Result: the CI runner unpacks the replacement, and the cache stores it under the same key. The DOS build then runs the replaced compiler. Reasoned from the lines. Limited to CI and to the DOS target.
- Falsifier: The install step runs `sha256sum -c` against a pinned digest before tar. The current step does not.
- Fix shape: Pin a sha256 for ow-snapshot.tar.xz in the workflow and verify it before extraction. Include the digest in the cache key.

### H-021 WARN: no SECURITY file and no disclosure route

- Claim: The repository has no SECURITY file, no CONTRIBUTING file, and no text describing how to report a vulnerability. A researcher who finds a parser bug has no private channel and no documented contact.
- Lines: no match for `*security*` outside .git, _build, _out. README.md and the markdown files contain no reporting text.
- Scenario: A researcher finds a memory-safety or credential bug in one of the parsers above. The only visible route is a public issue. Reasoned from the file listing.
- Falsifier: A SECURITY.md exists at the root and names a private channel, such as GitHub private vulnerability reporting or a mailbox the owner reads. The current tree has none.
- Fix shape: Add SECURITY.md with the supported versions, a private reporting route (enable GitHub private vulnerability reporting and link it), and a response window. Link it from the README.

### H-022 WARN: the example login client sends the local OS login name by default

- Claim: auth_client takes its default account name from $USER and sends it in MSG_HELLO to whichever server it connects to. The library's own beacon design refuses to broadcast a login name (nc_beacon.h, comment after the struct), so the example contradicts the library's stated privacy line.
- Lines: examples/auth/auth_client.c:516 (getenv("USER")), :520 (default to "player" only when USER is unset); nc_auth.c:79-92 (MSG_HELLO carries the name). The session is encrypted, so a passive observer does not see it, but the server does.
- Scenario: A user runs the example without --user. Their OS login is shown to every server they connect to. Reasoned from the lines.
- Falsifier: Without --user the MSG_HELLO name is "player". The current code sends $USER when it is set, so a "player" result discriminates.
- Fix shape: Default to a fixed name, or require --user, or prompt. Mention in the example's usage text that the name is sent to the server.

### H-023 NOTE: NUL bytes inside a wire string split it into several records

- Claim: unpack copies a length-prefixed string into the arena without refusing embedded NUL bytes. next_str and value_of then treat an embedded NUL as a record boundary. A value of "x\0n=admin" becomes two records. No bounds are exceeded (each step stays within the record), so this is a parse differential rather than a memory error.
- Lines: auth/nc_auth_ia.c:264-272 (unpack, no NUL check), :216-229 (arena_str writes its own terminator), :279-283 (next_str uses strlen), :374-384 and :461-511 (record counting and parsing), :620-641 (value_of).
- Scenario: A client's answer value contains "x\0n=role\0v=yes". The server's value_of for "role" returns "yes". A client can already send "n=role" records directly, so this does not grant anything new. It makes the record view depend on the terminator. Reasoned from the lines.
- Falsifier: unpack returns NC_AUTH_ERR for a record containing 0x00. The current code does not check, so a successful unpack of such a record discriminates. Harness-reproducible with nc_auth_ia.c and a crafted submit message.
- Fix shape: Reject 0x00 inside unpack records (memchr check before arena_str). Apply the same rule to decode_form input.

### H-024 NOTE: MSG_OK is accepted at any length

- Claim: The client accepts MSG_OK regardless of its length. The other fixed-size messages (METHODS, FAIL) check `len == 2`. The inconsistency is harmless for memory safety.
- Lines: auth/nc_auth.c:225-227 (no length check), :204-206 and :229-231 (length checks on the other messages).
- Scenario: A malformed or future server sends MSG_OK with trailing bytes and the client accepts it. Reasoned from the lines.
- Falsifier: client_feed returns NC_AUTH_ERR for MSG_OK with len != 1. The current code returns OK, so acceptance of a 9-byte MSG_OK discriminates. Harness-reproducible.
- Fix shape: Require `len == 1` for MSG_OK, or document that trailing bytes are reserved.

### H-025 NOTE: nc_reach_session trusts nc_addr.len

- Claim: nc_reach_session uses `lo->len` and `hi->len` as byte counts into `a[NC_ADDR_MAX]` without checking them against NC_ADDR_MAX (20). A caller that fills an nc_addr from a rendezvous message with a length above 20 causes an out-of-bounds read in fnv64 and memcmp. None of the five files in scope fills nc_addr from wire bytes, so this is reachable only through application code. This was not checked in the rest of the tree.
- Lines: reach/nc_reach.c:19-25 (addr_cmp memcmp), :51-55 (length checks are only zero), :70-73 (fnv64 over lo->len), src/nc_addr.h:23-28.
- Scenario: An application parses a rendezvous reply into nc_addr with len = 200 and calls nc_reach_session. The hash reads 180 bytes past the array. Reasoned from the lines.
- Falsifier: nc_reach_session returns NC_REACH_ERR when `peer->len > NC_ADDR_MAX` or `me->len > NC_ADDR_MAX`. The current code does not check, so a call with len 200 that reads past the array discriminates under ASan. Harness-reproducible.
- Fix shape: Add `|| me->len > NC_ADDR_MAX || peer->len > NC_ADDR_MAX` to the checks at :51-52.

### H-026 NOTE: beacon build silently drops a name of 65 bytes or more

- Claim: nc_beacon_build computes `n = bounded_len(name, 65)`. A name that fills the whole 65-byte field has n = 65, fails the `n <= 64` test, and is omitted with no error. The build still returns success. The header says the build returns NC_BEACON_ERR when a value does not fit, which is not what happens for names.
- Lines: discovery/nc_beacon.c:108-110 (name), :112-115 (contact has the same shape), discovery/nc_beacon.h build comment.
- Scenario: An application sets a 64-character name in the 65-byte field and nothing is wrong. A 65-character name with no NUL in the field is dropped silently. Reasoned from the lines.
- Falsifier: nc_beacon_build returns NC_BEACON_ERR for a full 65-byte name. The current code returns a length. Harness-reproducible with nc_beacon.c alone.
- Fix shape: Truncate to 64 explicitly, or return NC_BEACON_ERR when the source is longer than the cap, and document the choice.

### H-027 NOTE: the beacon demo prints peer-supplied names to the terminal raw

- Claim: beacon_demo prints `b->name` with `%s`. The parser accepts any byte in the name (nc_beacon.c:171-172 copies raw bytes). A server on the LAN can therefore put terminal control sequences into the demo's output.
- Lines: examples/discovery/beacon_demo.c:339-340; discovery/nc_beacon.c:137-146, :171-172.
- Scenario: A hostile announcement with an escape sequence in the name changes the browsing terminal's title or clears lines. Reasoned from the lines. Example code, not the library.
- Falsifier: The demo filters name bytes to printable ASCII before printing. The current code prints raw.
- Fix shape: Filter control bytes in the demo before printing, or in nc_beacon_parse reject names with bytes below 0x20 and 0x7f.

### H-028 NOTE: the room code is a reversible encoding of the public address

- Claim: The room code is the public IPv4 and port packed into 48 bits, with a 12-bit check. There is no key, so anyone who has the code learns the host's public address. The check is for typos only (the header says so), and anyone can forge a valid code. This is a privacy property of the design that should be stated where users see it.
- Lines: nat/nc_nat.c:172-193 (encode, no key), :212-233 (decode), :157 (alphabet), nat/nc_nat.h:124-126.
- Scenario: A player shares a room code in public. Everyone who sees it learns the host's public IP and port. Reasoned from the lines.
- Falsifier: The code needs a key or secret to decode. The current code does not.
- Fix shape: Document in the header and in user-facing docs that a room code discloses the public address. If that is unacceptable, add a secret or a rendezvous indirection, but that is a design change.

### H-029 NOTE: beacon instance and identity key are stable identifiers on the broadcast domain

- Claim: Every announcement carries the same instance value for the process lifetime and the same identity key. Anyone on the LAN can link announcements across sessions, and the UDP source address reveals the LAN address of the announcing host. The packet body carries no hostname, username, or MAC, which is correct. The demo sets instance from getpid(), which is low-entropy and reveals process numbering, against the header's "random number" statement.
- Lines: discovery/nc_beacon.h:95 (instance: random at startup), :98 (identity key); examples/discovery/beacon_demo.c:280 (getpid), :224-236 (fill_beacon).
- Scenario: A LAN observer sees the same instance and key every few seconds and can track a server across restarts only if the key persists (it does, in known_hosts). Reasoned from the lines.
- Falsifier: The instance value changes on each restart and is not derived from the PID. The demo's getpid use makes the current value a PID, so a random-looking value discriminates.
- Fix shape: Generate instance from the OS RNG in the demo, and document that the key and source address are visible to LAN listeners.

### H-030 NOTE: keystore ignores write and close results

- Claim: Writes to the known_hosts, passwd, and key files use fprintf and fclose without checking the result. A short write on a full disk produces a truncated file while the function returns KS_OK.
- Lines: auth/keystore.c:228-229 (known_host_add), :256-257 (host_key), :373-374 (passwd_add), :402-432 and :432 (keyfile_generate).
- Scenario: The disk fills during ks_keyfile_generate. The file is truncated and the call returns KS_OK. The user finds the key unloadable later. Reasoned from the lines.
- Falsifier: A write error makes the function return KS_ERR. The current code does not check, so the function returns KS_OK. Harness-reproducible with a read-only or full file system.
- Fix shape: Check fprintf and fclose results and return KS_ERR on failure. For key files, write to a temp name and rename after a successful fsync.

### H-031 NOTE: secret key hex copies are not wiped

- Claim: The secret key is wiped as binary but its hex form stays in stack buffers: `char hex[161]` in keyfile_generate, `char hex[KS_LINE]` in ks_host_key, and `sk_hex` in keyfile_scan and keyfile_load.
- Lines: auth/keystore.c:240-255, :388, :428-429, :446-472, :493.
- Scenario: The stack keeps a readable copy of a secret after the call returns. Reasoned from the lines.
- Falsifier: crypto_wipe is applied to each hex buffer before return. The current code wipes only the binary buffers.
- Fix shape: Wipe the hex buffers with crypto_wipe before return.

### H-032 NOTE: the attempt cap is per connection

- Claim: NC_AUTH_MAX_TRIES (6) applies to one nc_auth instance. Nothing in the library limits attempts across connections from one peer or against one account. Rate limiting is left to the application, and the header does not say so.
- Lines: auth/nc_auth.h:79, :319; auth/nc_auth.c:263-272.
- Scenario: An attacker reconnects after every six attempts. Reasoned from the lines.
- Falsifier: The library tracks failures across connections or exposes a hook that must be called. The current code exposes neither.
- Fix shape: Document that rate limiting is required. Optionally add a per-account failure hook or backoff.

### H-033 NOTE: action pinning is mixed

- Claim: Most actions are pinned to a major tag (checkout@v6, cache@v6, upload-artifact@v4 and @v6, upload-pages-artifact@v3, deploy-pages@v4). The emsdk action is pinned to a commit SHA with a version comment. Mutable tags can be moved by the action's maintainer.
- Lines: ci.yml:30, 55, 78, 99, 122, 136, 207, 238, 244, 277, 288; ci.yml:290 (SHA); pages.yml:43, 62, 78; release.yml:26.
- Scenario: A compromised action maintainer changes a tag. Reasoned from the lines.
- Falsifier: Every third-party action is pinned to a full SHA. The current files mix tags and SHAs.
- Fix shape: Pin all third-party actions to full SHAs with a version comment, and let Dependabot update them.

### H-034 NOTE: pages.yml grants write permissions to the build job

- Claim: pages: write and id-token: write are set at workflow level. The build job, which runs on push and on pull_request, inherits them. Only deploy needs them.
- Lines: .github/workflows/pages.yml:23-26; :35-64 (build); :66-78 (deploy); :19 (pull_request trigger).
- Scenario: Code in a same-repository pull request runs in build with an OIDC token available. Reasoned from the lines. Mitigated because the deploy step is gated on a tag.
- Falsifier: The permissions block is in deploy only. The current file sets them at workflow level.
- Fix shape: Set `permissions: contents: read` at workflow level and add the two write permissions to the deploy job.

### H-035 NOTE: vendored third-party code has no digest on record

- Claim: Monocypher 4.0.2 and modular-make 1.8.5 are vendored with "Local changes: none". No digest is recorded, so a later change to these files cannot be detected by the repository.
- Lines: VENDORING.md:145-158, :182-189; third_party/ and GNUmakefile.
- Scenario: A local edit to monocypher.c goes unnoticed. Reasoned from the lines.
- Falsifier: A digest file for these vendored sources exists and CI compares it. The current tree has none.
- Fix shape: Record sha256 of each vendored file in VENDORING.md and check it in CI.

### H-036 NOTE: keystore kdf "none" does not check pk against sk

- Claim: keyfile_load returns the pk from the file and the sk from the file without checking that pk derives from sk. A mismatched file loads successfully. The server rejects the signature later, so this is a consistency problem rather than an attack.
- Lines: auth/keystore.c:501-502; the same gap exists for kdf argon2id after decryption.
- Scenario: A user edits the pk line. Load succeeds and the login fails later with an unexplained signature error. Reasoned from the lines.
- Falsifier: keyfile_load returns an error when crypto_eddsa_key_pair(pk', sk) does not produce the stored pk. The current code does not check.
- Fix shape: Derive pk from sk after loading and compare, or drop the stored pk.

### H-037 OPP: add fuzz targets for the auxiliary parsers

- Claim: CI fuzzes only netchan_feed (and tests/ also has fuzz_server_admit.c, which CI does not run). The beacon, STUN, reach, and auth decoders and the keystore parsers have no fuzz target. These are the parsers that read the most untrusted bytes in this surface.
- Lines: .github/workflows/ci.yml:94-130; tests/fuzz_netchan_feed.c, tests/fuzz_server_admit.c.
- Scenario: Not a defect. A regression in any of these parsers would go unnoticed by CI. Reasoned from the file list.
- Falsifier: A fuzz target for one of these parsers exists in tests/ and is built in ci.yml. The current tree has none.
- Fix shape: One fuzz target each for nc_beacon_parse, nc_stun_parse_response, nc_reach_parse, nc_auth_feed (with a server and a client), and decode_form via nc_auth_feed. Run them in the existing fuzz job with the same corpus pattern.

## What holds

- Discovery beacon: the length cap of 512 is checked before any read (nc_beacon.c:62). The magic and kind are checked (:64-69). Every length-prefixed read is bounded by the packet end through ms_read_bytes (microser.h:237-251). Name and contact are capped at 64 bytes with an explicit NUL (:137-146). The identity key must be exactly 32 bytes (:180). The probe packet carries only the game id, and the header states that account names and patch levels are excluded on purpose.
- STUN and room code: the 20-byte minimum, type, cookie, and transaction id are checked (nat/nc_nat.c:110-117). The attribute walk clamps to the received length (:121-122, :128) and advances with the bounded padding (:140). The XOR path is correct for IPv4 (:87-90). The room code decoder stops at the 13th symbol (:225-226) and fits 60 bits in a uint64.
- Hole-punch packet: the packet length is checked before the token comparison, and the token is compared inside the 16-byte packet (reach/nc_reach.c:112-125). The header says the token is a demultiplexer, not a trust check.
- Login state machine: every fixed-size message checks its length (nc_auth.c:204-206, :229-231, :316, :343-345, :299-300). Password and user name caps are enforced on both sides (:187-191, :298-300, :343-345). The bulk-message cap of 2000 is distinct from the 256-byte control cap (:380-382). A password check always runs the KDF, so unknown accounts are not faster (keystore.c:341-346). Signatures are bound to the session id (nc_auth.c:325-326).
- Interactive auth parsers: unpack and arena writes are bounds checked (nc_auth_ia.c:221, :245, :264-269). The form field count is capped at 24 (:452-453) and options at 16 (:499). The client refuses a second form while one is pending (:886-887). The server validates the method (:1094-1095) and wipes answers after submit (:1127-1128). Record stepping stays inside the arena because each record is NUL-terminated by arena_str. I found no out-of-bounds read or write in the decode paths. The uint8 casts of nfields and nerrors (:514-516) cannot truncate in practice, because nf is capped at 24 and the 2000-byte message limits the error count to about 250.
- Framer: a zero length is rejected (:1219-1220), pushes are bounded by capacity (:1203), and the conversation ends when a message does not fit, as documented (nc_auth.h:631-633).
- Key store: stretch is used for every password check, so unknown names are not faster (keystore.c:341-346). Files are created with mode 0600 (:140-152). Hex lengths are exact (:113). Entropy comes from the OS (:49-87). Reads use bounded fgets and sscanf widths (:197-200, :275-278).
- CI permissions: ci.yml sets `permissions: contents: read` at top level (:10-11), references no secrets, and the fuzz and sanitizer jobs run on pull_request with no write scope.
- Release notes are written to a file and not interpolated into a shell command (release.yml comment before "Create the release").
- Pages deploy is gated on a version tag (pages.yml:69), and pull requests build without deploying.
- Telemetry and logging: no telemetry, analytics, or outbound calls exist in the library sources in scope. No library code logs peer addresses or names. The beacon omits hostname, username, MAC, and patch level.
- Beacon field design: the account name is excluded on purpose (nc_beacon.h, comment after the struct), and the identity key is documented as an identifier rather than a credential.
- vendor.sh shell safety: quoting is consistent, the --force removal only deletes paths from the static layer map (:212-219), and the script passes `sh -n` and `dash -n` in CI (ci.yml:158-160).

## Reproduction classification

Harness-reproducible (compile the file with libc and the named dependencies, feed crafted bytes or call the function): H-013 (keystore.c with monocypher.c and malloc wrap), H-014 (keystore.c in a temp directory), H-015 (nc_auth.c and nc_auth_ia.c with stub callbacks), H-016 (keystore.c in a temp directory, stat the mode), H-023 (nc_auth_ia.c with a crafted answer), H-024 (nc_auth.c with a 9-byte MSG_OK), H-025 (nc_reach.c under ASan with len 200), H-026 (nc_beacon.c alone), H-030 (keystore.c on a full file system), H-017 (vendor.sh run against a file:// mirror with an altered tarball; a shell harness, not Python).

Reasoned-only (CI, supply, privacy, or docs checks, not harnesses): H-018, H-019, H-020, H-021, H-022, H-027, H-028, H-029, H-031, H-032, H-033, H-034, H-035, H-036, H-037. For H-018, H-019, H-020, H-033, and H-034, a check is a grep or a workflow-file review, and the falsifiers above name the exact text that would change the verdict.

Nothing in this file was run. Every scenario is from the lines cited.

## ROUND 5 (fixes), commits aa0f08e, 8c73f5d, 39ee3cc

The seven open supply-chain rows (ledger H-043..H-046, H-059..H-061; this file's
H-017..H-020, H-033..H-035) are fixed. The reasoned-only grep and workflow checks
are now runnable, bundled in HARDEN/harness/h_supply.sh (build and run line in
HARDEN/harness/README.md). Each check was confirmed discriminating by restoring
the pre-fix version of its file, or removing third_party/SHA256SUMS, and seeing
the matching FAIL appear.

### What changed

- H-043 (vendor.sh integrity): a release attaches a self-built source tarball
  and its .sha256. vendor.sh fetches the asset and the checksum, verifies the
  digest before unpacking, and dies on a mismatch or a missing checksum rather
  than falling back to an unverified download. The digest is recorded in the
  generated VENDORED.md. An owner decision: a hashed asset, not a signature, and
  not the GitHub on-demand archive, whose bytes are not stable over time.
- H-044 (docs): VENDORING.md, the vendor.sh header, and the release notes drop
  the curl-into-sh pipe for fetch-read-run, and the "immutable commit" claim is
  replaced with the truth that a tag is stable only until the maintainer moves
  it, and that vendor.sh verifies the tarball regardless.
- H-045 (release token): release.yml splits into a read-only build job that
  compiles, tests, and produces the asset and notes, and a publish job that
  holds contents:write, runs no repository code (no checkout), and only attaches
  the artifact. Every checkout sets persist-credentials: false.
- H-046 (toolchain): the Open Watcom snapshot is downloaded to a file and
  checked against a pinned sha256 before extraction, with the digest folded into
  the cache key. The digest came from the release asset's recorded sha256.
- H-059 (action pinning): every third-party action across ci.yml, release.yml,
  and pages.yml is pinned to a full commit SHA with a version comment, and a new
  .github/dependabot.yml keeps the pins current. upload-artifact, which was used
  at two majors, is unified.
- H-060 (Pages scopes): pages.yml drops to contents:read at the workflow level
  and grants pages:write and id-token:write only to the deploy job, so the
  pull-request-triggered build never holds a deploy token.
- H-061 (vendored digests): third_party/SHA256SUMS records the sha256 of the
  vendored monocypher sources and the modular-make GNUmakefile; make
  check-vendored runs sha256sum -c and is wired into the CI lint job.

### Not covered

- The release and pages workflows are not triggered here; their correctness on a
  real tag is by inspection plus the structural falsifiers in h_supply.sh. No tag
  was pushed and no release cut.
- Signing (minisign or an SSH signature over the tag) was deliberately not added.
  It can layer onto the published asset later without changing vendor.sh's fetch
  path.
