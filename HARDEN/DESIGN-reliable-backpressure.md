# Reliable-channel backpressure (HARDEN H-002)

## The finding

On a reliable channel the receive path advanced `recv_seq` and set the ACK for a
sequence number even when `chan_recv_enqueue` failed to store the message. The
enqueue fails when the receive ring is full, the buffer pool is empty, or the
message is larger than one buffer. The sender then saw the sequence
acknowledged, freed its copy, and never retransmitted: a reliable channel
dropped a message while telling the sender it had arrived.

Two sites had the bug, both ignoring the return of `chan_recv_enqueue`:
- the in-order delivery in `process_data` (the `seq == ch->recv_seq` branch),
- `chan_deliver_reordered`, which flushes buffered out-of-order messages.

## The fix

Treat a failed enqueue as "not received yet", not "received". When the enqueue
fails:
- do not advance `recv_seq`,
- do not raise `NETCHAN_EV_DATA`,
- do not flush the reorder buffer,
- and, because the ACK is `recv_seq - 1`, do not acknowledge the sequence.

Silence is the backpressure signal. The sender's existing retransmit timer
resends the unacknowledged sequence. When the application drains the receive
queue (reads its messages), the retransmit arrives, the enqueue succeeds,
`recv_seq` advances, and any buffered higher sequences flush behind it.

In `chan_deliver_reordered` the same rule means stop at the first slot that
cannot be delivered, leaving it and the ones behind it in place for a later
drain, rather than dropping them and moving on.

## The bound

A reader that never drains cannot be served, and the sender must not retransmit
forever. The bound is the one the protocol already has: the sender gives up
after `NC_MAX_RT_ATTEMPTS` retransmissions and the connection closes on the
idle/retransmit path. So a stalled reader loses its connection, which is loud
and recoverable, rather than losing messages silently, which is neither. In a
normal loop the application drains every tick, well inside the retransmit
interval, so transient fullness resolves without any retransmit at all.

## Why not a NACK or a flow-control window message

The channel already has a window (`recv_window` / `WINDOW_UPDATE`) for steady
flow control. This change is the floor under it: even with a window, a receiver
can momentarily have no buffer, and the safe answer is to not acknowledge rather
than to invent a new control message. Adding a NACK would be a wire change for
no gain over the retransmit the sender already does.

## Falsifier

Feed 64 in-order one-byte reliable messages to a receiver without reading any.
The ring holds 63, so the 64th cannot be stored. After the fix `recv_seq` is 63
and the ACK reports 62 (sequences 0..62 stored, 63 refused); before the fix
`recv_seq` reached 64 and the ACK reported 63, acknowledging the message that
was dropped. See HARDEN/harness/h_core_backpressure.c.
