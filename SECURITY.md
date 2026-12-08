# Security policy

## Reporting a vulnerability

Please report a suspected vulnerability privately, not in a public issue or
pull request.

Use GitHub's private vulnerability reporting for this repository: open the
**Security** tab and choose **Report a vulnerability**. That channel is private
to the maintainers and keeps the details out of public view until a fix is
ready.

When you report, please leave personal data out of the report. A proof of
concept does not need your name, your email address, or any real account
identifiers to be useful. Describe the issue, the affected version or commit,
and the steps to reproduce.

## Scope

netchan is a protocol library. The application owns the socket and the event
loop and feeds datagrams in, so the security-relevant surface is the parsing of
untrusted bytes: the core wire parser reachable from `netchan_feed`, the server
admission layer (`nc_server`), the encryption decorator (`nc_crypto`), the
WebSocket codec (`nc_ws`), and the auxiliary packet parsers (discovery, NAT,
reach, auth, keystore).

A reproducible memory-safety fault, a bypass of the admission cookie or the
encryption, or a parser that a crafted datagram can crash or make write out of
bounds, is in scope. The repository also keeps a running record of what is known
about its own safety in `HARDEN.md`; a report that matches an already-recorded
finding is still welcome, and will be tied to that finding's id.

## Versions

There is no long-term support branch. Fixes land on `main`. The wire format can
change incompatibly between minor versions, because a game ships its client and
server together; see `CHANGELOG.md`.
