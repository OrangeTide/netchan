{ nc_demo : a walkthrough of the netchan Free Pascal binding, and its smoke test.

  Each section does one job and checks its result. Every check prints one
  line. The program exits 0 when every check passed, and 1 otherwise.

  The first section mirrors examples/typed/typed_example.c. Two connections
  are wired together by a pump procedure instead of a socket. The other
  sections exercise crypto, beacons, and auth. }

{$mode objfpc}{$H+}

program nc_demo;

uses
  ctypes, netchan;

var
  failures: longint;
  clockMs: cuint32;

{ Monotonic demo clock. Each call advances it by one tick, which satisfies the
  clock contract because the three timed calls never see time move backward. }
function NextNowMs: cuint32;
begin
  Inc(clockMs);
  NextNowMs := clockMs;
end;

{ Print one line for a check and count a failure when it does not hold. }
procedure Check(cond: boolean; const what: string);
begin
  if cond then
    writeln('  ok    ', what)
  else begin
    writeln('  FAIL  ', what);
    Inc(failures);
  end;
end;

{ Build a loopback address. Here it is only a routing token, nothing is opened. }
function MakeAddr(port: cuint16): TNcbAddr;
begin
  Result := ncb_addr_new;
  if NcbAddrFrom(Result, '127.0.0.1', port) <> NCB_OK then
    Inc(failures);
end;

{ Move every datagram src has queued over to dst. srcAddr is the transport
  address the datagrams come from, as dst sees it. scratch receives the
  destination address that send_next reports, which the pump ignores. }
procedure Pump(src, dst: TNcbConn; srcAddr, scratch: TNcbAddr);
var
  pkt: RawByteString;
begin
  pkt := NcbSendNext(src, scratch, NextNowMs);
  while pkt <> '' do begin
    NcbFeedBytes(dst, pkt, srcAddr, NextNowMs);
    pkt := NcbSendNext(src, scratch, NextNowMs);
  end;
end;

{ Several rounds in both directions, so acks and handshakes settle. }
procedure PumpBoth(a, b: TNcbConn; aAddr, bAddr, scratch: TNcbAddr);
var
  i: longint;
begin
  for i := 1 to 8 do begin
    Pump(a, b, aAddr, scratch);
    Pump(b, a, bAddr, scratch);
  end;
end;

{ Discard queued events. The demo does not need them all. }
procedure DrainEvents(c: TNcbConn; ev: TNcbEvent);
begin
  while ncb_poll(c, ev) = 1 do begin
  end;
end;

{ ---- 1. Core: connect, open a channel, send a message ---- }

procedure CoreDemo;
var
  client, server: TNcbConn;
  caddr, saddr, scratch: TNcbAddr;
  ev: TNcbEvent;
  tx, rx, evCh: TNcbChan;
  sent, received, chunk: RawByteString;
  contentType: string;
begin
  writeln('1. core: two connections, a reliable channel, one message');

  client := ncb_open(0);
  server := ncb_open(1);
  Check((client <> nil) and (server <> nil), 'opened a client and a server connection');
  if (client = nil) or (server = nil) then begin
    if client <> nil then ncb_close(client);
    if server <> nil then ncb_close(server);
    exit;
  end;

  caddr := MakeAddr(10000);
  saddr := MakeAddr(20000);
  scratch := ncb_addr_new;
  ev := ncb_event_new;

  { Handshake: the client connects, the server accepts, then both sides settle. }
  ncb_connect(client, saddr);
  Pump(client, server, caddr, scratch);
  ncb_accept(server);
  PumpBoth(client, server, caddr, saddr, scratch);
  DrainEvents(client, ev);
  DrainEvents(server, ev);
  Check(ncb_state(client) = NETCHAN_STATE_CONNECTED, 'client reached CONNECTED');
  Check(ncb_state(server) = NETCHAN_STATE_CONNECTED, 'server reached CONNECTED');

  { Open a reliable send channel on the client. Its content type is the topic. }
  tx := ncb_chan_open(client, NETCHAN_RELIABLE, NETCHAN_DIR_SEND, 'chat');
  Check(tx <> nil, 'client opened a reliable send channel "chat"');
  PumpBoth(client, server, caddr, saddr, scratch);

  { The server learns of the channel from a CHAN_OPEN event. }
  rx := nil;
  while ncb_poll(server, ev) = 1 do
    if ncb_event_type(ev) = NETCHAN_EV_CHAN_OPEN then
      rx := ncb_event_chan(ev);
  Check(rx <> nil, 'server saw the channel open');
  if rx <> nil then begin
    contentType := string(ncb_chan_content_type(rx));
    Check(contentType = 'chat', 'content type crossed with the channel');
  end;

  { Write one message, deliver it, then drain the server's DATA events. }
  sent := 'hello, netchan';
  Check(NcbChanWrite(tx, sent) = Length(sent), 'client queued the message');
  PumpBoth(client, server, caddr, saddr, scratch);

  received := '';
  while ncb_poll(server, ev) = 1 do
    if ncb_event_type(ev) = NETCHAN_EV_DATA then begin
      evCh := ncb_event_chan(ev);
      if evCh <> nil then
        repeat
          chunk := NcbChanRead(evCh);
          received := received + chunk;
        until chunk = '';
    end;
  Check(received = sent, 'server received the bytes that were sent');

  { A clean small exchange drops no fragments. }
  Check(ncb_frags_dropped(client) = 0, 'client reassembly dropped no fragments');

  { Free what this section created. }
  ncb_chan_close(tx);
  ncb_event_free(ev);
  ncb_addr_free(scratch);
  ncb_addr_free(caddr);
  ncb_addr_free(saddr);
  ncb_close(client);
  ncb_close(server);
end;

{ ---- 2. Crypto: handshake through open(), then seal and open ---- }

procedure CryptoDemo;
var
  ca, cb: TNcbCrypto;
  hp, plain, sealed, got: RawByteString;
  sidA, sidB: array[0..31] of cuint8;
  i: longint;
  n: clong;
begin
  writeln('2. crypto: handshake, then a sealed round trip');

  ca := ncb_crypto_new;
  cb := ncb_crypto_new;
  Check(ncb_crypto_init(ca, 0, nil) = NC_CRYPTO_OK, 'side 0 initialised (connecting role)');
  Check(ncb_crypto_init(cb, 1, nil) = NC_CRYPTO_OK, 'side 1 initialised (accepting role)');

  { Each side's HELLO goes to the other through open(). A HELLO opens to zero
    bytes, so the handshake needs no delivery of its own. }
  for i := 1 to 4 do begin
    hp := NcbCryptoHandshake(ca);
    if hp <> '' then NcbCryptoOpen(cb, hp, got);
    hp := NcbCryptoHandshake(cb);
    if hp <> '' then NcbCryptoOpen(ca, hp, got);
  end;

  Check(ncb_crypto_ready(ca) = 1, 'side 0 is ready');
  Check(ncb_crypto_ready(cb) = 1, 'side 1 is ready');

  if (ncb_crypto_ready(ca) = 1) and (ncb_crypto_ready(cb) = 1) then begin
    ncb_crypto_session_id(ca, @sidA[0]);
    ncb_crypto_session_id(cb, @sidB[0]);
    Check(CompareByte(sidA, sidB, 32) = 0, 'both sides agree on the session id');

    { A side is peer-confirmed only after it opens a packet from the peer. }
    Check(ncb_crypto_peer_confirmed(ca) = 0, 'side 0 is not peer-confirmed before a sealed packet');

    plain := 'attack at dawn';
    NcbCryptoSeal(ca, plain, sealed);
    n := NcbCryptoOpen(cb, sealed, got);
    Check((n = Length(plain)) and (got = plain), 'side 0 to side 1 round trip');

    plain := 'acknowledged';
    NcbCryptoSeal(cb, plain, sealed);
    n := NcbCryptoOpen(ca, sealed, got);
    Check((n = Length(plain)) and (got = plain), 'side 1 to side 0 round trip');

    { Having opened a sealed packet from the peer, side 0 is now confirmed. }
    Check(ncb_crypto_peer_confirmed(ca) = 1, 'side 0 is peer-confirmed after opening a sealed packet');
  end;

  ncb_crypto_free(ca);
  ncb_crypto_free(cb);
end;

{ ---- 3. Beacon: set fields, build, parse back ---- }

procedure BeaconDemo;
var
  b1, b2: TNcbBeacon;
  pkt: RawByteString;
  key1, key2: array[0..31] of cuint8;
  i: longint;
  n: clong;
begin
  writeln('3. beacon: build an announce, parse it into a second beacon');

  b1 := ncb_beacon_new;
  b2 := ncb_beacon_new;

  ncb_beacon_set_game(b1, $1234ABCD);
  ncb_beacon_set_wire(b1, 3);
  ncb_beacon_set_version(b1, 1, 2);
  ncb_beacon_set_port(b1, 7777);
  ncb_beacon_set_players(b1, 2, 8);
  ncb_beacon_set_modes(b1, 5);
  ncb_beacon_set_flags(b1, NC_BEACON_F_CREDENTIALS);
  ncb_beacon_set_instance(b1, 99);
  ncb_beacon_set_name(b1, 'demo server');
  ncb_beacon_set_contact(b1, 'admin');
  for i := 0 to 31 do
    key1[i] := i + 1;
  ncb_beacon_set_key(b1, @key1[0]);

  n := NcbBeaconBuild(b1, pkt);
  Check(n > 0, 'built a beacon packet');
  Check((n > 0) and (ncb_beacon_kind(Pointer(pkt), Length(pkt)) = NC_BEACON_ANNOUNCE),
        'packet is an ANNOUNCE');

  Check(ncb_beacon_parse(b2, Pointer(pkt), Length(pkt)) = NC_BEACON_OK, 'parsed the packet');
  Check((ncb_beacon_game(b2) = $1234ABCD) and (ncb_beacon_wire(b2) = 3),
        'game and wire fields match');
  Check((ncb_beacon_major(b2) = 1) and (ncb_beacon_minor(b2) = 2) and (ncb_beacon_port(b2) = 7777),
        'version and port fields match');
  Check((ncb_beacon_players(b2) = 2) and (ncb_beacon_capacity(b2) = 8),
        'player count and capacity match');
  Check((ncb_beacon_modes(b2) = 5) and (ncb_beacon_flags(b2) = NC_BEACON_F_CREDENTIALS)
        and (ncb_beacon_instance(b2) = 99), 'modes, flags and instance match');
  Check((string(ncb_beacon_name(b2)) = 'demo server') and (string(ncb_beacon_contact(b2)) = 'admin'),
        'name and contact match');
  Check(ncb_beacon_key(b2, @key2[0]) = 1, 'the server key is present');
  Check(CompareByte(key1, key2, 32) = 0, 'the server key matches');

  ncb_beacon_free(b1);
  ncb_beacon_free(b2);
end;

{ ---- 4. Auth: framer round trip, signed digest ---- }

procedure AuthDemo;
var
  a: TNcbAuth;
  f: TNcbFramer;
  msg, framed, got: RawByteString;
  sid, pk, d1, d2, d3: array[0..31] of cuint8;
  i: longint;
  n: clong;
begin
  writeln('4. auth: framed messages and the signed digest');

  a := ncb_auth_new;
  Check(a <> nil, 'created an auth object');

  msg := 'login step one';
  framed := NcbFrame(msg);
  Check(Length(framed) = Length(msg) + 2, 'frame adds a two-byte length prefix');

  f := ncb_framer_new(512);
  Check(f <> nil, 'created a framer');
  if f <> nil then begin
    Check(ncb_framer_push(f, Pointer(framed), Length(framed)) = NC_AUTH_OK,
          'pushed one framed message');
    n := NcbFramerNext(f, got);
    Check((n = Length(msg)) and (got = msg), 'framer returns the original message');
    n := NcbFramerNext(f, got);
    Check(n = 0, 'no further message is pending');
    ncb_framer_free(f);
  end;

  for i := 0 to 31 do begin
    sid[i] := 9;
    pk[i] := 1;
  end;
  ncb_auth_signed_digest(@d1[0], @sid[0], 'alice', @pk[0]);
  ncb_auth_signed_digest(@d2[0], @sid[0], 'alice', @pk[0]);
  ncb_auth_signed_digest(@d3[0], @sid[0], 'bob', @pk[0]);
  Check(CompareByte(d1, d2, 32) = 0, 'signed digest is deterministic');
  Check(CompareByte(d1, d3, 32) <> 0, 'signed digest depends on the user name');

  ncb_auth_free(a);
end;

{ ---- 5. Sizing: defaults, footprint, and a sized open ---- }

procedure SizingDemo;
var
  poolBufs, maxChan: cint;
  maxMsg: csize_t;
  footDefault, footSized: csize_t;
  c: TNcbConn;
begin
  writeln('5. sizing: query the defaults, size a connection explicitly');

  { Read the built-in defaults, then confirm each one is positive. }
  ncb_sizing_default(@poolBufs, @maxMsg, @maxChan);
  Check((poolBufs > 0) and (maxMsg > 0) and (maxChan > 0),
        'sizing defaults are all positive');

  { A zero field means "use the default", so the two footprints agree. }
  footDefault := ncb_footprint(0, 0, 0);
  footSized := ncb_footprint(poolBufs, maxMsg, maxChan);
  Check(footDefault > 0, 'the default sizing has a positive footprint');
  Check(footDefault = footSized, 'zero fields fall back to the defaults');

  { A sized open with explicit, smaller limits still produces a connection. }
  c := ncb_open_sized(0, 8, 1024, 4);
  Check(c <> nil, 'opened a connection with an explicit sizing');
  if c <> nil then ncb_close(c);
end;

{ ---- 6. NAT helpers: a STUN request and a room code round trip ---- }

procedure NatDemo;
var
  addr, decoded: TNcbAddr;
  code, again: string;
  req: array[0..NCB_STUN_RESP_MAX - 1] of cuint8;
  txn: array[0..NCB_STUN_TXN_LEN - 1] of cuint8;
  i: longint;
  n: clong;
begin
  writeln('6. nat: build a STUN request, round trip a room code');

  { A binding request is exactly NCB_STUN_REQUEST_LEN bytes. The transaction
    id would be random in real use; a fixed one is fine for a length check. }
  for i := 0 to NCB_STUN_TXN_LEN - 1 do
    txn[i] := i + 1;
  n := ncb_stun_build_request(@req[0], csize_t(SizeOf(req)), @txn[0]);
  Check(n = NCB_STUN_REQUEST_LEN, 'STUN request is the fixed length');

  { Encode an IPv4 address as a room code, decode it, and encode again. The
    two codes agree when the address survived the round trip. }
  addr := MakeAddr(25565);
  decoded := ncb_addr_new;
  code := NcbRoomcodeEncode(addr);
  Check(Length(code) = NCB_ROOMCODE_STRLEN, 'room code has the dashed length');
  Check(ncb_roomcode_decode(PAnsiChar(AnsiString(code)), decoded) = NCB_OK,
        'room code decodes back');
  again := NcbRoomcodeEncode(decoded);
  Check((again <> '') and (again = code), 'the address survived the round trip');

  ncb_addr_free(addr);
  ncb_addr_free(decoded);
end;

{ ---- 7. Reach: derive a session, cross a punch with its ack ---- }

procedure ReachDemo;
var
  addrA, addrB, peerOut: TNcbAddr;
  sA, sB: TNcbReach;
  pkt: array[0..NCB_REACH_PACKET_LEN - 1] of cuint8;
  n: clong;
  roleA, roleB: cint;
begin
  writeln('7. reach: derive a session, cross a punch with its ack');

  addrA := MakeAddr(25565);
  addrB := MakeAddr(25566);
  sA := ncb_reach_new;
  sB := ncb_reach_new;
  peerOut := ncb_addr_new;

  { Both sides derive from the same pair, in either order, and agree. }
  Check(ncb_reach_session(sA, addrA, addrB) = NCB_OK, 'side A derived a session');
  Check(ncb_reach_session(sB, addrB, addrA) = NCB_OK, 'side B derived a session');

  { Exactly one side is the client, so the two roles must differ. }
  roleA := ncb_reach_role(sA);
  roleB := ncb_reach_role(sB);
  Check(((roleA = NCB_REACH_ROLE_CLIENT) and (roleB = NCB_REACH_ROLE_SERVER)) or
        ((roleA = NCB_REACH_ROLE_SERVER) and (roleB = NCB_REACH_ROLE_CLIENT)),
        'the two peers take opposite roles');

  { A fires a punch; B classifies it as a punch. }
  n := ncb_reach_build(@pkt[0], csize_t(SizeOf(pkt)), sA, NCB_REACH_PUNCH);
  Check(n = NCB_REACH_PACKET_LEN, 'a punch is the fixed length');
  Check(ncb_reach_parse(sB, @pkt[0], csize_t(n)) = NCB_REACH_PUNCH,
        'the peer classifies the punch');

  { B answers with an ack, which A classifies as an ack. }
  n := ncb_reach_build(@pkt[0], csize_t(SizeOf(pkt)), sB, NCB_REACH_PUNCH_ACK);
  Check(ncb_reach_parse(sA, @pkt[0], csize_t(n)) = NCB_REACH_PUNCH_ACK,
        'the punch-ack completes the round trip');

  { The session names the address to connect toward. }
  ncb_reach_peer(sA, peerOut);
  Check(NcbRoomcodeEncode(peerOut) = NcbRoomcodeEncode(addrB),
        'the session points at the peer address');

  ncb_addr_free(addrA);
  ncb_addr_free(addrB);
  ncb_addr_free(peerOut);
  ncb_reach_free(sA);
  ncb_reach_free(sB);
end;

{ ---- 8. WebSocket: handshake round trip, then a framed message ---- }

procedure WsDemo;
var
  key: array[0..NCB_WS_KEY_LEN - 1] of cuint8;
  expect: array[0..NCB_WS_ACCEPT_LEN - 1] of AnsiChar;
  req, resp: array[0..1023] of AnsiChar;
  reqLen, respLen, frameLen, parsed: clong;
  frame: array[0..255] of cuint8;
  mask: array[0..3] of cuint8;
  payload, got: RawByteString;
  opcode, fin: cint;
  payOff, payLen: csize_t;
  i: longint;
begin
  writeln('8. websocket: handshake round trip, then a framed message');

  { Client builds the upgrade request and the accept value it expects back. }
  for i := 0 to NCB_WS_KEY_LEN - 1 do
    key[i] := i + 1;
  reqLen := ncb_ws_client_request(@req[0], csize_t(SizeOf(req)), 'example.com',
                                  '/ws', @key[0], @expect[0]);
  Check(reqLen > 0, 'client built an upgrade request');

  { Server accepts it and writes the 101 response. }
  respLen := ncb_ws_accept(@req[0], csize_t(reqLen), @resp[0], csize_t(SizeOf(resp)));
  Check(respLen > 0, 'server accepted the upgrade');

  { Client verifies the reply against the value it kept. }
  Check(ncb_ws_client_verify(@resp[0], csize_t(respLen), @expect[0]) = 1,
        'client verified the server reply');

  { Client masks one binary frame; the server parses and unmasks it. }
  payload := 'a netchan datagram';
  for i := 0 to 3 do
    mask[i] := (i + 1) * 17;
  frameLen := ncb_ws_frame_build(@frame[0], csize_t(SizeOf(frame)), NCB_WS_BINARY,
                                 Pointer(payload), csize_t(Length(payload)), @mask[0]);
  Check(frameLen > 0, 'client built a masked binary frame');

  parsed := ncb_ws_frame_parse(@frame[0], csize_t(frameLen), NCB_WS_SERVER,
                               @opcode, @fin, @payOff, @payLen);
  Check(parsed = frameLen, 'server parsed the whole frame');
  Check((opcode = NCB_WS_BINARY) and (fin = 1), 'it is a final binary frame');
  SetLength(got, payLen);
  if payLen > 0 then
    Move(frame[payOff], got[1], payLen);
  Check(got = payload, 'the unmasked payload matches what was sent');
end;

{ ---- 9. Server: admit a client behind the cookie challenge ---- }

procedure ServerDemo;
var
  srv: TNcbServer;
  cl, peer: TNcbConn;
  ev: TNcbEvent;
  ca, sa, scratch: TNcbAddr;
  pkt: RawByteString;
  it: longint;
  moved, sawConnected: boolean;
begin
  writeln('9. server: admit a client behind the cookie challenge');

  { All-zero configuration takes every default (64 peers, core sizing). }
  srv := ncb_server_create(0, 0, 0, 0, 0, 0, 0);
  Check(srv <> nil, 'created a pooled server');
  if srv = nil then
    exit;

  cl := ncb_open(0);
  ev := ncb_event_new;
  ca := MakeAddr(40000);   { the client address the server sees }
  sa := MakeAddr(20000);   { the server address the client dials }
  scratch := ncb_addr_new;

  Check(ncb_server_peer_count(srv) = 0, 'a fresh server has no peers');

  { Cold INIT, challenge, cookie INIT, accept, over a loopback pump. }
  ncb_connect(cl, sa);
  for it := 1 to 16 do begin
    moved := false;
    repeat
      pkt := NcbSendNext(cl, scratch, NextNowMs);
      if pkt <> '' then begin
        ncb_server_feed(srv, Pointer(pkt), csize_t(Length(pkt)), ca, clockMs);
        moved := true;
      end;
    until pkt = '';
    repeat
      pkt := NcbServerSendNext(srv, scratch, NextNowMs);
      if pkt <> '' then begin
        NcbFeedBytes(cl, pkt, sa, clockMs);
        moved := true;
      end;
    until pkt = '';
    if not moved then
      break;
  end;

  Check(ncb_server_peer_count(srv) = 1, 'the client was admitted');
  Check(ncb_state(cl) = NETCHAN_STATE_CONNECTED, 'the client reached CONNECTED');

  { The server reports its new peer through its own poll. The peer connection
    belongs to the server pool, so the demo never closes it. }
  sawConnected := false;
  peer := nil;
  while ncb_server_poll(srv, @peer, ev) = 1 do
    if ncb_event_type(ev) = NETCHAN_EV_CONNECTED then
      sawConnected := true;
  Check(sawConnected, 'the server polled a CONNECTED event for the peer');

  ncb_event_free(ev);
  ncb_addr_free(scratch);
  ncb_addr_free(ca);
  ncb_addr_free(sa);
  ncb_close(cl);
  ncb_server_destroy(srv);
end;

{ ---- Main ---- }

begin
  failures := 0;
  clockMs := 0;

  writeln('netchan ', string(ncb_version_string), ': Free Pascal binding walkthrough');
  Check(ncb_version() > 0, 'shim reports a version');

  CoreDemo;
  CryptoDemo;
  BeaconDemo;
  AuthDemo;
  SizingDemo;
  NatDemo;
  ReachDemo;
  WsDemo;
  ServerDemo;

  writeln;
  if failures > 0 then begin
    writeln(failures, ' check(s) failed');
    Halt(1);
  end;
  writeln('ok: core, crypto, beacon, auth, sizing, nat, reach, ws and server checks passed');
end.
