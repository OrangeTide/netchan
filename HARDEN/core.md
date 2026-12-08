# HARDEN round: core wire parser (netchan_feed path)

## HEADER

- Surface: core wire parser. Every byte from `netchan_feed` down to the frame handlers, plus the packet builders that the parser's state feeds, and the peek helpers the server layer calls before allocation.
- Commit: 200c143 (branch main).
- Files in scope: `src/netchan.c` (2226 lines), `src/netchan.h`, `src/nc_addr.h`. All read in full.
- Documents read only to check stated contracts: `README.md`, `docs/content/protocol-reference/index.md` (reliability, fragmentation, message size), `docs/content/protocol/index.md` (ACK meaning), `docs/content/architecture/index.md` (where authentication lives).
- Method: read-only. Claims are reasoned from the lines. No harness was built or run, to keep the one-file rule. Each JUDGED item says which harness check would reproduce it.
- Nothing in the repo was edited.

Line references are `src/netchan.c` unless a file is named.

## OBSERVED

### Packet header and dispatch

- `netchan_feed` rejects `len < 5` with `NETCHAN_ERR_PROTO` (1667).
- Flag bit `0x01` (`NC_PKT_FLAG_INIT`) selects a 5-byte header. Any other packet needs `len >= 7` (1672-1677).
- For non-INIT packets, `conn_id` (bytes 1..4, `rd32`) must equal `c->local_id` (1680-1681). A fresh object has `local_id == 0` from `conn_init` memset (1431-1437), so `conn_id == 0` passes this check for an object that has not connected.
- `parse_frames` (1277-1339) loops on `pos < len`. `0x00` is skipped one byte at a time (1285-1288). An unknown type byte returns `NETCHAN_ERR_PROTO` (1332-1333). Every handler returns a consumed length of at least 1 or a negative error, and `pos` advances by that length (1335-1336). A handler error stops the loop; earlier frames in the same datagram have already been applied.
- Frame type numbers: INIT 0x01, ACCEPT 0x02, REDIRECT 0x03, DISCONNECT 0x04, PING 0x05, PONG 0x06, CHANNEL_OPEN 0x07, CHANNEL_CLOSE 0x08, DATA 0x09, ACK 0x0A, WINDOW_UPDATE 0x0B, PATH_CHALLENGE 0x0C, PATH_RESPONSE 0x0D, CONNECT_COOKIE 0x0E (constants at lines 32-46).
- `feed` sets `c->last_recv_ms` and `c->pkts_recv` (1701-1702) before calling `parse_frames` (1703). Both counters advance even when the datagram is rejected by a frame handler.

### Per-handler length checks

| Handler | Fixed check | Variable check | Lines |
|---|---|---|---|
| INIT | `len < 7` | `len < 7 + p[6]` | 804, 811-812 |
| CONNECT_COOKIE | `len < 2` | `len < 2 + p[1]`; `clen <= 32` before memcpy/memcmp | 840-844 |
| ACCEPT | `len < 10`; rejected on server | none | 861-862 |
| REDIRECT | `len < 12` | type 4 needs `len >= 12`; type 6 needs `len >= 24`; other types PROTO | 887, 894-917 |
| DISCONNECT | `len < 3` | none | 923 |
| PING / PONG | `len < 5` | none | 954, 965 |
| PATH_CHALLENGE / RESPONSE | `len < 9` | none | 979, 990 |
| CHANNEL_OPEN | `len < 5` | `len < 5 + p[4]` | 1013, 1018 |
| CHANNEL_CLOSE | `len < 4` | none | 1055 |
| DATA | `len < 8` | `len < 8 + rd16(p+4)` (data_len up to 65535) | 1073, 1079 |
| ACK | `len < 4` | none | 1221 |
| WINDOW_UPDATE | `len < 6` | none | 1258 |

- REDIRECT copies a fixed 4 or 16 byte address and a 2 byte port into `a.a` (898-910). `a.len` is 7 or 19, and `NC_ADDR_MAX` is 20 (nc_addr.h:23).
- `validate_migration` (1345-1364) bounds each read: DATA needs `pos + 4 <= len`, ACK needs `pos + 2 <= len`. It examines only the first frame (`break` at 1361).

### Channel indexing and role/state gating

- `chan_id` is `uint8_t` everywhere it comes from the wire (1014, 1056, 1074, 1222, 1259, 1352, 1357). `c->channels` is `NC_MAX_CHANNELS` = 256 entries (337, 50), so every uint8 index is in range.
- CHANNEL_OPEN has no state check and no role check (1005-1047). An existing id gets a CHANNEL_CLOSE reply with error 1 (1020-1023).
- CHANNEL_OPEN stores `type` (1016) and `dir` (1017) with no range check. `local_role = (dir == NETCHAN_DIR_SEND) ? 1 : 0` (1026), so any `dir` other than 0 gives local role 0 (sender). Any `type` other than `NETCHAN_UNRELIABLE` is handled on the reliable path (1085, 1129).
- CHANNEL_CLOSE has no role check (1057-1060). It sets `ch->state = 3` and pushes an event. It does not free the channel.
- DATA requires `ch->role == 1` (1083). ACK requires `ch->role == 0` (1226). WINDOW_UPDATE sets `send_window` only when `role == 0` (1265-1266), and moves state 0 to 1 (1267-1268).
- Channel pool: holds `max_chan` entries (default 16, `NC_MAX_CHAN` at line 63). `chan_new` scans `max_chan` slots and returns NULL when full (650-663).

### Reliable receive and sequence arithmetic

- `recv_seq` is `uint16_t` (267). Unfragmented in-order DATA (seq == recv_seq, 1131-1135): calls `chan_recv_enqueue` and ignores its return (1132), calls `ev_push` (1133), then `recv_seq++` unconditionally (1134), then `chan_deliver_reordered` (1135).
- `chan_deliver_reordered` (731-746) also ignores the return of `chan_recv_enqueue` (739) and advances `recv_seq` unconditionally (744).
- `chan_recv_enqueue` (709-729) returns: `NETCHAN_ERR` when the ring is full (`next == rq_head`, 715-716, so 63 usable of `NC_RECV_QUEUE` 64, 54); `NETCHAN_ERR_TOOBIG` when `len > max_msg` (717-718); `NETCHAN_ERR_NOMEM` when the pool is empty (719-721). The in-order path does not check `data_len <= max_msg` before this call. The reorder path does (1140).
- Out-of-order window: `int16_t diff = (int16_t)(seq - recv_seq)` (1137). Accept if `0 < diff < 64` (1138). Slot `seq % 64` (1139). Because 64 divides 65536, the slot index is consistent across the 16-bit wrap. A slot already `valid` is not replaced (1140). The reorder store requires `data_len <= max_msg` (1140) and a pool buffer (1141-1142).
- Duplicate or old seq (`diff <= 0`) is dropped without storage and still sets `need_ack` (1209).
- ACK value: `ch->ack_seq = ch->recv_seq > 0 ? ch->recv_seq - 1 : 0` (1210). When `recv_seq == 0` (after 65536 in-order deliveries), the value is 0, which names seq 0.
- `chan_deliver_reordered` drains consecutive valid slots with `r->seq == recv_seq` (735-745).

### Event and control rings

- `ev_push` returns without writing when the ring is full (461-471, `next == c->ev_head` at 465). `NC_EVENT_QUEUE` is 16 (51), so 15 entries are usable. The return type is void, so the caller cannot see the drop.
- `ev_push_redirect` has the same drop (473-485). `redirect_seen` is set to 1 after the call whether or not the event was queued (900-903, 911-913).
- `ctrl_reserve` returns NULL when `ctrl_len + n > NC_CTRL_BUF_SIZE` (491-501, size 1024 at 52). Every `ctrl_*` writer returns silently on NULL (for example 553-556, 580-583, 605-610).

### Fragment reassembly

- `max_frag_payload = cfg.mtu - NC_HDR_FULL_SIZE - 8` = `cfg.mtu - 15` (626-631). `cfg.mtu` is `unsigned` and is copied with no validation by `netchan_config` (1535-1539). Default 1200 gives 1185 (68, 630).
- `NC_MAX_FRAGS` = 32 (57). `frag_alloc` rejects `total > 32` (766-767). `bitmask` is `uint32_t` (244).
- `frag_idx < f->total` is evaluated before `1u << frag_idx` (1093, 1157, short-circuit `&&`), so the shift stays below 32.
- `NC_FRAG_SLOTS` = 4 per channel (56, 274). `frag_find` matches on seq only (753-761). `frag_alloc` takes the first inactive slot and one pool buffer (768-781), returns NULL when the pool is empty (772-773), and returns NULL when no slot is free (782).
- Per-fragment bound: `off = (size_t)frag_idx * max_frag_payload(c)` (1094, 1158). Guard `off + data_len <= c->max_msg` (1095, 1159). Write `pool_ptr + off` with `data_len` bytes (1096, 1160). `offsets[frag_idx] = data_len` (1097, 1161). Nothing in the handler requires a non-last fragment to have `data_len == max_frag_payload`.
- Unreliable completion (1100-1114): compaction loop at 1105-1110. `memmove(base + pos, base + i * fp, f->offsets[i])` at 1107-1108, executed when `pos != i * fp`. `pos += f->offsets[i]` (1109). There is no check that `pos + offsets[i] <= max_msg` before the memmove. `chan_recv_enqueue(ch, base, pos)` (1111) checks `pos > max_msg` only after the memmove has run.
- Reliable completion (1164-1197): same compaction at 1169-1173, memmove at 1171. Store to reorder checks `pos <= c->max_msg` (1184) after the memmove. In-order delivery calls `chan_recv_enqueue(ch, base, pos)` (1176), which checks length after the memmove.
- Frag slots and their pool buffers are released only on completion (`frag_free` at 1113 and 1196) or on `chan_free` (698-701). There is no timestamp, timeout, or reaper for partial reassembly. `netchan_service` (1901-2048) contains no fragment code.
- The `NETCHAN_NO_REASSEMBLY` build (273-275, 752-792 excluded, 1117-1123 and 1200-1206 substitute a drop and `c->frags_dropped++`) compiles out every reassembly write and compaction.

### Reorder buffer and pool

- Per channel: `reorder[NC_REORDER_SLOTS]` = 64 (55, 272). Each valid slot holds one pool buffer (1145, 1189).
- Message-buffer pool: `pool_bufs` (default `NC_POOL_BUFS` = 64, defined at line 65), `max_msg` (default `NC_MAX_MSG` = 2048, line 64), `max_chan` (default `NC_MAX_CHAN` = 16, line 63). Stored per connection (346-348).
- `pool_free` is a stack of `int` indices (359), with `pool_free_top` (360). `pool_init` fills `0..pool_bufs-1` (428-433). `pool_get` pops or returns `NC_NOBUF` when `top == 0` (435-441). `pool_put` ignores `NC_NOBUF` and does not check for duplicates (443-449). `pool_ptr` returns `pool_store + idx * max_msg` with no bound check (451-455).
- The first `pool_get` after init returns index `pool_bufs - 1` (stack top), so the first message buffer is the last one in `pool_store`.
- Pool users: outgoing (`netchan_chan_write`, 2139), receive queue (`chan_recv_enqueue`, 719), reorder (1141, 1185), fragment assembly (771), reorder drain and free (741), ACK clear (1237), unreliable send clear (1882), `netchan_chan_read` (2178).
- Each reviewed path that puts an index sets the owning slot to `NC_NOBUF` afterwards (chan_free 691-701; deliver 741-742; ack 1237-1238; send 1882-1883; read 2178-2179).
- `chan_free` (684-707) puts every buffer for all 4 frag slots, all reorder slots, all receive slots, and all active outgoing slots. Inactive slots hold `NC_NOBUF`, reset by `chan_reset_bufs` (635-648).

### Layout and allocation

- `nc_compute_layout` (383-407): `off = sizeof(struct netchan_conn)`, aligned to `_Alignof(struct netchan_chan)` (392). Channel pool: `max_chan * sizeof(struct netchan_chan)` (394). Then align to `_Alignof(int)` (396), `pool_bufs * sizeof(int)` (398). `chan_used` gets `max_chan` bytes (401). `pool_store` gets `pool_bufs * max_msg` bytes (404). Every product is `size_t` with no overflow check.
- `conn_bind_pools` (409-420) recomputes the same layout from `c->max_chan`, `c->pool_bufs`, `c->max_msg`.
- `netchan_open_sized` (1450-1465): `sizing_resolve` (1415-1423) fills zero fields with defaults. Checks `pool_bufs > 0`, `max_chan > 0`, `max_msg > 0` (1458). Then `malloc(L.total)` (1461) and `conn_init` (1463). No overflow check on the product.
- netchan.h:146-150 says `netchan_open_sized` "Returns NULL on a bad sizing or on an allocation failure."
- `netchan_footprint` (1473-1484) applies the same three checks and returns `L.total`.
- `conn_init` (1430-1448): `memset(c, 0, L.total)` (1437), binds pools (1445), `pool_init` (1446), default cfg (1447). `netchan_reset` (1486-1493) reuses the stored sizing.
- `chan_new` (650-682): slot search over `max_chan` (657-663). Index `ch = &c->chan_pool[slot]` (665). `c->channels[id] = ch` (680). `chan_free` recovers the slot as `ch - c->chan_pool` (705).

### Outgoing, ACK, retransmit

- `netchan_chan_write` (2115-2164): `len == 0` returns 0 (2124). `len > max_msg` returns TOOBIG (2125). Window check only for RELIABLE (2128-2131). Queue full is `(out_tail + 1) % 64 == out_head` (2134-2136). `frag_total = (uint8_t)((len + fp - 1) / fp)` (2149) is cast to `uint8_t` before the `> NC_MAX_FRAGS` check (2151). `bytes_in_flight += len` only for RELIABLE (2158-2159).
- `process_ack` (1214-1249): iterates every active outgoing slot regardless of frame sent state. `diff = (int16_t)(o->seq - acked_seq)` (1233). `diff <= 0` retires the slot, does `bytes_in_flight -= o->len` (1235), `msgs_acked++`, `pool_put` (1237). It does not check `frag_sent` before retiring.
- `bytes_in_flight` is decremented for all channel types (1235) but incremented only for RELIABLE (2158-2159). On UNRELIABLE and STREAM the decrement underflows the `uint32_t`. Only RELIABLE reads the field (2128-2129).
- Retransmit (2014-2045): only RELIABLE channels (2016). `timeout = cfg.retransmit_ms << (attempts - 1)` (2024), `attempts` is `uint8_t` and reaches at most 5, so the shift is at most 4. Capped at `NC_MAX_RT_MS` 1000 (2025). At `attempts >= 5` the channel is marked dead (`state = 3`, CHAN_CLOSE event, 2029-2032).
- STREAM channels are never retransmitted (2016 excludes them). Their outgoing slots are cleared only by ACK.

### Connection state machine and timers

- Connect retry (1909-1933): CONNECTING and client only. Retries 5 times at 500 ms (74-75). Then CLOSED with DISCONNECTED (1921-1924).
- Redirect retry (1940-1961): REDIRECTING, reuses `connect_sent_ms` and `connect_attempts`. Then CLOSED with DISCONNECTED.
- Idle timeout (1964-1975): CONNECTED only, when `last_recv_ms > 0`.
- Keepalive PING (1978-1989): CONNECTED only.
- Path retry (1993-2011): CONNECTED only. Abandons the candidate at `path_attempts >= 4` (1999-2001) with `path_addr.len = 0`.
- ACCEPT (855-878): ignored when `state == CONNECTED` (872-873). Otherwise sets `remote_id`, state CONNECTED, and pushes CONNECTED (874-876). No check on prior state, so NEW, CONNECTING, CLOSED, and REDIRECTING all reach this code.
- DISCONNECT (920-947): CONNECTING or CONNECTED becomes CLOSED and pushes DISCONNECTED (934-939). CLOSING becomes CLOSED with no event (940-942). NEW, CLOSED, REDIRECTING: no change (943-944).
- REDIRECT (880-918): no role check (the ACCEPT handler at 862 has one), no state check.
- Accept and connect (1559-1585): `netchan_connect` sets `connect_sent_ms = c->now_ms`, `connect_attempts = 1`. `netchan_accept` requires server and CONNECTING (1579-1580).
- `netchan_redirect` (1587-1602): server and CONNECTED only (1591-1592). `to->len` must be 7 or 19 (1593). The family byte `to->a[0]` is not compared to `len` (caller data). The frame body is `len` bytes of `to->a` copied verbatim (546).

### Migration and path validation

- `netchan_feed` migration check (1683-1694): runs only when `from->len > 0`, `peer_addr.len > 0`, and `state == CONNECTED`, and `from` differs from `peer_addr`. Then `validate_migration` must return 1, which requires the first frame to be DATA or ACK on a channel that exists in `c->channels`. Then `path_challenge_begin` (1373-1384).
- `path_challenge_begin`: if the candidate equals `path_addr`, return (1376-1378). Otherwise replace `path_addr`, draw a fresh nonce (`nc_random_nonce`, 1380), set `path_pending = 1`, `path_attempts = 0`, `path_sent_ms = 0` (1379-1383).
- Frames are parsed and applied regardless of source address (1703). The challenge gates only `peer_addr` adoption.
- First-packet adoption (1697-1699): if `peer_addr.len == 0` and `from` is set, `peer_addr = *from`. This runs before any challenge exists and with no validation.
- PATH_CHALLENGE (976-985): copies the nonce from the frame (`p + 1`) into a PATH_RESPONSE queued on the control buffer (983). The control buffer is flushed to `c->peer_addr` (1893-1894 in `netchan_send_next`), not to the source of the challenge. Comment at 980-982 says the response goes to "the address the challenge came from."
- PATH_RESPONSE (987-1003): adopts only when `path_addr.len > 0` and the 8 bytes equal `path_nonce` (995-996). The source address of the response is not compared. On match: `peer_addr = path_addr` (997), `path_addr.len = 0` (998), `path_pending = 0`, `path_attempts = 0`.
- Challenge send (1745-1760): when `path_pending`, a packet of 16 bytes (`NC_HDR_FULL_SIZE + 1 + 8`) is built with `*to = path_addr`. Retries from `netchan_service` (1994-2011), `NC_PATH_RETRY_MS` 500 (77), `NC_PATH_RETRIES` 4 (78).

### Connection id and randomness

- `nc_random_id` (158-194): on POSIX, `fopen("/dev/urandom")`, `fread` 4 bytes (169-175). On Windows, `rand_s` (166). If the result is 0, the fallback is `nc_now_ms() * 2654435761u`, XORed with the low 32 bits and bits 16 to 47 of a stack address (185-190). A result of 0 becomes 1 (191-192).
- Connection id (`local_id`, `remote_id`) is a plain 32-bit value. It appears in the clear in every non-INIT header at bytes 1..4 (1670, 1749, 1797). No MAC or key is applied in this file. The comment at 147-157 says nothing is authenticated by the id.
- Path nonce: 8 bytes from two `nc_random_id` calls (201-211).
- `CONNECT_INIT` carries `local_id` in the clear (`ctrl_connect_init`, 512-522).

### Control send and packet build

- `netchan_send_next` (1726-1899): `c->now_ms = now_ms` (1737). Path challenge first (1745-1760). `buflen < hdr_size` returns 0 (1786-1787). `mtu = cfg.mtu`, clamped to `buflen` (1802-1803). `pos = hdr_size`.
- Control flush: `avail = mtu - pos` (1807). `n = min(ctrl_len, avail)` (1808). Unsigned subtraction: if `mtu < pos`, `avail` wraps.
- ACK and window flush (1819-1839): guarded by `pos + 6 <= mtu`.
- DATA pack (1842-1890): loop guard `pos + 9 <= mtu` (1842). `avail = mtu - pos - 8` (1854). `dlen = min(o->len - offset, frag_payload)` (1859-1860). `if (dlen > avail) break` (1861). `wr16(p + pos, (uint16_t)dlen)` (1866). `frag_total` written as `o->frag_total` (1868). Payload copy `pool_ptr(o->buf) + offset` (1869).
- `frag_sent` is `uint8_t` (223). `fi = o->frag_sent` (1857). Offsets `fi * frag_payload` (1858).
- `netchan_send_next` returns `pos` (1898) and sets `*to = c->peer_addr` (1893-1894).

### Peek helpers and cookie

- `netchan_peek_id` (1629-1635): `len < 5` returns 0. Otherwise `rd32(p + 1)`. A return of 0 is also a valid-looking id for an unconnected object.
- `netchan_peek_cookie` (1637-1654): `len < 5` returns ERR (1643). INIT flag required (1644). `len < 7` or `p[0] != CONNECT_INIT` returns ERR (1647). `clen = p[6]` (1648). `len < 7 + clen` returns ERR (1649). `clen > outmax` returns ERR (1650). `memcpy(out, p + 7, clen)` (1651-1652). Returns `clen` (1653). Does not check the version byte.
- `netchan_build_cookie_challenge` (1604-1623): `cookie_len > 32` returns ERR (1610). `buflen < 9 + cookie_len` returns ERR (1611). Writes header with `conn_id = client_id` and `pktnum = 0` (1615-1617), then CONNECT_COOKIE and length (1618-1621).

### Clock

- `c->now_ms` is set on each of `netchan_feed` (1665), `netchan_send_next` (1737), `netchan_service` (1906). `nc_ms_since` clamps a stamp ahead of `now_ms` to 0 (139-145).

### Config and sizing inputs

- `netchan_config` copies the whole `struct netchan_cfg` (1538). No range check on `mtu`, `chan_window`, `idle_timeout_ms`, or `retransmit_ms`.
- `netchan_sizing` fields are `int`, `size_t`, `int` (netchan.h:138-142). Zero means default. Negative `int` values are rejected by `> 0` checks (1458). Large values are not rejected.

## JUDGED

Findings are ordered by severity. IDs start at H-001 and are subject to renumbering by the keeper.

### H-001 (BLOCK): fragment compaction writes past the message buffer

- Claim: a peer sending a two-fragment message with fragment 0 at `data_len` 2048 and fragment 1 at `data_len` 863 makes the compaction `memmove` write 863 bytes at `pool_ptr(f->buf) + 2048`, which is past the end of a `max_msg` buffer.
- Lines: `src/netchan.c:1095`, `1096`, `1107-1108` (unreliable); `1159`, `1160`, `1171` (reliable); `1184` (checked too late); `717` (checked too late).
- Scenario: precondition: a CONNECTED session, a receiver channel (role 1) of any type, default sizing (max_msg 2048, mtu 1200, so fp = 1185). Peer sends datagram A: DATA, seq S, `frag_idx 0`, `frag_total 2`, `data_len 2048`, 2048 payload bytes. Check at 1095: `0 + 2048 <= 2048` passes. Peer sends datagram B: DATA, seq S, `frag_idx 1`, `frag_total 2`, `data_len 863`. Check at 1095: `1185 + 863 = 2048 <= 2048` passes. On B, `have == total`. Compaction: i=0, `pos == 0` so no move, `pos = 2048`. i=1, `pos (2048) != 1185`, so `memmove(base + 2048, base + 1185, 863)` writes bytes [2048, 2911) of the buffer. The buffer is `max_msg` = 2048 bytes. The write lands in whatever follows the buffer. For the first pool buffer handed out (index 63, the last one), that is past the end of `pool_store` and the connection allocation. The bytes written are attacker-chosen (they are fragment 1's payload). Result: attacker-controlled heap write of up to 863 bytes past the allocation. Reasoned from the lines. Reproducible with a harness that feeds the two datagrams over the real `netchan.c` and runs under ASan (the write is detectable as heap-buffer-overflow).
- Falsifier: after feeding datagrams A and B to a reliable receiver, the test passes only if no byte is written at or past `pool_ptr(b) + max_msg`, and the message is not delivered with length above 2048. The test is discriminating: current code produces a write at offset 2048 to 2910 (ASan reports `heap-buffer-overflow` in `memmove` at line 1171). A handler that checks `pos + offsets[i] <= max_msg` before the memmove, or that rejects a non-last fragment whose `data_len != max_frag_payload`, makes the test pass. The claim is falsified only by that passing result.
- Fix shape: before each memmove in both compaction loops, bound `pos + f->offsets[i]` by `max_msg` and drop the message on failure. Better: enforce that every non-last fragment has `data_len == max_frag_payload(c)` and that the last fragment's `data_len` is the remainder, which makes the sum of offsets equal to the message length and makes the bound a single check at completion. Also reject any fragment whose `off + data_len` exceeds `max_msg` before the write, which the current guard already does, so the new rule is the missing piece. NETCHAN_NO_REASSEMBLY builds do not contain this code path.

### H-002 (BLOCK): reliable in-order delivery acknowledges messages it did not store

- Claim: when `chan_recv_enqueue` fails (receive ring full, pool empty, or length over `max_msg`), the reliable receive path still advances `recv_seq` and sets the ACK to cover that sequence number, so the sender retires a message the receiver never kept.
- Lines: `src/netchan.c:1132` (return ignored), `1134` (`recv_seq++`), `1209-1210` (ACK set); `739` and `744` (same in `chan_deliver_reordered`); `715-721` (failure returns).
- Scenario: precondition: a CONNECTED session with a reliable receiver channel. The application does not call `netchan_chan_read` for a while. Peer sends 64 consecutive reliable single-fragment messages, seq 0 to 63, one per datagram, 1 byte each. Seqs 0 to 62 fill the 63 usable ring entries (715-716). Seq 63 fails `chan_recv_enqueue` with ERR (ring full). Line 1132 ignores it, 1134 advances `recv_seq` to 64, 1209-1210 set `ack_seq = 63`. The next `netchan_send_next` carries ACK(63). The sender's `process_ack` retires all outstanding messages up to and including seq 63 (1233-1240) and counts them acked. Seq 63 was never stored and is never redelivered. The same result occurs when the pool is empty (NOMEM) or a message exceeds `max_msg` (TOOBIG, which the in-order path does not pre-check). Reasoned from the lines. Reproducible with a harness that uses only wire bytes and `netchan_send_next` output.
- Falsifier: after feeding 64 in-order messages with no reads, the ACK frame in the next `netchan_send_next` output must carry seq 62 (the last stored message), not 63. The test passes only if the core refuses to acknowledge a seq it failed to store. Current code emits 63. The claim is falsified only by a passing result (ACK=62).
- Fix shape: check the return of `chan_recv_enqueue` on the in-order and drain paths. If it fails, do not advance `recv_seq` and do not set `need_ack` for that seq, so the sender retransmits. Pre-check `data_len <= max_msg` on the in-order path, as the reorder path already does. Raise a loss counter when the ring is full so the application can see it. This matches the docs statement that an ACK means delivered (`docs/content/protocol/index.md:12`, `docs/content/protocol-reference/index.md:29`).

### H-003 (BLOCK, contract; input is trusted caller sizing): layout size product overflows

- Claim: `nc_compute_layout` multiplies `pool_bufs * max_msg` as `size_t` without an overflow check, so a sizing whose product wraps to a small value makes `netchan_open_sized` return a connection with a small allocation and a pool whose indices reach far past it, although `netchan.h` says a bad sizing returns NULL.
- Lines: `src/netchan.c:404` (product), `1458` (only zero/negative checked), `1461` (`malloc(L.total)`), `1480-1483` (footprint); `src/netchan.h:146-150` (contract text).
- Scenario: precondition: a caller passes a `netchan_sizing` with `pool_bufs = 2` and `max_msg = 2^63` on a 64-bit `size_t`. Then `2 * 2^63 = 2^64` wraps to 0 in `size_t`. `L.total` becomes the header plus the channel pool, with no pool store. `malloc` succeeds, `conn_init` memsets only `L.total` (1437), and `pool_ptr(c, 1)` computes `pool_store + 2^63`, a wild pointer. On 32-bit `size_t` (the project cross-builds for ARM32), `pool_bufs = 65536` and `max_msg = 65536` wraps the same way. The caller is trusted, so this is not a wire path. It is a broken stated contract (NULL on bad sizing) with memory corruption as the result. Reasoned from the lines.
- Falsifier: `netchan_footprint` with `pool_bufs = 2, max_msg = (size_t)1 << 63, max_chan = 16`. The test passes (footprint returns 0, the value the code already uses for bad sizing at 1480-1481) only if the overflow is detected. Passing proves the claim wrong. Current code returns the header plus the channel pool, a nonzero value, so the claim stands. Do not call `netchan_open_sized` with these values in a harness. The `footprint` call is safe and discriminates.
- Fix shape: check each product for overflow before the sum, for example `if (pool_bufs > SIZE_MAX / max_msg) return 0` in `nc_compute_layout` callers, and have `netchan_open_sized` and `netchan_footprint` return NULL and 0. Keep the check in one place, since `conn_bind_pools` also calls the layout.

### H-004 (HOLD): migration and frame authority rest on a 32-bit id sent in the clear

- Claim: whoever has observed one packet's `conn_id` can migrate the session to an address they control, and then receive all later traffic, because the only proof the core asks for is that the candidate can echo a nonce it receives at that address.
- Lines: `src/netchan.c:1670`, `1680-1681` (id check); `1683-1694` (trigger); `1373-1384` (challenge); `995-1001` (adoption); `147-157` (comment stating nothing is authenticated).
- Scenario: precondition: the attacker has seen one datagram of the session (the id is in every header, plaintext) and has its own reachable address B. Attacker sends a DATA frame for an existing channel, `conn_id = X`, from B. Core: `from (B) != peer_addr (A)`, CONNECTED, first frame is DATA on a known channel, so `path_challenge_begin(B)` runs and a PATH_CHALLENGE goes to B (1745-1760). The attacker reads the nonce at B and replies with a PATH_RESPONSE from B. Core: 995-996 match, `peer_addr = B` (997). From then on, every outbound frame, including DISCONNECT and REDIRECT, goes to B. Reasoned from the lines. This is a direct consequence of the design and does not need a bug.
- Scope note: `docs/content/architecture/index.md:22` says encryption is a decorator (`nc_crypto` seals each datagram) and that the core does not know it. If the decorator seals every datagram, a forged datagram from B is rejected before `netchan_feed`, and this scenario is closed. That decorator is outside this surface and was not checked.
- Falsifier: a test with a shared secret the attacker lacks, where the attacker echoes the nonce from its own address B, expects `peer_addr` to remain A. Passing (A unchanged) proves the claim wrong. Current code fails that expectation (peer moves to B), so the claim stands today. A MAC on the datagram or on the nonce exchange, verified before 995-997, would make the test pass.
- Fix shape: decision for the owner. Either declare the bearer-id model in the threat model and rely on the crypto decorator for the migration gate (then state that in the protocol doc), or bind the nonce exchange to a secret that the id alone does not reveal.

### H-005 (WARN): partial reassemblies never expire and pin per-channel slots and pool buffers

- Claim: a fragmented message whose later fragments never arrive keeps one of the 4 frag slots on its channel and one pool buffer for the life of the channel, and no code reclaims it.
- Lines: `src/netchan.c:56`, `768-781` (allocate), `782` (no slot), `1091-1093` and `1155-1157` (use), `753-761` (lookup by seq only), `1113`, `1196`, `698-701` (only release paths); `1901-2048` (service has no reaper).
- Scenario: precondition: a CONNECTED session with an unreliable receiver channel (or a reliable one where a fragment is lost before a retransmit reaches it). Peer sends frag 0 of 2 for seq 1, 2, 3, 4, one datagram each, never sending frag 1. Each takes a slot and a pool buffer (768-781). Peer then sends a complete two-fragment message with seq 5. `frag_find` misses, `frag_alloc` returns NULL (782), and the fragment is dropped silently (1092-1093 fall through). Every later fragmented message on that channel is dropped until the channel closes. For an honest unreliable sender, one lost fragment in each of four messages is enough, since unreliable frames are not resent. Reasoned from the lines. Reproducible with wire bytes only.
- Falsifier: after the four partial reassemblies, advance `now_ms` by 60000 and feed a complete message with seq 5 on the same channel. Passing (the message is delivered) proves the claim wrong, because it shows expiry. Current code does not deliver, so the claim stands.
- Fix shape: stamp each `nc_frag_asm` with its first-fragment time and reap it in `netchan_service` after a fixed age. Consider giving unreliable fragments their own pool share so they cannot starve reliable traffic.

### H-006 (WARN): out-of-order reliable frames pin the shared pool with no reaper

- Claim: one peer can hold up to 63 pool buffers on one channel with out-of-order reliable datagrams whose gap is never filled, which leaves the local sender unable to allocate, and nothing times these entries out.
- Lines: `src/netchan.c:1137-1149` (claim of reorder slot), `1140-1142` (pool use), `2139-2140` (local write NOMEM), `63-65` (pool size defaults).
- Scenario: precondition: CONNECTED, a reliable receiver channel with `recv_seq = 0`. Peer sends single-fragment reliable datagrams with seq 1 to 63, each claiming a free reorder slot and a pool buffer (1140-1149). Seq 0 never arrives. Result: 63 of 64 pool buffers are held. A local `netchan_chan_write` succeeds at most once more before `NETCHAN_ERR_NOMEM` (2139-2140). A genuine copy of seq 1 arriving later is dropped at 1140 (slot already valid), so the forged content is what gets delivered when the gap closes. Reasoned from the lines.
- Falsifier: after feeding seq 1 to 63 out of order, count successful `netchan_chan_write` calls on a local reliable sending channel. The claim is falsified (passing) if the count is at least 32. Current code gives at most 1 because the pool is nearly empty.
- Fix shape: cap out-of-order buffers per channel and per connection (for example 8 per channel), and reap reorder entries that wait longer than a fixed time. Drop a reorder entry only when a copy with the same seq arrives with different bytes, or keep the first copy and count the conflict.

### H-007 (WARN): ACK retires reliable messages that were never transmitted

- Claim: an ACK whose seq is at or after an unsent outgoing message retires that message as acknowledged, although the peer never received it.
- Lines: `src/netchan.c:1228-1241` (retire on `diff <= 0`, no `frag_sent` check), `1235-1237` (retire effects), `2158-2159` (send side increments).
- Scenario: precondition: CONNECTED, a reliable sending channel with one queued message seq 0 and `send_next` not yet run. A frame ACK(chan, seq 0) arrives under a valid `conn_id`. Result: `diff = 0`, slot retired, `msgs_acked = 1`, buffer freed, `bytes_in_flight` reduced. The message is never sent. The application sees it acknowledged. Reachable by any party that knows the id (see H-004). Honest peers do not ack unsent data, so this is an input-trust issue. Reasoned from the lines.
- Falsifier: write seq 0 on a reliable channel, do not run `send_next`, feed ACK for seq 0, read `netchan_chan_stats`. Passing (`msgs_acked == 0`) proves the claim wrong. Current code gives 1.
- Fix shape: only retire slots with `frag_sent == frag_total` (fully transmitted), or track a `sent_high` mark and ignore ACKs beyond it.

### H-008 (WARN): ACK at receiver sequence wrap names seq 0

- Claim: when `recv_seq` is 0 after the 16-bit wrap, the ACK value is 0, which tells the sender that seq 0 was received, while seq 0 has not been received yet. A duplicate of seq 65535 can cause this to happen without any attacker.
- Lines: `src/netchan.c:1210` (ACK value), `1137-1138` (duplicate path), `1233-1235` (sender retire).
- Scenario: precondition: CONNECTED, reliable channel, 65536 in-order messages delivered so that `recv_seq` wraps to 0. The sender has sent seq 0 after seq 65535 and has seq 0 outstanding. The ACK for seq 65535 is lost, so the sender retransmits 65535. The receiver sees `diff = -1` (1137-1138), drops it, sets `need_ack` with `ack_seq = 0` (1210). The sender receives ACK(0), and `process_ack` retires seq 0 (diff = 0, 1233-1234). Seq 0 is never received. Reasoned from the lines. Reproducible with a harness that drives 65536 messages through wire bytes.
- Falsifier: at `recv_seq == 0`, feed a duplicate of seq 65535. Read the ACK value from `netchan_send_next`. The claim is falsified (passing) if the value is 65535 or no ACK acknowledges 0. Current code gives 0.
- Fix shape: when `recv_seq == 0`, set `ack_seq` to 65535 (the last seq delivered in modular order), or keep a separate "last delivered" value and send it.

### H-009 (WARN): frames are not gated by role or connection state

- Claim: three frame types act on connections whose role or state should refuse them: REDIRECT is accepted by a server object and in any state, ACCEPT revives a client object in NEW or CLOSED state, and CHANNEL_OPEN creates channels on objects that have not connected or have closed.
- Lines: `src/netchan.c:880-918` (REDIRECT, no role/state), `855-878` (ACCEPT, state check only for CONNECTED), `1005-1047` (CHANNEL_OPEN, no check), `1673-1681` (id check passes for conn_id 0).
- Scenario, three parts:
  - (a) A CONNECTED server object receives a non-INIT REDIRECT with its own `conn_id`. Returns 12, pushes NETCHAN_EV_REDIRECT (900-902), sets `redirect_seen`. The server application may act on a frame a server should never receive.
  - (b) A client created by `netchan_open(0)` and never connected has `local_id == 0`. A non-INIT packet with `conn_id == 0` passes 1680. CONNECT_ACCEPT with a chosen `server_id` moves the object to CONNECTED and pushes CONNECTED (874-876). `peer_addr` is set from the source (1697-1699).
  - (c) CHANNEL_OPEN on an object in NEW or CLOSED state creates a channel (1020-1045) and queues a window update.
  Reasoned from the lines. Parts (a) and (c) are reproducible with a wire-bytes harness. Part (b) needs a fresh client object and conn_id 0.
- Falsifier: (a) feed REDIRECT to a connected server object. The claim is falsified (passing) if the call returns `NETCHAN_ERR_PROTO` and no REDIRECT event is queued. Current code returns 12 and queues the event. (b) feed ACCEPT with `conn_id 0` to a fresh client object. Passing (state remains NEW) falsifies the claim. Current code sets CONNECTED.
- Fix shape: gate REDIRECT on `!c->server` and state CONNECTING or CONNECTED. Gate ACCEPT on state CONNECTING. Gate CHANNEL_OPEN on state CONNECTED or CONNECTING. Reject `conn_id 0` for non-INIT packets when `local_id == 0`, which is the same as requiring the object to have been started.

### H-010 (WARN): the event ring drops DISCONNECTED silently when full

- Claim: when 15 events are queued before the application polls, further events are dropped without notice, including DISCONNECTED, so the application never learns that the session ended.
- Lines: `src/netchan.c:461-471` (drop), `51` (size 16), `938`, `1923`, `1951`, `1970` (DISCONNECTED pushes), `1088`, `1133`, `1177`, `740` (DATA pushes per message).
- Scenario: precondition: CONNECTED, reliable receiver channel. One datagram carries 20 consecutive in-order DATA frames with `data_len 0` (8 bytes each, 160 bytes total), followed by a DISCONNECT frame. Each in-order delivery pushes EV_DATA. The ring holds 15 events. The DISCONNECT handler (938) pushes into a full ring and returns silently. The connection is CLOSED and the application never sees DISCONNECTED. Reasoned from the lines. Reproducible with a wire-bytes harness and `netchan_poll`.
- Falsifier: feed that datagram and poll all events. The claim is falsified (passing) if a DISCONNECTED event appears in the poll output. Current code shows at most 15 events and no DISCONNECTED.
- Fix shape: never drop the state-changing events. Either size the ring for the worst case per feed, or coalesce DATA events per channel (one event per channel per feed), which bounds the ring by channel count, then reserve a slot for CONNECTED, DISCONNECTED, and REDIRECT.

### H-011 (WARN): migration candidate can be displaced, and each trigger sends challenges to a spoofed address

- Claim: a peer able to send datagrams with the id can keep a legitimate migration from completing by sending from rotating source addresses, and each triggering datagram causes up to 4 PATH_CHALLENGE datagrams to the spoofed source.
- Lines: `src/netchan.c:1376-1384` (replace candidate and nonce), `1745-1760` (challenge send), `1991-2011` (retries), `995-1001` (nonce compare).
- Scenario: precondition: CONNECTED, a candidate C1 under validation with nonce N1. Attacker sends DATA with the id from C2 (rotating). `path_challenge_begin(C2)` (1376-1384) replaces `path_addr` and draws N2. The legitimate client at C1 echoes N1, which no longer matches (995-996), so it is ignored. Repeat per candidate. For reflection: each triggering datagram causes one challenge (16 bytes) and up to 3 retries at 500 ms (1991-2011), so up to 4 datagrams to the spoofed address. Reasoned from the lines.
- Falsifier: trigger C1 with DATA, read the PATH_CHALLENGE nonce N1 from `netchan_send_next`, then trigger C2 with DATA, then echo N1 from C1. The claim is falsified (passing) if the core adopts C1. Current code does not adopt, so the claim stands.
- Fix shape: keep validation per candidate (a small table of in-flight candidates with a cap), and rate-limit challenges per source prefix. The 16 byte reply is small, so the reflection risk is a rate problem, not an amplification problem.

### H-012 (WARN): mtu is not validated, so small values wrap the fragment offset

- Claim: `netchan_config` accepts any `mtu`. An mtu below 15 wraps `max_frag_payload`, which wraps the fragment offset, which makes the bound at 1095 and 1159 pass for a wild offset, which writes outside the buffer on wire input.
- Lines: `src/netchan.c:1535-1539` (no check), `630` (`cfg.mtu - 15`), `1094`, `1158` (offset), `1095`, `1159` (bound), `1096`, `1160` (write), `1807` (control flush underflow when `mtu < 7`), `2149` (uint8 fragment count truncation).
- Scenario: precondition: the application calls `netchan_config` with `mtu = 10`. A peer sends a fragment with `frag_idx 1, frag_total 2, data_len 5` on a reliable or unreliable receiver. `max_frag_payload = 10 - 15` wraps to `SIZE_MAX - 4`. Offset `1 * (SIZE_MAX - 4)` is `SIZE_MAX - 4`. `off + data_len` wraps to 0, which passes `<= max_msg`. The memcpy at `pool + (SIZE_MAX - 4)` writes outside any allocation. Wire input reaches this with a bad but accepted config. Also, with small mtu on the sender side, `netchan_chan_write` truncates `frag_total` to `uint8_t` (2149) before the check, and the fragment count can wrap to a small value. Reasoned from the lines.
- Falsifier: after `netchan_config(mtu = 10)`, feed the fragment above with ASan. The claim is falsified (passing, no write) if the config call refuses mtu below a floor (for example 24) or clamps it. Current code accepts it and ASan reports a wild write.
- Fix shape: validate `netchan_config` against a floor (header plus frag header plus at least 1 byte, so at least 16, and in practice more), return an error, and keep the value unchanged. Check the frag count in `netchan_chan_write` before the cast.

### H-013 (NOTE): unvalidated adoption on first packet, and the challenge reply target

- Claim: (1) a server object with no `peer_addr` adopts the source of the first packet, with no return-routability check, relying entirely on the caller's admission layer. (2) The PATH_CHALLENGE reply goes to `peer_addr`, not to the challenge's source, so the comment at 980-982 is inaccurate for the spoofed case.
- Lines: `src/netchan.c:1697-1699` (first-packet adoption), `976-985` and `1893-1894` (reply target), `980-982` (comment).
- Scenario: (1) A fresh server object receives INIT from spoofed source S. `peer_addr` is S. The accept goes to S. A real client's later packets from its real address trigger the migration check (1683-1694), so the session recovers. (2) A challenge from B while `peer_addr` is A is answered toward A.
- Falsifier: (1) feed a fresh server object one INIT from source S with no cookie. The claim is falsified (passing) if the core refuses an unvalidated first source. Current code adopts S. (2) feed PATH_CHALLENGE from B while `peer_addr` is A and check the destination of the PATH_RESPONSE. The claim (comment) is falsified if it goes to B. Current code sends to A.
- Fix shape: either validate the first source with the same challenge as migration, or document that server objects rely on the admission cookie. Correct the comment at 980-982.

### H-014 (NOTE): fallback randomness for ids and nonces is weak

- Claim: when `/dev/urandom` cannot be opened or read, the connection id and the migration nonce come from the clock and a stack address, which are predictable to a party that can time the start of the process.
- Lines: `src/netchan.c:169-175` (open and read), `185-192` (fallback), `201-211` (nonce from two ids).
- Scenario: precondition: a process with no `/dev/urandom` (some chroots and containers). `nc_now_ms()` at millisecond resolution times the multiply. The stack address is from ASLR, which is often disabled or weak in such environments. The resulting 32-bit id and 64-bit nonce are guessable with a small search. Reasoned from the lines.
- Falsifier: run two processes with `/dev/urandom` hidden and identical start times and stacks, and check whether their first ids match. A non-match falsifies the claim for that environment. Current code matches when the clock and stack align.
- Fix shape: refuse to open a connection without a real entropy source (return NULL from `netchan_open`), or document the degraded mode. Windows uses `rand_s`, which is the stronger path.

### H-015 (NOTE): CHANNEL_OPEN does not validate type or dir

- Claim: a `dir` byte other than 0 or 1 makes the local channel a sender, and a `type` byte other than 0, 1, or 2 is handled as reliable.
- Lines: `src/netchan.c:1016-1017`, `1026` (dir mapping), `1085`, `1129` (type handling).
- Scenario: a peer sends CHANNEL_OPEN with `dir = 7`. The local channel gets `role = 0`, so the application can write to a channel the peer thought was a receiver. Reasoned from the lines.
- Falsifier: feed CHANNEL_OPEN with `dir = 7` and call `netchan_chan_write` on the new channel. The claim is falsified (passing) if the write is refused with an error. Current code accepts it.
- Fix shape: reject CHANNEL_OPEN with `dir > 1` or `type > 2` (return PROTO, or send CHANNEL_CLOSE with an error).

### H-016 (NOTE): STREAM channels are never retransmitted, and bytes_in_flight underflows on non-reliable channels

- Claim: STREAM outgoing messages that the peer never acknowledges are never resent, so the stream stalls once 63 slots fill. The `bytes_in_flight` decrement on UNRELIABLE and STREAM underflows, which is invisible today because only RELIABLE reads the field.
- Lines: `src/netchan.c:2016` (retransmit excludes non-RELIABLE), `1235` (decrement for all types), `2158-2159` (increment only for RELIABLE), `2128-2129` (only read).
- Scenario: CONNECTED, STREAM sending channel, one message lost. No retransmit (2016). The outgoing ring fills at 63 (2134-2136) and `netchan_chan_write` returns AGAIN. Reasoned from the lines. The underflow is unobservable today and becomes a problem if a future check reads the field for other types.
- Falsifier: write on a STREAM channel, send, drop the ACK, advance `now_ms` past the retransmit timeout, and read the retransmission counter. The claim is falsified (passing) if `retransmissions > 0`. Current code gives 0.
- Fix shape: either retransmit STREAM like RELIABLE (it is documented as "a reliable byte stream", `README.md:209`), or fix the decrement to match the increment.

## What holds

Each sentence below is a claim a later round can challenge with a falsifier.

1. Every fixed-size and variable-size read in every frame handler is preceded by a length check against the bytes remaining in the datagram (table in OBSERVED). A falsifier is a frame with the minimum length minus one that reads past the buffer under ASan.
2. The `chan_id` index into `channels[256]` cannot go out of range, because the id is a `uint8_t` and the array has 256 entries (`src/netchan.c:337`, `1014`, `1056`, `1074`, `1222`, `1259`).
3. Fragment count is bounded at 32 (`frag_alloc` 766-767), and `frag_idx < f->total` is checked before `1u << frag_idx` (1093, 1157), so the bitmask shift stays defined.
4. Each individual fragment write is bounded by `off + data_len <= max_msg` (1095, 1159), so no single fragment writes past its own buffer while `mtu >= 15`. The compaction in H-001 is the exception, not this check.
5. The reorder window is `0 < (int16_t)(seq - recv_seq) < 64` (1137-1138), and the slot `seq % 64` is consistent across the 16-bit wrap because 64 divides 65536 (1139, 735-737). A falsifier is a stream that wraps the seq space with out-of-order frames and checks that slots never collide.
6. Pool indices returned by `pool_get` are always below `pool_bufs`, and each reviewed put path clears the owning slot to `NC_NOBUF` after putting (see OBSERVED). No double put was found on the reviewed paths (chan_free, deliver, ack, send, read). A falsifier is a sequence that puts one index twice, observed as two live buffers with the same index.
7. Path adoption requires the nonce echo: `peer_addr` changes only in `process_path_response` (997), and a spoofed-source attacker that cannot receive at the candidate address cannot produce the nonce. A falsifier is a candidate whose nonce is echoed from a different address than the challenge went to, which adopts. The current code adopts on nonce match alone, so that test is not a falsifier of this claim; the reach of this claim depends on H-004.
8. A PATH_CHALLENGE from a spoofed source does not change `peer_addr` (976-985). Only the response path changes state, and that needs the nonce.
9. `netchan_peek_id` returns 0 for `len < 5` (1633) and reads only bytes 1..4 otherwise. `netchan_peek_cookie` checks length before every read and before the memcpy, with `clen <= outmax` (1643-1652). A falsifier is a 6-byte datagram with `p[0] = 0x01` and `p[6]` read out of bounds under ASan.
10. `netchan_build_cookie_challenge` checks `cookie_len <= 32` and `buflen` before writing (1610-1611).
11. The CONNECT_COOKIE handler copies the cookie only when `clen <= NETCHAN_COOKIE_MAX` (844), so `c->cookie` cannot overflow.
12. `parse_frames` cannot loop forever: every handler returns at least 1 or an error (1282-1337). A falsifier is a frame that returns 0.
13. A server object refuses ACCEPT (862), and a client object refuses INIT (805). Those two role checks are in place. H-009 covers the frames that lack them.
14. The migration check requires CONNECTED (1687-1688). Migration does not start during handshake or CLOSED states.
15. `ev_push` and `ctrl_reserve` never write past their rings (465-466, 496-497). Overflow is a drop, not a write.
16. `netchan_redirect` requires server, CONNECTED, and a length of 7 or 19 (1591-1593). The redirect frame body copies `len` bytes of `to->a` (546), and `to->a` is `NC_ADDR_MAX` 20 bytes, so the copy stays inside the struct.
17. Sequence arithmetic on the sender (`process_ack` 1233, `netchan_chan_write` 2145) uses 16-bit wrap with signed compare, consistent with the 32 in-flight slot window.
18. `nc_compute_layout` aligns the start of the channel pool to `_Alignof(struct netchan_chan)` (392) and the start of the int index stack to `_Alignof(int)` (396). The byte arrays after them need no alignment. Each region starts at an aligned offset given the previous region's end. This holds for the offsets; the size product is the separate issue in H-003.

## Reproducibility summary

- Harness-reproducible with wire bytes only (real `netchan.c`, no stubs, libc only): H-002 (64 messages, then ACK value), H-005 (partial frags, then complete message), H-006 (out-of-order frames, then write count), H-008 (65536 messages, then ACK value at wrap), H-009 parts (a) and (c), H-010 (one datagram, then poll), H-011 (trigger, challenge read, adopt test), H-001 under ASan (two datagrams to a reliable receiver).
- Harness-reproducible through the API without wire bytes: H-003 (`netchan_footprint` only; do not call `netchan_open_sized` with overflowing sizes), H-007 (write then ACK), H-012 (config then fragment under ASan), H-015 (open then write), H-016 (write, send, time advance).
- Reasoned only: H-004 (needs the owner's threat-model decision), H-013, H-014 (environment-dependent).
- None of the findings was executed. Every JUDGED item is reasoned from the lines unless the list above says a harness can reproduce it.

## Round 2 phase 3 (at 1a81466)

The one BLOCK and four of the robustness WARN/NOTE rows are now fixed with
committed harnesses, so the "reasoned only" status above is superseded for them.

- H-002 (FIXED, edead2b): the reliable receive path no longer advances
  `recv_seq` or sets the ACK when `chan_recv_enqueue` fails. Silence is the
  backpressure signal; the sender's retransmit resends until the reader drains.
  See HARDEN/DESIGN-reliable-backpressure.md. Harness: h_core_backpressure.c,
  which feeds 64 messages to an undrained ring and checks the ACK reports 62.
- H-007 (FIXED, 1a81466): `process_ack` skips an outgoing entry whose
  `attempts == 0`, so a forged early ACK cannot retire a message the sender has
  not transmitted. Harness: h_core_gating.c, check_h007.
- H-009 (FIXED, 1a81466): an ACCEPT drives only a CONNECTING or REDIRECTING
  client; a REDIRECT fed to a server object (or a client not CONNECTED) is
  consumed with no event; a CHANNEL_OPEN is ignored unless CONNECTED. The fix
  consumes and ignores an out-of-state frame rather than returning a protocol
  error, which matches how the handlers already treat unsolicited frames. The
  falsifier was amended accordingly (no event, no channel, state unchanged).
  Harness: h_core_gating.c, check_h009_*.
- H-012 (FIXED, 1a81466): `netchan_config` clamps `mtu` to `NC_MIN_MTU` (48),
  above the 15-byte wrap threshold and the 7-byte control-flush underflow.
  Harness: h_core_gating.c, check_h012.
- H-015 (FIXED, 1a81466): `process_channel_open` rejects a type or direction
  outside the valid range before assigning a role, so no channel is opened for
  a stray value. Harness: h_core_gating.c, check_h015.

Still open and reasoned-only in this surface: H-005, H-006, H-008, H-010,
H-011, H-013, H-014, H-016.

## Round 2 phase 3 continued (at e3c981f)

Four more robustness rows are fixed with committed harnesses in
h_core_resource.c.

- H-005 (FIXED, e3c981f): netchan_service reaps a partial reassembly idle past
  NC_FRAG_TIMEOUT_MS (10 s), freeing the frag slot and its pool buffer, so a
  handful of stuck partials no longer blocks every later fragmented message.
- H-006 (FIXED, e3c981f): out-of-order reliable frames buffer into the reorder
  window only while more than half the pool is free (pool_may_speculate), so a
  flood of forged out-of-order frames cannot drain the pool and starve the
  local send path. The reserved half stays available to netchan_chan_write.
- H-008 (FIXED, e3c981f): the ACK carries recv_seq - 1 with 16-bit wrap, gated
  by a recv_started flag so it is never sent before the first in-order delivery
  and reports 65535 (not 0) after the sequence wraps past 65535.
- H-016 (FIXED, e3c981f): the retransmit loop and the in-flight byte accounting
  treat stream like reliable (only unreliable is fire-and-forget), so a stream
  entry whose ACK is lost is retransmitted and bytes_in_flight no longer
  underflows.

Still open and reasoned-only in this surface: H-010, H-011, H-013, H-014.

## Round 2 phase 3, H-010 (at 80de85e)

- H-010 (FIXED, 80de85e): two changes stop a data burst from dropping the
  terminal event. EV_DATA is coalesced to one queued event per channel (a
  per-channel ev_data_pending flag set on push, cleared on poll), so the
  high-volume event can no longer fill the 15-entry ring. DISCONNECTED is no
  longer pushed into the ring at all: the close paths set a connection-level
  disconnect_pending flag and netchan_poll delivers it once after the ring
  drains, so a full ring can never swallow it. The event now arrives after any
  buffered events, which lets the caller finish reading before it reaps.
  Harness: h_core_events.c, which feeds 20 zero-length DATA frames then a
  DISCONNECT and confirms DISCONNECTED is still polled.

Still open and reasoned-only in this surface: H-011, H-013, H-014.

## Round 2 phase 3, H-011 (at cf460c8)

- H-011 (FIXED, cf460c8): path_challenge_begin now ignores a new candidate while
  a validation is already in flight (path_addr.len > 0), rather than replacing
  the candidate and nonce. The in-flight candidate owns the slot until it echoes
  the nonce or its retry budget is spent (netchan_service clears path_addr after
  NC_PATH_RETRIES). This stops a conn_id holder from rotating source addresses
  to keep resetting the nonce so a genuine candidate's echo never matches, and
  bounds PATH_CHALLENGE emission to one candidate per validation window rather
  than a fresh burst per spoofed address. Harness: h_core_migration.c, verified
  discriminating against the pre-fix displacement.

Still open and reasoned-only in this surface: H-013, H-014. H-013 hangs on the
H-004 threat-model decision; H-014 is environment-dependent.

## Round 2 phase 3, H-013 (at 4d025af)

- H-013 (FIXED, 4d025af): resolved as deliberate behavior with corrected
  documentation, per the user's decision (option B of two: keep reply-to-
  peer_addr, or adopt QUIC-style reply-to-source). The PATH_RESPONSE is sent to
  peer_addr, not the challenge's source. In a single-side migration (the case
  the protocol supports) the responder's peer_addr is the static challenger, so
  the echo reaches it. Replying to the datagram source would make a conn_id
  holder a reflector, bouncing a PATH_RESPONSE to any address it spoofs as the
  source of a forged challenge. The simultaneous-bilateral-migration case is not
  validated here and is left to the crypto decorator (H-004), which is also what
  makes a forged challenge unspoofable. First-packet peer_addr adoption is
  likewise return-routability-checked by the caller's cookie handshake, now
  stated at the adoption site.

  The original falsifier asserted the reply must go to the challenge source (B).
  That asserts the behavior we deliberately did not adopt, so it was amended to
  a runnable check that pins the chosen behavior: a fed PATH_CHALLENGE produces a
  PATH_RESPONSE addressed to peer_addr carrying the echoed nonce. Harness:
  h_core_pathreply.c.

Still open and reasoned-only in this surface: H-014 (weak fallback RNG,
environment-dependent).

## Round 2 phase 3, H-014 (at 98c5fe0)

- H-014 (FIXED, 98c5fe0): two changes. getrandom(2) is now tried first on Linux
  (raw syscall, no libc version or /dev dependency), with /dev/urandom as a
  second try and rand_s on Windows, so ids and path nonces still come from the
  OS in the common "no /dev" environments (chroot, early boot, container) that
  used to fall through to the mixer. The last-resort mixer, reached only when
  every OS source fails, no longer returns a bare millisecond clock XOR a fixed
  stack address (which repeated within a millisecond, so a nonce's two words
  were identical); it mixes the nanosecond clock, a stack and a code address,
  and a per-call counter through a splitmix64 finalizer. This is explicitly not
  a cryptographic generator: with no OS entropy the values remain guessable, and
  the code comment now points such a deployment at the nc_crypto decorator.

  The finding was "reasoned only, environment-dependent". It is now runnable:
  built -DNETCHAN_NO_OS_RANDOM (which forces the fallback), harness h_core_rng.c
  draws 2000 ids and confirms no collision and that a nonce's halves differ. The
  pre-fix mixer was reproduced standalone and fails both checks.

This closes the last open core robustness row. Remaining in this surface:
H-004 (HOLD, the plaintext-conn_id trust model, for a reader to judge).

## Round 2 phase 4, H-004 (at 8e0f394)

- H-004 (FIXED, 8e0f394): resolved by the owner's decision to key the migration
  gate rather than rely on the decorator alone (the two options were: declare the
  bearer model and lean on nc_crypto, or bind the gate to a secret; the owner
  chose the second, with the nc_crypto requirement documented as a contract).

  A per-connection 16-byte migration secret is minted by the server at
  netchan_accept, carried once in CONNECT_ACCEPT (now 26 bytes), and stored by
  the client. The migration challenge becomes a keyed proof: PATH_RESPONSE
  carries SipHash-2-4(migrate_key, nonce) instead of the echoed nonce, and the
  challenger adopts a candidate only when the proof matches the nonce it sent.
  Both ends fail closed without a key. SipHash-2-4 is added as small static
  functions so the core still links no crypto library. The nonce stays 8 bytes,
  so only the accept frame grows. See HARDEN/DESIGN-migration-key.md.

  Scope: this closes only the move-the-session vector, and only against a party
  that saw a mid-session datagram but not the handshake (the secret rides the
  accept in the clear). The general bearer-token trust in the conn_id remains and
  is now a documented, accepted contract: untrusted deployments must run under
  nc_crypto, which seals every datagram and authenticates the peer. The core
  cannot verify the decorator is present, so the contract is stated in
  docs/content/architecture/index.md, not enforced in code.

  The original falsifier (sealed by nc_crypto, an attacker cannot adopt its
  address) assumed option one. It is amended to the runnable check that the
  keyed gate now provides: harness h_core_migratekey.c, verified discriminating
  against the pre-fix raw-nonce echo.

This closes the last open core row. The core surface has no open findings; the
remaining ledger work is the crypto decorator (Phase 4) and supply chain
(Phase 5).
