/* h_core_gating.c : reproduce the frame role/state gating gaps (core H-007,
 * H-009, H-012, H-015).
 *
 * Each check feeds a crafted frame or config into a connection in a state that
 * must reject or ignore it. On the fixed tree every check passes and the
 * program prints "survived". On a tree missing any fix the matching check
 * prints a diagnostic and the program returns non-zero.
 *
 *   H-007  an ACK cannot retire an outgoing entry that was never sent.
 *   H-009  an ACCEPT cannot revive a NEW or CLOSED client; a REDIRECT fed to a
 *          server object queues no event; a CHANNEL_OPEN is ignored unless the
 *          connection is CONNECTED.
 *   H-012  netchan_config clamps a tiny mtu to the floor.
 *   H-015  a CHANNEL_OPEN with an out-of-range direction opens no channel.
 */
#include "netchan.c"
#include <stdio.h>

static int fails;

static void
check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        fails++;
    }
}

/* H-007: write one reliable message but never send it, then feed an ACK that
 * names its sequence. The entry has attempts 0, so it must not be retired. */
static void
check_h007(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_chan *ch;
    uint8_t ack[4];

    if (!c) { printf("open failed\n"); fails++; return; }
    ch = chan_new(c, 2, NETCHAN_RELIABLE, NETCHAN_DIR_SEND, 0, "x");
    if (!ch) { printf("chan failed\n"); fails++; netchan_close(c); return; }

    netchan_chan_write(ch, "a", 1);   /* seq 0, attempts 0, not transmitted */
    ack[0] = NC_FRAME_ACK; ack[1] = 2;
    wr16(ack + 2, 0);                 /* ACK seq 0 */
    process_ack(c, ack, 4);
    check(ch->msgs_acked == 0, "H-007 ACK retired an unsent entry");
    netchan_close(c);
}

/* H-009: an ACCEPT must only drive a client that is mid-handshake. In NEW or
 * CLOSED it must be ignored. */
static void
check_h009_accept(void)
{
    struct netchan_conn *c = netchan_open(0);
    uint8_t f[10];

    if (!c) { printf("open failed\n"); fails++; return; }
    f[0] = NC_FRAME_CONNECT_ACCEPT;
    wr32(f + 1, 1234);
    f[5] = 0;
    wr32(f + 6, 1000);

    c->state = NETCHAN_STATE_NEW;
    process_connect_accept(c, f, 10);
    check(c->state == NETCHAN_STATE_NEW, "H-009 ACCEPT revived a NEW client");
    check(c->ev_head == c->ev_tail, "H-009 ACCEPT queued an event in NEW");

    c->state = NETCHAN_STATE_CLOSED;
    c->ev_head = c->ev_tail = 0;
    process_connect_accept(c, f, 10);
    check(c->state == NETCHAN_STATE_CLOSED,
          "H-009 ACCEPT revived a CLOSED client");
    netchan_close(c);
}

/* H-009: a REDIRECT fed to a server object must queue no event. */
static void
check_h009_redirect(void)
{
    struct netchan_conn *c = netchan_open(1);   /* server */
    uint8_t f[12];

    if (!c) { printf("open failed\n"); fails++; return; }
    c->state = NETCHAN_STATE_CONNECTED;
    c->ev_head = c->ev_tail = 0;
    f[0] = NC_FRAME_CONNECT_REDIRECT;
    wr32(f + 1, 9);
    f[5] = 4;                       /* IPv4 */
    f[6] = 10; f[7] = 0; f[8] = 0; f[9] = 1;
    wr16(f + 10, 5000);
    process_connect_redirect(c, f, 12);
    check(c->ev_head == c->ev_tail,
          "H-009 REDIRECT queued an event on a server object");
    netchan_close(c);
}

/* H-009: a CHANNEL_OPEN must be ignored unless the connection is CONNECTED. */
static void
check_h009_chanopen(void)
{
    struct netchan_conn *c = netchan_open(1);
    uint8_t f[5];

    if (!c) { printf("open failed\n"); fails++; return; }
    c->state = NETCHAN_STATE_NEW;
    f[0] = NC_FRAME_CHANNEL_OPEN;
    f[1] = 4;                       /* chan id */
    f[2] = NETCHAN_RELIABLE;
    f[3] = NETCHAN_DIR_SEND;
    f[4] = 0;                       /* no content type */
    process_channel_open(c, f, 5);
    check(c->channels[4] == NULL,
          "H-009 CHANNEL_OPEN opened a channel in NEW");
    netchan_close(c);
}

/* H-012: a tiny mtu must be clamped to the floor so the fragment arithmetic
 * cannot wrap. */
static void
check_h012(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_cfg cfg;

    if (!c) { printf("open failed\n"); fails++; return; }
    netchan_cfg_default(&cfg);
    cfg.mtu = 10;
    netchan_config(c, &cfg);
    check(c->cfg.mtu >= NC_MIN_MTU, "H-012 a tiny mtu was not clamped");
    netchan_close(c);
}

/* H-015: a CHANNEL_OPEN with a direction outside {SEND, RECV} must open no
 * channel. */
static void
check_h015(void)
{
    struct netchan_conn *c = netchan_open(1);
    uint8_t f[5];

    if (!c) { printf("open failed\n"); fails++; return; }
    c->state = NETCHAN_STATE_CONNECTED;
    f[0] = NC_FRAME_CHANNEL_OPEN;
    f[1] = 5;
    f[2] = NETCHAN_RELIABLE;
    f[3] = 7;                       /* out-of-range direction */
    f[4] = 0;
    process_channel_open(c, f, 5);
    check(c->channels[5] == NULL,
          "H-015 CHANNEL_OPEN with bad direction opened a channel");
    netchan_close(c);
}

int
main(void)
{
    check_h007();
    check_h009_accept();
    check_h009_redirect();
    check_h009_chanopen();
    check_h012();
    check_h015();

    if (fails == 0) {
        printf("survived\n");
        return 0;
    }
    printf("%d check(s) failed\n", fails);
    return 1;
}
