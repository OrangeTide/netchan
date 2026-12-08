---
title: Architecture
weight: 2
abstract: The seam that lets one object file run over UDP, a WebSocket, or an encrypted tunnel.
category: manual
---

The protocol core never names a socket. A received datagram enters through `netchan_feed()` and an outgoing one leaves through `netchan_send_next()`, each tagged with an opaque `struct nc_addr` that the core copies and compares but never interprets. Everything below that line, the socket, the address family, the encryption, is the caller's to provide.

That single seam is what lets the same core serve every transport. The layers stack, and each builds without the ones above it.

      application
          |
       netchan        reliable ordered delivery, channels, flow control   (src/)
          |
      nc_crypto       X25519 + XChaCha20-Poly1305, optional                (crypto/)
          |
       nc_udp         the only file that has ever heard of sockaddr        (transport/)
          |
      the network

Encryption is a decorator. `nc_crypto` seals a datagram on its way out and opens it on the way in, and the core never learns it happened. Authentication is a conversation carried on an ordinary reliable channel, so the core does not know that either. netchan has no login primitive; a login is messages the application sends like any other.

A connection moves through a small state machine. It opens with a handshake, reaches `CONNECTED` where channels carry data, and ends either by an explicit disconnect or by the idle timeout.

![states](states.svg)

## Trust model

The plaintext core does not authenticate or encrypt anything. A connection is identified by a 32-bit id that travels in every datagram header in the clear, and the core accepts a frame on the strength of that id alone. Treat it as a bearer token: anyone who can read one datagram learns the id. Confidentiality, integrity, and authentication of peers are the `nc_crypto` decorator's job. Any deployment that faces untrusted peers must run the connection sealed by `nc_crypto`. The core cannot check that the decorator is present, so this is a contract the application keeps, not a guard the core enforces.

Connection migration has one extra safeguard that does not need the decorator. Moving a session to a new source address requires a keyed proof over a challenge nonce, using a per-connection secret exchanged once during the handshake. This stops a party that has seen only a mid-session datagram, so it knows the id but not the secret, from moving the session to itself. It does not help against an observer who also saw the handshake, and it is not a substitute for `nc_crypto`. See `HARDEN/DESIGN-migration-key.md`.

