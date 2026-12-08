-- test.lua : smoke test for the netchan Lua binding
--
-- Made by a machine.
--
-- Run with NCDIR set to the directory that holds libnetchan.so. Each check
-- prints one line. The script exits 0 when every check passes, else 1.

package.cpath = (os.getenv("NCDIR") or ".") .. "/lib?.so;" .. package.cpath
local nc = require("netchan")

local checks = 0
local failures = 0

local function check(cond, label)
    checks = checks + 1
    if cond then
        print("  ok    " .. label)
    else
        failures = failures + 1
        print("  FAIL  " .. label)
    end
    return cond
end

-- The shim wants a clock that never moves backward. Each call advances it.
local clock = 0
local function now()
    clock = clock + 5
    return clock
end

-- Move every queued packet from one connection to the other.
local function pump(from, to, from_addr)
    while true do
        local data = from:send_next(now())
        if not data then
            break
        end
        to:feed(data, from_addr, now())
    end
end

-- Pump both ways a few times, so acknowledgements also cross.
local function pump_both(a, b, a_addr, b_addr)
    for _ = 1, 8 do
        pump(a, b, a_addr)
        pump(b, a, b_addr)
    end
end

-- Pop every queued event and return how many there were.
local function drain(conn, ev)
    local n = 0
    while conn:poll(ev) do
        n = n + 1
    end
    return n
end

local function section(name, fn)
    print(name)
    local ok, err = pcall(fn)
    if not ok then
        failures = failures + 1
        print("  FAIL  raised an error: " .. tostring(err))
    end
end

---------------------------------------------------------------------------
-- 1. Core: handshake, channel, one message end to end
---------------------------------------------------------------------------

section("core", function()
    local caddr = nc.addr("127.0.0.1", 10000)
    local saddr = nc.addr("127.0.0.1", 20000)
    local client = nc.open(0)
    local server = nc.open(1)
    local ev = nc.event()

    check(client:connect(saddr) == nc.OK, "client connect is accepted")
    pump(client, server, caddr)
    check(server:accept() == nc.OK, "server accepts the connection")
    pump_both(client, server, caddr, saddr)
    drain(client, ev)
    drain(server, ev)
    check(client:state() == nc.STATE_CONNECTED, "client reaches CONNECTED")
    check(server:state() == nc.STATE_CONNECTED, "server reaches CONNECTED")

    local tx = client:chan_open(nc.RELIABLE, nc.DIR_SEND, "chat")
    check(tx ~= nil, "client opens a reliable send channel")
    check(tx:content_type() == "chat", "client channel reports its content type")
    pump_both(client, server, caddr, saddr)

    local rx = nil
    while server:poll(ev) do
        if ev:type() == nc.EV_CHAN_OPEN then
            rx = ev:chan()
        end
    end
    check(rx ~= nil, "server sees the channel open")
    check(rx ~= nil and rx:content_type() == "chat",
          "server channel carries the content type")

    local msg = "hello, netchan"
    check(tx:write(msg) == #msg, "client writes the message")
    pump_both(client, server, caddr, saddr)

    local got = nil
    local data_events = 0
    while server:poll(ev) do
        if ev:type() == nc.EV_DATA then
            data_events = data_events + 1
            local chan = ev:chan()
            local bytes = chan:read()
            if bytes ~= nil then
                got = bytes
            end
        end
    end
    check(data_events >= 1, "server gets a DATA event")
    check(got == msg, "message arrived intact (got '" .. tostring(got) .. "')")

    local stats = client:conn_stats()
    check(type(stats.pkts_sent) == "number" and stats.pkts_sent > 0,
          "connection stats count sent packets")
    check(type(client:frags_dropped()) == "number",
          "frags_dropped reports a count")
    check(type(nc.version_number()) == "number" and nc.version_number() > 0,
          "version_number reports a packed version")
    local cloned = caddr:clone()
    local chost = cloned:text()
    check(chost == "127.0.0.1", "a cloned address keeps its host")
    client:close()
    server:close()
end)

---------------------------------------------------------------------------
-- 1a2. peek_id: read a connection id straight off a datagram
---------------------------------------------------------------------------

section("peek_id", function()
    local saddr = nc.addr("127.0.0.1", 20000)
    local client = nc.open(0)
    client:connect(saddr)
    local init = client:send_next(now())
    check(init ~= nil, "the client produced a CONNECT_INIT")
    check(init ~= nil and nc.peek_id(init) == client:id(),
          "peek_id reads the connection id from the datagram")
    client:close()
end)

---------------------------------------------------------------------------
-- 1b. Sizing: defaults, footprint, and a sized open
---------------------------------------------------------------------------

section("sizing", function()
    local d = nc.sizing_default()
    check(d.pool_bufs > 0 and d.max_msg > 0 and d.max_chan > 0,
          "sizing_default reports positive defaults")
    check(nc.footprint(0, 0, 0) > 0, "footprint of the default sizing is positive")
    local c = nc.open_sized(0, 8, 1024, 4)
    check(c ~= nil, "a sized connection opens")
    if c then c:close() end
end)

---------------------------------------------------------------------------
-- 1c. NAT helpers: a STUN request and a room code round trip
---------------------------------------------------------------------------

section("nat", function()
    local txn = string.rep("\3", 12)
    local req = nc.stun_build_request(txn)
    check(#req == 20, "STUN request is the fixed length")

    local addr = nc.addr("127.0.0.1", 25565)
    local code = nc.roomcode_encode(addr)
    check(type(code) == "string" and #code == 14,
          "room code has the dashed length")
    local decoded = nc.roomcode_decode(code)
    check(decoded ~= nil, "room code decodes back")
    check(decoded ~= nil and nc.roomcode_encode(decoded) == code,
          "the address survived the round trip")
    check(nc.roomcode_decode("not-a-room-code!") == nil,
          "a bad room code decodes to nil")
end)

---------------------------------------------------------------------------
-- 1d. Reach: derive a session and cross a punch with its ack
---------------------------------------------------------------------------

section("reach", function()
    local addr_a = nc.addr("127.0.0.1", 25565)
    local addr_b = nc.addr("127.0.0.1", 25566)
    local a = nc.reach()
    local b = nc.reach()

    check(a:session(addr_a, addr_b), "side A derives a session")
    check(b:session(addr_b, addr_a), "side B derives a session")

    local role_a, role_b = a:role(), b:role()
    check((role_a == nc.REACH_ROLE_CLIENT and role_b == nc.REACH_ROLE_SERVER) or
          (role_a == nc.REACH_ROLE_SERVER and role_b == nc.REACH_ROLE_CLIENT),
          "the two peers take opposite roles")

    local punch = a:build(nc.REACH_PUNCH)
    check(#punch == 16, "a punch is the fixed length")
    check(b:parse(punch) == nc.REACH_PUNCH, "the peer classifies the punch")

    local ack = b:build(nc.REACH_PUNCH_ACK)
    check(a:parse(ack) == nc.REACH_PUNCH_ACK,
          "the punch-ack completes the round trip")

    check(a:parse("sixteen--bytes!!") == nil, "a stray datagram is rejected")

    local peer = a:peer()
    local _, pport = peer:text()
    check(pport == 25566, "the session points at the peer address")
end)

---------------------------------------------------------------------------
-- 1e. WebSocket codec: handshake round trip, then a framed message
---------------------------------------------------------------------------

section("ws", function()
    local key = string.rep("\5", 16)
    local request, expect = nc.ws_client_request("example.com", "/ws", key)
    check(type(request) == "string" and #request > 0,
          "client built an upgrade request")

    local response = nc.ws_accept(request)
    check(type(response) == "string" and #response > 0,
          "server accepted the upgrade")
    check(nc.ws_client_verify(response, expect) == true,
          "client verified the server reply")

    local payload = "a netchan datagram"
    local frame = nc.ws_frame_build(nc.WS_BINARY, payload, "\1\2\3\4")
    check(#frame > 0, "client built a masked binary frame")

    local got, opcode, fin, consumed = nc.ws_frame_parse(frame, nc.WS_SERVER)
    check(got == payload, "the unmasked payload matches what was sent")
    check(opcode == nc.WS_BINARY and fin == 1, "it is a final binary frame")
    check(consumed == #frame, "the whole frame was consumed")

    check(nc.ws_frame_parse("\130") == nil, "a partial frame needs more bytes")
end)

---------------------------------------------------------------------------
-- 1f. Server: admit a client behind the cookie challenge
---------------------------------------------------------------------------

section("server", function()
    local srv = nc.server()
    check(srv:peer_count() == 0, "a fresh server has no peers")

    local caddr = nc.addr("127.0.0.1", 40000)  -- the client the server sees
    local saddr = nc.addr("127.0.0.1", 20000)  -- the server the client dials
    local cl = nc.open(0)
    local ev = nc.event()

    check(cl:connect(saddr) == nc.OK, "client connect is accepted")

    -- Cold INIT, challenge, cookie INIT, accept, over a loopback pump.
    for _ = 1, 16 do
        local moved = false
        while true do
            local data = cl:send_next(now())
            if not data then break end
            srv:feed(data, caddr, now())
            moved = true
        end
        while true do
            local data = srv:send_next(now())
            if not data then break end
            cl:feed(data, saddr, now())
            moved = true
        end
        if not moved then break end
    end

    check(srv:peer_count() == 1, "the client was admitted")
    check(cl:state() == nc.STATE_CONNECTED, "the client reached CONNECTED")

    -- The server reports the new peer through its own poll. The peer belongs
    -- to the server pool, so the handle never closes it.
    local saw_connected = false
    while true do
        local peer = srv:poll(ev)
        if not peer then break end
        if ev:type() == nc.EV_CONNECTED then saw_connected = true end
    end
    check(saw_connected, "the server polled a CONNECTED event for the peer")

    cl:close()
end)

---------------------------------------------------------------------------
-- 2. Crypto: two roles, handshake, seal and open both ways
---------------------------------------------------------------------------

section("crypto", function()
    local a = nc.crypto()
    local b = nc.crypto()
    a:init(0)
    b:init(1)

    local ha = a:handshake_packet()
    local hb = b:handshake_packet()
    check(#ha == nc.CRYPTO_HELLO_LEN, "initiator HELLO has the fixed length")

    check(b:open(ha) == nil, "responder consumes the initiator HELLO")
    check(a:open(hb) == nil, "initiator consumes the responder HELLO")
    check(a:ready() and b:ready(), "both sides are ready after the handshake")
    check(not a:failed() and not b:failed(), "neither side failed")
    check(not a:peer_confirmed(),
          "initiator is not peer-confirmed before a packet from the peer")
    check(a:session_id() ~= nil and a:session_id() == b:session_id(),
          "both sides hold the same session id")

    local plain = "the quick brown fox"
    local sealed = a:seal(plain)
    check(b:open(sealed) == plain, "a sealed message opens on the peer")

    local reply = "jumps over the lazy dog"
    check(a:open(b:seal(reply)) == reply, "responder's reply opens on the initiator")
end)

---------------------------------------------------------------------------
-- 3. Beacon: build with fields set, parse back, compare
---------------------------------------------------------------------------

section("beacon", function()
    local sk = string.rep("\7", 32)
    local pk = nc.crypto_identity_public(sk)
    check(#pk == 32, "identity public key is 32 bytes")

    local b = nc.beacon()
    b:set_game(0xC0FFEE)
    b:set_wire(3)
    b:set_version(1, 4)
    b:set_port(20000)
    b:set_players(2, 8)
    b:set_modes(5)
    b:set_flags(nc.BEACON_F_CREDENTIALS)
    b:set_instance(42)
    b:set_name("Test Server")
    b:set_contact("ops")
    b:set_key(pk)

    local wire = b:build()
    check(nc.beacon_kind(wire) == nc.BEACON_ANNOUNCE, "built beacon is an announce")

    local back = nc.beacon()
    check(back:parse(wire), "beacon parses back")
    check(back:game() == 0xC0FFEE, "game survives the round trip")
    check(back:wire() == 3, "wire version survives")
    check(back:major() == 1 and back:minor() == 4, "game version survives")
    check(back:port() == 20000, "port survives")
    check(back:players() == 2 and back:capacity() == 8, "player counts survive")
    check(back:modes() == 5, "modes survive")
    check(back:flags() == nc.BEACON_F_CREDENTIALS, "flags survive")
    check(back:instance() == 42, "instance survives")
    check(back:name() == "Test Server", "name survives")
    check(back:contact() == "ops", "contact survives")
    check(back:key() == pk, "identity key survives")

    local probe = nc.beacon_probe(0xC0FFEE)
    check(nc.beacon_kind(probe) == nc.BEACON_PROBE, "probe is a probe")
    check(nc.beacon_probe_game(probe) == 0xC0FFEE, "probe carries its game")
end)

---------------------------------------------------------------------------
-- 4. Auth and keystore: framing, digest, object construction, key files
---------------------------------------------------------------------------

section("auth", function()
    local sid = string.rep("\1", 32)
    local pk = nc.crypto_identity_public(string.rep("\9", 32))

    local client = nc.auth()
    client:client_init(sid, "alice", function(_) end)
    check(client:user() == "alice", "client auth object names its user")

    local server = nc.auth()
    server:server_init(sid, {
        methods = function(_) return nc.AUTH_M_PUBKEY end,
        check_key = function(_, _) return true end,
    }, function(_) end)
    check(server:state() == nc.AUTH_STATE_PENDING, "server auth conversation is pending")

    local framed = nc.frame("hello, auth")
    local fr = nc.framer(1024)
    check(fr:push(framed), "framer accepts a framed message")
    check(fr:next() == "hello, auth", "framer returns the original message")
    check(fr:next() == nil, "framer has nothing left after one message")

    local small = nc.framer(8)
    check(not small:push(string.rep("x", 20)), "framer refuses bytes past its capacity")

    local d1 = nc.auth_signed_digest(sid, "alice", pk)
    local d2 = nc.auth_signed_digest(sid, "alice", pk)
    local d3 = nc.auth_signed_digest(sid, "bob", pk)
    check(#d1 == 32, "signed digest is 32 bytes")
    check(d1 == d2, "signed digest is deterministic")
    check(d1 ~= d3, "signed digest depends on the user")

    local hex = nc.hex_encode("\0\1\255")
    check(hex == "0001ff", "hex_encode produces lowercase hex")
    check(nc.hex_decode(hex) == "\0\1\255", "hex_decode reverses hex_encode")

    local path = os.tmpname()
    os.remove(path)
    local made_pk = nc.keyfile_generate(path, "pw")
    check(#made_pk == 32, "keyfile_generate returns a public key")
    check(nc.keyfile_encrypted(path), "a passphrase keyfile reports encrypted")
    local sk2, pk2 = nc.keyfile_load(path, "pw")
    check(#sk2 == 64 and pk2 == made_pk, "keyfile_load returns the stored key pair")
    os.remove(path)

    client:clear()
    check(client:state() == nc.AUTH_STATE_PENDING,
          "a cleared conversation is pending again")
end)

---------------------------------------------------------------------------

print(string.format("\n%d checks, %d failure(s)", checks, failures))
os.exit(failures == 0 and 0 or 1)
