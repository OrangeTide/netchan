---
title: Language bindings
weight: 18
abstract: Driving netchan from Lua and Free Pascal through one shared C shim, and how each language names the same surface.
category: manual
---

netchan ships bindings for two languages: a Lua module and a Free Pascal unit. Both sit on one flat C shim, `bindings/netchan_bind.c`, so there is a single surface to keep in step with the libraries rather than two. The shim wraps every netchan object that is passed by value in an opaque handle the binding never has to lay out, and routes C callbacks back through a stored function pointer. Its functions all carry the `ncb_` prefix and return `NCB_OK` (0) or `NCB_ERR` (-1) where a status is meaningful.

The [bindings reference](../bindings-reference/) lists every shim function, generated from the shim header so it cannot drift. This page is the guide to it: what the bindings cover, how to build them, and how each language spells the same calls.

## What the bindings cover

The full surface of the shim: the protocol core (connections, channels, events, statistics, explicit memory sizing, configuration, and addresses built from a host and port), the encrypted transport, service discovery, the key and password files, the login conversation on both sides, the NAT helpers, hole punching, the WebSocket codec, and the multi-peer server front end. Every C API documented in the [API reference](../api/) has a binding, as does each sibling library the manual describes.

The application still owns its socket. The core takes datagrams in through a feed call and hands them out through a send-next call, exactly as it does from C. The bundled examples wire two connections together in one process, so they need no socket at all.

## Building

Both bindings are off by default. The parent build turns on `-fPIC` for the whole tree only when one is enabled, so build a binding in its own variant or from a clean tree rather than on top of a plain build:

```
make NETCHAN_LUA=1 VARIANT=shared run-tests      # the Lua module
make NETCHAN_PASCAL=1 VARIANT=shared run-tests   # the Free Pascal unit
```

The shim is built once as a shared object, `libnetchan_c.so`, that both bindings load.

## Lua

`require("netchan")` returns the module. A handle is a userdata with a metatable: a connection, channel, address, crypto session, beacon, auth conversation, framer, reach session, or server. Methods hang off the handle, and the functions that make a handle or stand alone are module fields. A handle that owns memory frees it from its `__gc`, so a script does not have to.

Packet bytes cross as Lua strings. A call that produces a datagram returns a string, or `nil` when nothing is pending; a call that consumes one takes a string. Constants such as `nc.RELIABLE`, `nc.DIR_SEND`, `nc.STATE_CONNECTED`, and `nc.OK` are module fields.

```lua
local nc = require("netchan")

local client = nc.open(0)        -- a client-role connection
local server = nc.open(1)        -- a server-role connection
local saddr  = nc.addr("game.example.com", 20000)

client:connect(saddr)
-- The application owns the socket. Move each datagram the client wants to
-- send into the server, and each reply back, on your own clock:
local data = client:send_next(now())   -- a string, or nil when idle
if data then server:feed(data, caddr, now()) end

local tx = client:chan_open(nc.RELIABLE, nc.DIR_SEND, "chat")
tx:write("hello, netchan")
```

`bindings/lua/test.lua` is a worked smoke test that exercises every section end to end.

## Free Pascal

`uses netchan;` brings in the unit. Each shim function is declared as an external with its exact C name, so `ncb_open`, `ncb_connect`, and `ncb_chan_write` are called as written. Handles are opaque pointer types, `TNcbConn`, `TNcbChan`, `TNcbCrypto`, and the rest, that the caller passes around without ever dereferencing. The caller creates and frees a handle through the matching `ncb_*_new` and `ncb_*_free` pair; a connection and a channel instead close through their own calls, as in C.

For the calls that move raw bytes, the unit adds a thin `RawByteString` helper beside the external, so a program works in Pascal strings rather than pointer and length pairs. `NcbSendNext` returns the next datagram as a `RawByteString` (empty when idle); `NcbFeedBytes` takes one; `NcbChanWrite` and `NcbChanRead` carry channel payloads; `NcbCryptoSeal` and `NcbCryptoOpen`, `NcbFrame` and `NcbFramerNext`, `NcbRoomcodeEncode`, and `NcbServerSendNext` do the same for their areas. `NcbAddrFrom` fills an address from a host string and a port.

```pascal
uses netchan;

var
  client, server: TNcbConn;
  saddr: TNcbAddr;
  tx: TNcbChan;
  data: RawByteString;
begin
  client := ncb_open(0);
  server := ncb_open(1);
  saddr := ncb_addr_new;
  NcbAddrFrom(saddr, 'game.example.com', 20000);

  ncb_connect(client, saddr);
  { The application owns the socket. Move each datagram across yourself. }
  data := NcbSendNext(client, scratch, nowMs);
  if data <> '' then
    NcbFeedBytes(server, data, caddr, nowMs);

  tx := ncb_chan_open(client, NETCHAN_RELIABLE, NETCHAN_DIR_SEND, 'chat');
  NcbChanWrite(tx, 'hello, netchan');
end.
```

`bindings/pascal/nc_demo.pas` is a worked walkthrough that covers the core, crypto, discovery, auth, sizing, the NAT helpers, reach, the WebSocket codec, and the server front end.

## Keeping the three in step

The reference is generated from the shim header, and a build-time check fails if the shim exports a function that either binding does not name. A function added to the shim therefore has to gain a Pascal external and a Lua call before the documentation will build, so the reference never promises a call a binding does not deliver.
