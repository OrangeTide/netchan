/* netchan_noreasm_test.c : the NETCHAN_NO_REASSEMBLY build of the core.
 *
 * The option changes the connection layout (the per-channel fragment slots are
 * compiled out), so a test cannot link the normally-built netchan_core and see
 * the smaller struct. This translation unit compiles the core itself with the
 * option on, which both proves the compile-out builds and lets the test drive
 * it. The two halves are pumped over an in-process loopback, like the other
 * socketless core tests. */

#define NETCHAN_NO_REASSEMBLY
#include "netchan.c"

#include <stdio.h>

static int tests_run;
static int tests_passed;

#define TEST(name) \
    do { tests_run++; printf("  %-50s ", #name); fflush(stdout); } while (0)
#define PASS() do { tests_passed++; printf("OK\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return; } while (0)
#define CHECK(cond, msg) do { if (!(cond)) FAIL(msg); } while (0)

static uint32_t g_now;

static struct nc_addr
make_addr(uint32_t ip, uint16_t port)
{
    struct nc_addr a;
    memset(&a, 0, sizeof(a));
    a.len = 7;
    a.a[0] = 4;
    a.a[1] = (ip >> 24) & 0xff; a.a[2] = (ip >> 16) & 0xff;
    a.a[3] = (ip >> 8) & 0xff;  a.a[4] = ip & 0xff;
    a.a[5] = (port >> 8) & 0xff; a.a[6] = port & 0xff;
    return a;
}

/* Deliver everything queued on one side to the other, repeated until quiet. */
static void
pump(struct netchan_conn *from, struct netchan_conn *to,
     const struct nc_addr *from_addr)
{
    uint8_t buf[2048];
    struct nc_addr dst;
    size_t n;

    while ((n = netchan_send_next(from, buf, sizeof(buf), &dst, g_now)) > 0)
        netchan_feed(to, buf, n, from_addr, g_now);
}

static void
establish(struct netchan_conn *client, struct netchan_conn *server,
          const struct nc_addr *caddr, const struct nc_addr *saddr)
{
    struct netchan_event ev;

    netchan_connect(client, saddr);
    pump(client, server, caddr);
    netchan_accept(server);
    while (netchan_poll(server, &ev)) { /* drain */ }
    pump(server, client, saddr);
    while (netchan_poll(client, &ev)) { /* drain */ }
}

/* Open a matching send/recv channel pair and return the server's receive end. */
static struct netchan_chan *
open_pair(struct netchan_conn *client, struct netchan_conn *server,
          const struct nc_addr *caddr, const struct nc_addr *saddr,
          int type, struct netchan_chan **client_send)
{
    struct netchan_event ev;
    struct netchan_chan *cs, *srv = NULL;

    cs = netchan_chan_open(client, type, NETCHAN_DIR_SEND, "f");
    pump(client, server, caddr);
    pump(server, client, saddr);
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_CHAN_OPEN && ev.ch)
            srv = ev.ch;
    while (netchan_poll(client, &ev)) { /* drain */ }
    pump(client, server, caddr);        /* window update settles the send side */
    pump(server, client, saddr);
    while (netchan_poll(client, &ev)) { /* drain */ }
    *client_send = cs;
    return srv;
}

/* A single-datagram message still crosses when reassembly is compiled out. */
static void
test_single_datagram_delivers(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 11000);
    struct nc_addr saddr = make_addr(0x7f000001, 21000);
    struct netchan_event ev;
    struct netchan_chan *cs, *srv;
    const char *msg = "small";
    char buf[64];
    int rd;

    TEST(single_datagram_delivers);
    CHECK(client && server, "alloc failed");
    establish(client, server, &caddr, &saddr);

    srv = open_pair(client, server, &caddr, &saddr, NETCHAN_RELIABLE, &cs);
    CHECK(cs && srv, "channel pair failed");

    CHECK(netchan_chan_write(cs, msg, strlen(msg)) == (int)strlen(msg), "write failed");
    pump(client, server, &caddr);
    pump(server, client, &saddr);

    rd = -1;
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DATA && ev.ch)
            rd = netchan_chan_read(ev.ch, buf, sizeof(buf));
    CHECK(rd == (int)strlen(msg) && memcmp(buf, msg, rd) == 0, "single datagram lost");
    CHECK(netchan_frags_dropped(server) == 0, "a single datagram was counted as a drop");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* A fragmented message is dropped and counted, never reassembled. The sender
 * still fragments (that path is independent of the option); the receiver drops
 * each fragment. A small MTU on the sender forces the split. */
static void
test_fragmented_message_dropped(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 12000);
    struct nc_addr saddr = make_addr(0x7f000001, 22000);
    struct netchan_cfg cfg;
    struct netchan_event ev;
    struct netchan_chan *cs, *srv;
    uint8_t msg[200];
    char buf[256];
    int got = 0;
    size_t i;

    TEST(fragmented_message_dropped);
    CHECK(client && server, "alloc failed");

    /* A small MTU so max_frag_payload is well under the message size. It must
     * still carry the handshake and a one-character channel-open frame. */
    netchan_cfg_default(&cfg);
    cfg.mtu = 80;
    netchan_config(client, &cfg);

    establish(client, server, &caddr, &saddr);
    srv = open_pair(client, server, &caddr, &saddr, NETCHAN_UNRELIABLE, &cs);
    CHECK(cs && srv, "channel pair failed");

    for (i = 0; i < sizeof(msg); i++)
        msg[i] = (uint8_t)i;
    CHECK(netchan_chan_write(cs, msg, sizeof(msg)) == (int)sizeof(msg), "write failed");
    pump(client, server, &caddr);
    pump(server, client, &saddr);

    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DATA && ev.ch &&
            netchan_chan_read(ev.ch, buf, sizeof(buf)) > 0)
            got = 1;

    CHECK(!got, "a fragmented message was delivered with reassembly off");
    CHECK(netchan_frags_dropped(server) > 0, "no dropped fragments were counted");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

int
main(void)
{
    printf("netchan no-reassembly tests:\n");
    test_single_datagram_delivers();
    test_fragmented_message_dropped();
    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return tests_passed == tests_run ? 0 : 1;
}
