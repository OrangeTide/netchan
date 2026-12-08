/* h_core_resource.c : reproduce the receive-side resource and sequence findings
 * (core H-005, H-006, H-008, H-016).
 *
 * Each check drives the real netchan state machine and prints a diagnostic on
 * failure. On the fixed tree every check passes and the program prints
 * "survived".
 *
 *   H-005  a partial fragment reassembly is reaped after it goes idle, so four
 *          stuck partials do not pin every frag slot forever.
 *   H-006  out-of-order reliable frames cannot drain the whole pool; the local
 *          send path keeps at least half the buffers.
 *   H-008  at the 16-bit sequence wrap the ACK reports 65535, not 0.
 *   H-016  a stream channel is retransmitted when its ACK is lost.
 */
#include "netchan.c"
#include <stdio.h>
#include <string.h>

static int fails;

static void
check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        fails++;
    }
}

/* Build a one-byte DATA frame into f, return its length. */
static size_t
data_frame(uint8_t *f, uint8_t chan, uint16_t seq, uint8_t frag_idx,
           uint8_t frag_total, uint8_t payload)
{
    f[0] = NC_FRAME_DATA;
    f[1] = chan;
    wr16(f + 2, seq);
    wr16(f + 4, 1);
    f[6] = frag_idx;
    f[7] = frag_total;
    f[8] = payload;
    return 9;
}

/* H-008: deliver seq 0..65535 in order (draining each), then feed a duplicate
 * of 65535. The ACK must report 65535 after the wrap, not 0. */
static void
check_h008(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_chan *ch;
    uint8_t f[9], out[8];
    int i;

    if (!c) { printf("open failed\n"); fails++; return; }
    ch = chan_new(c, 3, NETCHAN_RELIABLE, NETCHAN_DIR_RECV, 1, "x");
    if (!ch) { printf("chan failed\n"); fails++; netchan_close(c); return; }

    for (i = 0; i < 65536; i++) {
        data_frame(f, 3, (uint16_t)i, 0, 1, (uint8_t)i);
        process_data(c, f, 9);
        while (netchan_chan_read(ch, out, sizeof(out)) > 0)
            ;  /* drain so the ring never fills (H-002 backpressure) */
    }
    check(ch->recv_seq == 0, "H-008 recv_seq did not wrap to 0");

    data_frame(f, 3, 65535, 0, 1, 0);   /* duplicate of the last sequence */
    process_data(c, f, 9);
    check(ch->ack_seq == 65535, "H-008 ACK reported the wrong seq at wrap");
    netchan_close(c);
}

/* H-006: feed 63 out-of-order reliable frames to a receiver, then attempt 32
 * writes on a separate sender channel. At least half the pool must stay free
 * for the writes. */
static void
check_h006(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_chan *rx, *tx;
    uint8_t f[9];
    int i, ok_writes = 0;

    if (!c) { printf("open failed\n"); fails++; return; }
    rx = chan_new(c, 3, NETCHAN_RELIABLE, NETCHAN_DIR_RECV, 1, "x");
    tx = chan_new(c, 5, NETCHAN_RELIABLE, NETCHAN_DIR_SEND, 0, "y");
    if (!rx || !tx) { printf("chan failed\n"); fails++; netchan_close(c); return; }

    for (i = 1; i <= 63; i++) {         /* seq 1..63, recv_seq stays 0 */
        data_frame(f, 3, (uint16_t)i, 0, 1, (uint8_t)i);
        process_data(c, f, 9);
    }
    for (i = 0; i < 32; i++) {
        if (netchan_chan_write(tx, "z", 1) == 1)
            ok_writes++;
    }
    check(ok_writes >= c->pool_bufs / 2,
          "H-006 reorder buffering starved the send pool");
    netchan_close(c);
}

/* H-005: fill all four frag slots with partial reassemblies, let them go idle,
 * service past the timeout, then deliver a fresh complete fragmented message in
 * order. Its delivery proves the stale partials were reaped. */
static void
check_h005(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_chan *ch;
    uint8_t f[9];
    int i;

    if (!c) { printf("open failed\n"); fails++; return; }
    ch = chan_new(c, 3, NETCHAN_RELIABLE, NETCHAN_DIR_RECV, 1, "x");
    if (!ch) { printf("chan failed\n"); fails++; netchan_close(c); return; }

    c->now_ms = 1000;
    for (i = 1; i <= 4; i++) {          /* seqs 1..4: fragment 0 only */
        data_frame(f, 3, (uint16_t)i, 0, 2, (uint8_t)i);
        process_data(c, f, 9);
    }
    /* A complete in-order message at seq 0 cannot get a frag slot yet. */
    data_frame(f, 3, 0, 0, 2, 0xa0);
    process_data(c, f, 9);
    data_frame(f, 3, 0, 1, 2, 0xa1);
    process_data(c, f, 9);
    check(ch->recv_seq == 0, "H-005 seq 0 delivered before the reaper ran");

    netchan_service(c, 1000 + NC_FRAG_TIMEOUT_MS + 1);  /* reap the partials */

    data_frame(f, 3, 0, 0, 2, 0xb0);
    process_data(c, f, 9);
    data_frame(f, 3, 0, 1, 2, 0xb1);
    process_data(c, f, 9);
    check(ch->recv_seq == 1, "H-005 a fresh message never reassembled");
    netchan_close(c);
}

/* H-016: write to a stream channel, transmit it, then service past the
 * retransmit timeout with the ACK never arriving. The entry must be
 * retransmitted. */
static void
check_h016(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_chan *ch;
    uint8_t buf[256];
    struct nc_addr to;
    size_t n;

    if (!c) { printf("open failed\n"); fails++; return; }
    c->state = NETCHAN_STATE_CONNECTED;
    ch = chan_new(c, 4, NETCHAN_STREAM, NETCHAN_DIR_SEND, 0, "s");
    if (!ch) { printf("chan failed\n"); fails++; netchan_close(c); return; }
    ch->state = 1;                      /* accepted */
    ch->send_window = 65535;

    check(netchan_chan_write(ch, "hello", 5) == 5, "H-016 stream write failed");
    n = netchan_send_next(c, buf, sizeof(buf), &to, 1);   /* sent_ms = 1 */
    check(n > 0, "H-016 stream data was never sent");

    /* ACK dropped: advance well past the first retransmit timeout. */
    netchan_service(c, 1 + NC_MAX_RT_MS + 1);
    check(ch->retransmissions > 0, "H-016 stream channel was not retransmitted");
    netchan_close(c);
}

int
main(void)
{
    check_h005();
    check_h006();
    check_h008();
    check_h016();

    if (fails == 0) {
        printf("survived\n");
        return 0;
    }
    printf("%d check(s) failed\n", fails);
    return 1;
}
