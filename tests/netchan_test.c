/* netchan_test.c : loopback tests for netchan protocol */

#include "netchan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int tests_run;
static int tests_passed;

#define TEST(name) \
    do { \
        tests_run++; \
        printf("  %-50s ", #name); \
        fflush(stdout); \
    } while (0)

#define PASS() \
    do { \
        tests_passed++; \
        printf("OK\n"); \
    } while (0)

#define FAIL(msg) \
    do { \
        printf("FAIL: %s\n", msg); \
        return; \
    } while (0)

#define CHECK(cond, msg) \
    do { if (!(cond)) FAIL(msg); } while (0)

/* Build a UDP-packed nc_addr (see nc_udp.h) from a host-order IPv4 and port.
 * In these loopback tests the address is only an opaque routing token; no
 * real socket is involved. */
static struct nc_addr
make_addr(uint32_t ip, uint16_t port)
{
    struct nc_addr a;
    memset(&a, 0, sizeof(a));
    a.len = 7;
    a.a[0] = 4;
    a.a[1] = (ip >> 24) & 0xff;
    a.a[2] = (ip >> 16) & 0xff;
    a.a[3] = (ip >> 8) & 0xff;
    a.a[4] = ip & 0xff;
    a.a[5] = (port >> 8) & 0xff;
    a.a[6] = port & 0xff;
    return a;
}

static int
addr_eq(const struct nc_addr *a, const struct nc_addr *b)
{
    return a->len == b->len && memcmp(a->a, b->a, a->len) == 0;
}

/****************************************************************
 * Loopback -- pump packets between client and server
 ****************************************************************/

/* One clock for the whole loopback. netchan now takes the time at every feed,
 * send, and service call, so the helpers read it from here. Most tests never
 * advance it; the ones that exercise timers set it before the call. */
static uint32_t g_now;

static int
pump(struct netchan_conn *from, struct netchan_conn *to,
     const struct nc_addr *from_addr)
{
    uint8_t buf[2048];
    struct nc_addr dst;
    int count = 0;

    for (;;) {
        size_t n = netchan_send_next(from, buf, sizeof(buf), &dst, g_now);
        if (n == 0) break;
        netchan_feed(to, buf, n, from_addr, g_now);
        count++;
    }
    return count;
}

static void
pump_both(struct netchan_conn *client, struct netchan_conn *server,
          const struct nc_addr *client_addr, const struct nc_addr *server_addr)
{
    for (int i = 0; i < 10; i++) {
        int c2s = pump(client, server, client_addr);
        int s2c = pump(server, client, server_addr);
        if (c2s == 0 && s2c == 0) break;
    }
}

/* Pull the next outgoing packet into caller memory instead of delivering it,
 * so a test can drop it, re-deliver it, or inspect it. Returns its length, or
 * 0 when nothing is queued. */
static size_t
grab(struct netchan_conn *from, uint8_t *buf, size_t buflen)
{
    struct nc_addr dst;
    return netchan_send_next(from, buf, buflen, &dst, g_now);
}

/****************************************************************
 * Tests
 ****************************************************************/

/* Bring a client and a server to CONNECTED and drain both CONNECTED events, so
 * a test can start from an established session. */
static void
establish(struct netchan_conn *client, struct netchan_conn *server,
          const struct nc_addr *caddr, const struct nc_addr *saddr)
{
    struct netchan_event ev;

    netchan_connect(client, saddr);
    pump(client, server, caddr);
    netchan_accept(server);
    while (netchan_poll(server, &ev)) { /* drain CONNECTED */ }
    pump(server, client, saddr);
    while (netchan_poll(client, &ev)) { /* drain CONNECTED */ }
}

/* An IPv6 nc_addr (len 19), to exercise the redirect's 24-byte frame form. */
static struct nc_addr
make_addr6(uint16_t port)
{
    struct nc_addr a;
    int i;

    memset(&a, 0, sizeof(a));
    a.len = 19;
    a.a[0] = 6;
    for (i = 0; i < 16; i++)
        a.a[1 + i] = (uint8_t)(i + 1);   /* an arbitrary stable address */
    a.a[17] = (port >> 8) & 0xff;
    a.a[18] = port & 0xff;
    return a;
}

static void
test_redirect_handoff(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct nc_addr target = make_addr(0x0a000005, 30000);
    struct netchan_event ev;
    int got = 0;

    TEST(redirect_handoff);
    CHECK(client && server, "alloc failed");
    establish(client, server, &caddr, &saddr);

    CHECK(netchan_redirect(server, &target, 0xabcd1234) == 0, "redirect refused");
    CHECK(netchan_state(server) == NETCHAN_STATE_REDIRECTING, "server not redirecting");

    pump(server, client, &saddr);
    while (netchan_poll(client, &ev)) {
        if (ev.type == NETCHAN_EV_REDIRECT) {
            got = 1;
            CHECK(addr_eq(&ev.redirect_addr, &target), "wrong redirect address");
            CHECK(ev.redirect_conn_id == 0xabcd1234, "wrong redirect id hint");
        }
    }
    CHECK(got, "client never got the redirect");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_redirect_handoff_v6(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct nc_addr target = make_addr6(40000);
    struct netchan_event ev;
    int got = 0;

    TEST(redirect_handoff_v6);
    CHECK(client && server, "alloc failed");
    establish(client, server, &caddr, &saddr);

    CHECK(netchan_redirect(server, &target, 7) == 0, "redirect refused");
    pump(server, client, &saddr);
    while (netchan_poll(client, &ev))
        if (ev.type == NETCHAN_EV_REDIRECT) {
            got = 1;
            CHECK(addr_eq(&ev.redirect_addr, &target), "wrong v6 redirect address");
        }
    CHECK(got, "client never got the v6 redirect");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* A dropped first redirect must be recovered by the retransmit in service. */
static void
test_redirect_dropped_retransmits(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct nc_addr target = make_addr(0x0a000006, 30000);
    struct netchan_event ev;
    uint8_t buf[64];
    int got = 0;

    TEST(redirect_dropped_retransmits);
    CHECK(client && server, "alloc failed");
    /* A realistic nonzero clock: a zero timestamp is treated as "unset" and
     * rebased on the first service, the same rule the connect handshake uses. */
    g_now = 100000;
    establish(client, server, &caddr, &saddr);

    CHECK(netchan_redirect(server, &target, 1) == 0, "redirect refused");
    /* Drop the first redirect datagram instead of delivering it. */
    CHECK(grab(server, buf, sizeof(buf)) > 0, "no redirect to drop");

    /* Advance past the retransmit interval and service; the resend goes out. */
    g_now += 600;
    netchan_service(server, g_now);
    pump(server, client, &saddr);
    while (netchan_poll(client, &ev))
        if (ev.type == NETCHAN_EV_REDIRECT) got = 1;
    CHECK(got, "retransmit did not recover the dropped redirect");

    g_now = 0;
    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* When the retransmit window ends the origin reaches CLOSED and raises a
 * DISCONNECTED the server reaps on; it must not close quietly. */
static void
test_redirect_reap(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct nc_addr target = make_addr(0x0a000007, 30000);
    struct netchan_event ev;
    int disconnected = 0;
    int i;

    TEST(redirect_reap);
    CHECK(client && server, "alloc failed");
    establish(client, server, &caddr, &saddr);
    CHECK(netchan_redirect(server, &target, 1) == 0, "redirect refused");

    /* Never deliver to the client, so the origin runs out its attempts. Step
     * the clock past the interval each round until it closes. */
    for (i = 0; i < 20 && netchan_state(server) != NETCHAN_STATE_CLOSED; i++) {
        g_now += 600;
        netchan_service(server, g_now);
        while (netchan_poll(server, &ev))
            if (ev.type == NETCHAN_EV_DISCONNECTED) disconnected = 1;
    }
    CHECK(netchan_state(server) == NETCHAN_STATE_CLOSED, "origin never closed");
    CHECK(disconnected, "origin closed without a DISCONNECTED event to reap on");

    g_now = 0;
    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* A retransmitted redirect reaching the client raises the event only once. */
static void
test_redirect_duplicate_once(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct nc_addr target = make_addr(0x0a000008, 30000);
    struct netchan_event ev;
    uint8_t buf[64];
    size_t n;
    int redirects = 0;

    TEST(redirect_duplicate_once);
    CHECK(client && server, "alloc failed");
    establish(client, server, &caddr, &saddr);
    CHECK(netchan_redirect(server, &target, 1) == 0, "redirect refused");

    /* Grab the one redirect datagram and feed it to the client twice. */
    n = grab(server, buf, sizeof(buf));
    CHECK(n > 0, "no redirect frame");
    netchan_feed(client, buf, n, &saddr, g_now);
    netchan_feed(client, buf, n, &saddr, g_now);
    while (netchan_poll(client, &ev))
        if (ev.type == NETCHAN_EV_REDIRECT) redirects++;
    CHECK(redirects == 1, "duplicate redirect raised the event more than once");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_redirect_preconditions(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct nc_addr target = make_addr(0x0a000009, 30000);
    struct nc_addr bad;

    TEST(redirect_preconditions);
    CHECK(client && server, "alloc failed");

    /* Client-side connection: refused. */
    CHECK(netchan_redirect(client, &target, 1) == NETCHAN_ERR,
          "redirect allowed on a client connection");
    /* Server not yet connected: refused. */
    CHECK(netchan_redirect(server, &target, 1) == NETCHAN_ERR,
          "redirect allowed on a non-connected server");

    establish(client, server, &caddr, &saddr);
    /* A malformed target address: refused. */
    memset(&bad, 0, sizeof(bad));
    bad.len = 3;
    CHECK(netchan_redirect(server, &bad, 1) == NETCHAN_ERR,
          "redirect allowed a malformed target address");
    CHECK(netchan_state(server) == NETCHAN_STATE_CONNECTED,
          "a refused redirect changed the server state");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* The admission cookie handshake at the core level: a cold INIT, a stateless
 * challenge, and the client resending INIT with the cookie. A bare core server
 * ignores the cookie and connects, which is the no-layer path. */
static void
test_cookie_handshake(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10000);
    struct nc_addr saddr = make_addr(0x7f000001, 20000);
    struct netchan_event ev;
    uint8_t cookie[16];
    uint8_t chal[64], init0[64], init1[64];
    size_t cold, warm;
    uint32_t cid;
    int i, n;

    TEST(cookie_handshake);
    CHECK(client && server, "alloc failed");
    for (i = 0; i < 16; i++)
        cookie[i] = (uint8_t)(0xA0 + i);

    netchan_connect(client, &saddr);
    cold = grab(client, init0, sizeof(init0));   /* cold INIT, no cookie */
    CHECK(cold > 0, "no cold init");
    cid = netchan_peek_id(init0, cold);

    /* The server would answer a cold INIT with a challenge and allocate
     * nothing; build it statelessly. */
    n = netchan_build_cookie_challenge(chal, sizeof(chal), cid, cookie, 16);
    CHECK(n > 0, "challenge build failed");
    netchan_feed(client, chal, (size_t)n, &saddr, g_now);

    /* Both INITs are padded to the anti-amplification floor, so the cold and
     * warm datagrams are the same size; the cookie rides inside the padding
     * budget. Check the floor holds and the warm INIT actually carries the
     * echoed cookie. */
    warm = grab(client, init1, sizeof(init1));
    CHECK(cold == NETCHAN_INIT_MIN_BYTES, "cold init not padded to the floor");
    CHECK(warm == NETCHAN_INIT_MIN_BYTES, "warm init not padded to the floor");
    CHECK(netchan_peek_cookie(init1, warm, cookie, sizeof(cookie)) == 16,
          "resent init did not carry the cookie");

    /* A bare server accepts the cookie INIT, stepping over the cookie. */
    netchan_feed(server, init1, warm, &caddr, g_now);
    CHECK(netchan_state(server) == NETCHAN_STATE_CONNECTING, "server not connecting");
    netchan_accept(server);
    pump(server, client, &saddr);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected");
    while (netchan_poll(client, &ev)) { /* drain */ }
    while (netchan_poll(server, &ev)) { /* drain */ }

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_cookie_challenge_builder(void)
{
    uint8_t cookie[NETCHAN_COOKIE_MAX + 1];
    uint8_t buf[64];

    TEST(cookie_challenge_builder);
    memset(cookie, 0, sizeof(cookie));
    CHECK(netchan_build_cookie_challenge(buf, sizeof(buf), 1, cookie,
          NETCHAN_COOKIE_MAX + 1) == NETCHAN_ERR, "oversize cookie not rejected");
    CHECK(netchan_build_cookie_challenge(buf, 4, 1, cookie, 16) == NETCHAN_ERR,
          "too-small buffer not rejected");
    /* 7 header + 1 tag + 1 length + 16 cookie. */
    CHECK(netchan_build_cookie_challenge(buf, sizeof(buf), 1, cookie, 16) == 25,
          "wrong challenge length");
    PASS();
}

static void
test_handshake(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    TEST(handshake);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10000);
    saddr = make_addr(0x7f000001, 20000);

    netchan_connect(client, &saddr);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTING, "client not connecting");

    /* client -> server: CONNECT_INIT */
    pump(client, server, &caddr);
    CHECK(netchan_state(server) == NETCHAN_STATE_CONNECTING, "server not connecting");

    /* server accepts */
    netchan_accept(server);
    CHECK(netchan_state(server) == NETCHAN_STATE_CONNECTED, "server not connected");

    /* drain server's CONNECTED event */
    CHECK(netchan_poll(server, &ev) && ev.type == NETCHAN_EV_CONNECTED,
          "no server connected event");

    /* server -> client: CONNECT_ACCEPT */
    pump(server, client, &saddr);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected");

    /* drain client's CONNECTED event */
    CHECK(netchan_poll(client, &ev) && ev.type == NETCHAN_EV_CONNECTED,
          "no client connected event");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* A single lost CONNECT_ACCEPT must not strand the client: when the client
 * retransmits CONNECT_INIT, a connected server re-sends the accept. */
static void
test_handshake_dropped_accept(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    uint8_t init[2048];
    uint8_t acc[2048];
    size_t ilen, alen;
    TEST(handshake_dropped_accept);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10000);
    saddr = make_addr(0x7f000001, 20000);

    netchan_connect(client, &saddr);

    /* capture the client's CONNECT_INIT so we can replay it as a retransmit */
    ilen = grab(client, init, sizeof(init));
    CHECK(ilen > 0, "no init packet");
    netchan_feed(server, init, ilen, &caddr, g_now);
    CHECK(netchan_state(server) == NETCHAN_STATE_CONNECTING, "server not connecting");

    netchan_accept(server);
    CHECK(netchan_poll(server, &ev) && ev.type == NETCHAN_EV_CONNECTED,
          "no server connected event");

    /* drop the accept: pull it off the server and discard it */
    alen = grab(server, acc, sizeof(acc));
    CHECK(alen > 0, "no accept packet");
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTING, "client connected without accept");

    /* client retransmits its INIT; a connected server must re-send the accept */
    netchan_feed(server, init, ilen, &caddr, g_now);
    alen = grab(server, acc, sizeof(acc));
    CHECK(alen > 0, "server did not resend accept on duplicate init");

    netchan_feed(client, acc, alen, &saddr, g_now);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected after resend");
    CHECK(netchan_poll(client, &ev) && ev.type == NETCHAN_EV_CONNECTED,
          "no client connected event after resend");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* Because the server can emit the accept more than once, processing a second
 * CONNECT_ACCEPT must be idempotent: no extra NETCHAN_EV_CONNECTED. */
static void
test_handshake_duplicate_accept(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    uint8_t init[2048];
    uint8_t acc[2048];
    size_t ilen, alen;
    TEST(handshake_duplicate_accept);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10000);
    saddr = make_addr(0x7f000001, 20000);

    netchan_connect(client, &saddr);
    ilen = grab(client, init, sizeof(init));
    CHECK(ilen > 0, "no init packet");
    netchan_feed(server, init, ilen, &caddr, g_now);
    netchan_accept(server);
    CHECK(netchan_poll(server, &ev) && ev.type == NETCHAN_EV_CONNECTED,
          "no server connected event");

    /* capture the accept, then deliver it twice */
    alen = grab(server, acc, sizeof(acc));
    CHECK(alen > 0, "no accept packet");

    netchan_feed(client, acc, alen, &saddr, g_now);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected");
    CHECK(netchan_poll(client, &ev) && ev.type == NETCHAN_EV_CONNECTED,
          "no client connected event");

    /* second, duplicate accept must be ignored */
    netchan_feed(client, acc, alen, &saddr, g_now);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client left connected state");
    CHECK(!netchan_poll(client, &ev), "duplicate accept raised a second event");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* A CONNECT_INIT whose id does not match the established peer must not be
 * answered or overwrite remote_id. A legitimate duplicate init is still
 * answered, which shows the stored peer id survived the stray one. */
static void
test_handshake_init_wrong_id(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    uint8_t init[2048];
    uint8_t init_bad[2048];
    uint8_t acc[2048];
    size_t ilen, alen;
    TEST(handshake_init_wrong_id);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10000);
    saddr = make_addr(0x7f000001, 20000);

    netchan_connect(client, &saddr);
    ilen = grab(client, init, sizeof(init));
    CHECK(ilen > 0, "no init packet");
    netchan_feed(server, init, ilen, &caddr, g_now);
    netchan_accept(server);
    while (netchan_poll(server, &ev)) {}

    alen = grab(server, acc, sizeof(acc));
    CHECK(alen > 0, "no accept packet");
    netchan_feed(client, acc, alen, &saddr, g_now);
    while (netchan_poll(client, &ev)) {}
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected");

    /* forge an init with a different client id. The INIT packet is a 5-byte
     * header followed by [type][client_id(4 BE)][version]; the frame's
     * client_id sits at packet offset 6. */
    memcpy(init_bad, init, ilen);
    init_bad[6] ^= 0xff;

    netchan_feed(server, init_bad, ilen, &caddr, g_now);
    CHECK(grab(server, acc, sizeof(acc)) == 0, "server answered a stray init");

    /* a real duplicate init is still answered, proving remote_id intact */
    netchan_feed(server, init, ilen, &caddr, g_now);
    CHECK(grab(server, acc, sizeof(acc)) > 0, "server lost its peer id after a stray init");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* netchan stamps last_recv_ms from the now_ms handed to netchan_feed and
 * compares it against the now_ms handed to netchan_service. If the caller's
 * clock runs backward between the two, so service sees a now_ms below the
 * receive stamp, a raw unsigned now_ms - last_recv_ms underflows to a huge
 * idle and the idle timeout closes a connection that just became live.
 * Servicing a freshly connected client with a now_ms behind its receive
 * stamp must leave it connected. */
static void
test_service_now_behind_recv(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    uint8_t init[2048];
    uint8_t acc[2048];
    size_t ilen, alen;
    TEST(service_now_behind_recv);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10000);
    saddr = make_addr(0x7f000001, 20000);

    netchan_connect(client, &saddr);
    ilen = grab(client, init, sizeof(init));
    CHECK(ilen > 0, "no init packet");
    netchan_feed(server, init, ilen, &caddr, g_now);
    netchan_accept(server);
    while (netchan_poll(server, &ev)) {}
    alen = grab(server, acc, sizeof(acc));
    CHECK(alen > 0, "no accept packet");

    /* Feed the accept at a high now_ms, so last_recv_ms is far ahead of the
     * small now_ms the service call sees below. */
    g_now = 100000;
    netchan_feed(client, acc, alen, &saddr, g_now);
    while (netchan_poll(client, &ev)) {}
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected");

    /* now_ms = 1 is well behind the receive stamp, as if the caller's clock
     * ran backward. That skew used to underflow the idle computation and
     * close the connection. */
    netchan_service(client, 1);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED,
          "idle timeout closed a just-connected client on a stale now_ms");
    CHECK(!netchan_poll(client, &ev),
          "service raised a spurious event on a stale now_ms");

    g_now = 0;
    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_unreliable_datagram(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10001);
    struct nc_addr saddr = make_addr(0x7f000001, 20001);

    struct netchan_event ev;
    struct netchan_chan *sch;
    const char *msg;
    int wr;
    char buf[256];
    int rd;
    TEST(unreliable_datagram);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump(server, client, &saddr);

    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "not connected");

    /* drain handshake events */
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* client opens unreliable send channel */
    struct netchan_chan *ch = netchan_chan_open(client, NETCHAN_UNRELIABLE,
                                               NETCHAN_DIR_SEND, "test");
    CHECK(ch != NULL, "chan_open failed");

    /* send channel_open to server */
    pump(client, server, &caddr);

    /* server should have CHAN_OPEN event */
    CHECK(netchan_poll(server, &ev) && ev.type == NETCHAN_EV_CHAN_OPEN,
          "no chan_open event");
    sch = ev.ch;
    CHECK(sch != NULL, "server channel is null");

    /* server sends window_update back (from chan_open processing) */
    pump(server, client, &saddr);

    /* channel should now be open (got window update) */
    CHECK(netchan_chan_state(ch) == 1, "client channel not open");

    /* write a message */
    msg = "hello unreliable";
    wr = netchan_chan_write(ch, msg, strlen(msg));
    CHECK(wr == (int)strlen(msg), "write failed");

    /* pump data to server */
    pump(client, server, &caddr);

    /* server should have DATA event */
    CHECK(netchan_poll(server, &ev) && ev.type == NETCHAN_EV_DATA,
          "no data event");

    /* read the data */
    rd = netchan_chan_read(sch, buf, sizeof(buf));
    CHECK(rd == (int)strlen(msg), "read wrong size");
    CHECK(memcmp(buf, msg, rd) == 0, "data mismatch");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_reliable_datagram(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10002);
    struct nc_addr saddr = make_addr(0x7f000001, 20002);

    struct netchan_event ev;
    const char *msg;
    int wr;
    struct netchan_chan *sch;
    char buf[256];
    int rd;
    TEST(reliable_datagram);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* client opens reliable send channel */
    struct netchan_chan *ch = netchan_chan_open(client, NETCHAN_RELIABLE,
                                               NETCHAN_DIR_SEND, "gamestate");
    CHECK(ch != NULL, "chan_open failed");

    /* exchange channel_open + window_update */
    pump_both(client, server,
              &caddr,
              &saddr);

    /* drain events */
    while (netchan_poll(server, &ev)) {}
    while (netchan_poll(client, &ev)) {}

    CHECK(netchan_chan_state(ch) == 1, "client channel not open");

    /* send a message */
    msg = "reliable payload here";
    wr = netchan_chan_write(ch, msg, strlen(msg));
    CHECK(wr == (int)strlen(msg), "write failed");

    /* pump data and ACK */
    pump_both(client, server,
              &caddr,
              &saddr);

    /* find the server's channel */
    sch = NULL;
    while (netchan_poll(server, &ev)) {
        if (ev.type == NETCHAN_EV_DATA && ev.ch)
            sch = ev.ch;
    }
    CHECK(sch != NULL, "no data event on server");

    rd = netchan_chan_read(sch, buf, sizeof(buf));
    CHECK(rd == (int)strlen(msg), "read wrong size");
    CHECK(memcmp(buf, msg, rd) == 0, "data mismatch");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_bidirectional_channels(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10003);
    struct nc_addr saddr = make_addr(0x7f000001, 20003);

    struct netchan_event ev;
    struct netchan_chan *s_recv_input;
    struct netchan_chan *s_send_state;
    const char *input;
    char buf[256];
    int rd;
    const char *state;
    TEST(bidirectional_channels);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* client opens a SEND channel (client sends, server receives) */
    struct netchan_chan *c_send = netchan_chan_open(client, NETCHAN_RELIABLE,
                                                    NETCHAN_DIR_SEND, "input");
    /* client opens a RECV channel (server sends, client receives) */
    struct netchan_chan *c_recv = netchan_chan_open(client, NETCHAN_RELIABLE,
                                                    NETCHAN_DIR_RECV, "state");
    CHECK(c_send && c_recv, "chan_open failed");

    /* exchange setup */
    pump_both(client, server,
              &caddr,
              &saddr);

    /* find server's channels */
    s_recv_input = NULL;
    s_send_state = NULL;
    while (netchan_poll(server, &ev)) {
        if (ev.type == NETCHAN_EV_CHAN_OPEN && ev.ch) {
            if (netchan_chan_id(ev.ch) == netchan_chan_id(c_send))
                s_recv_input = ev.ch;
            else if (netchan_chan_id(ev.ch) == netchan_chan_id(c_recv))
                s_send_state = ev.ch;
        }
    }
    while (netchan_poll(client, &ev)) {}

    CHECK(s_recv_input != NULL, "server didn't get input channel");
    CHECK(s_send_state != NULL, "server didn't get state channel");

    /* give another round for window updates to settle */
    pump_both(client, server,
              &caddr,
              &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* client -> server: input */
    input = "move_left";
    netchan_chan_write(c_send, input, strlen(input));
    pump_both(client, server,
              &caddr,
              &saddr);

    /* read on server */
    while (netchan_poll(server, &ev)) {}
    rd = netchan_chan_read(s_recv_input, buf, sizeof(buf));
    CHECK(rd == (int)strlen(input), "input read wrong size");
    CHECK(memcmp(buf, input, rd) == 0, "input data mismatch");

    /* server -> client: state */
    state = "pos:10,5";
    netchan_chan_write(s_send_state, state, strlen(state));
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    rd = netchan_chan_read(c_recv, buf, sizeof(buf));
    CHECK(rd == (int)strlen(state), "state read wrong size");
    CHECK(memcmp(buf, state, rd) == 0, "state data mismatch");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_multiple_messages(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10004);
    struct nc_addr saddr = make_addr(0x7f000001, 20004);

    struct netchan_event ev;
    struct netchan_chan *sch;
    char buf[256];
    TEST(multiple_reliable_messages);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    struct netchan_chan *ch = netchan_chan_open(client, NETCHAN_RELIABLE,
                                               NETCHAN_DIR_SEND, "bulk");
    pump_both(client, server,
              &caddr,
              &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    CHECK(netchan_chan_state(ch) == 1, "channel not open");

    /* send 10 messages */
    for (int i = 0; i < 10; i++) {
        char msg[32];
        int wr;

        snprintf(msg, sizeof(msg), "message-%d", i);
        wr = netchan_chan_write(ch, msg, strlen(msg));
        CHECK(wr > 0, "write failed");
    }

    /* pump everything */
    pump_both(client, server,
              &caddr,
              &saddr);

    /* find server channel and read all messages */
    sch = NULL;
    while (netchan_poll(server, &ev)) {
        if (ev.type == NETCHAN_EV_DATA && ev.ch)
            sch = ev.ch;
    }
    CHECK(sch != NULL, "no server channel with data");

    for (int i = 0; i < 10; i++) {
        char expected[32];
        int rd;

        snprintf(expected, sizeof(expected), "message-%d", i);
        rd = netchan_chan_read(sch, buf, sizeof(buf));
        CHECK(rd == (int)strlen(expected), "read wrong size");
        CHECK(memcmp(buf, expected, rd) == 0, "data mismatch");
    }

    /* should be empty */
    CHECK(netchan_chan_read(sch, buf, sizeof(buf)) == 0, "extra data");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_connection_migration(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10005);
    struct nc_addr saddr = make_addr(0x7f000001, 20005);

    struct netchan_event ev;
    const char *msg;
    struct nc_addr new_caddr;
    int found;
    TEST(connection_migration);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* open a channel so migration validation passes */
    struct netchan_chan *ch = netchan_chan_open(client, NETCHAN_UNRELIABLE,
                                               NETCHAN_DIR_SEND, "pos");
    pump_both(client, server,
              &caddr,
              &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* write data from new address */
    msg = "from_new_addr";
    netchan_chan_write(ch, msg, strlen(msg));

    /* client now has a new address */
    new_caddr = make_addr(0x0a000001, 30000);
    pump(client, server, &new_caddr);

    /* server should still process the data */
    found = 0;
    while (netchan_poll(server, &ev)) {
        if (ev.type == NETCHAN_EV_DATA)
            found = 1;
    }
    CHECK(found, "data not received after migration");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/*
 * The migration above delivers the data, but the server must not move its peer
 * address to the new source on sight: a spoofed source would then redirect the
 * whole flow. It challenges the candidate first and adopts it only once the
 * nonce is echoed. This drives that round trip by hand so it can watch the
 * address the server would send to at each step.
 */
static void
test_migration_return_routability(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10006);
    struct nc_addr saddr = make_addr(0x7f000001, 20006);
    struct nc_addr new_caddr = make_addr(0x0a000001, 30001);
    struct nc_addr dst;
    struct netchan_event ev;
    struct netchan_chan *cch, *sch;
    uint8_t buf[2048];
    uint8_t chal[2048];
    size_t n, cn;
    TEST(migration_return_routability);

    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server, &caddr, &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* A client->server channel so a packet from the new address passes
     * migration validation, and a server->client channel so the address the
     * server would send to is observable. */
    cch = netchan_chan_open(client, NETCHAN_UNRELIABLE, NETCHAN_DIR_SEND, "pos");
    sch = netchan_chan_open(server, NETCHAN_UNRELIABLE, NETCHAN_DIR_SEND, "echo");
    pump_both(client, server, &caddr, &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* Data arrives from a new client address. */
    netchan_chan_write(cch, "moved", 5);
    n = grab(client, buf, sizeof(buf));
    CHECK(n > 0, "client produced no packet");
    netchan_feed(server, buf, n, &new_caddr, g_now);

    /* The server's first output is a path challenge, addressed to the
     * candidate, not a reply to it on the old path. Keep it for delivery. */
    cn = netchan_send_next(server, chal, sizeof(chal), &dst, g_now);
    CHECK(cn > 0, "server did not emit a challenge");
    CHECK(addr_eq(&dst, &new_caddr), "challenge not sent to the candidate");
    CHECK(chal[7] == 0x0C, "first frame is not a path challenge");

    /* The address is not adopted yet: a message the server sends still goes to
     * the old, proven address. */
    netchan_chan_write(sch, "a", 1);
    n = netchan_send_next(server, buf, sizeof(buf), &dst, g_now);
    CHECK(n > 0, "server produced no data packet");
    CHECK(addr_eq(&dst, &caddr), "server migrated before the address was proven");

    /* Deliver the challenge to the client. It sits at the new address but still
     * sees the server at saddr, so it does not migrate; it echoes the nonce. */
    netchan_feed(client, chal, cn, &saddr, g_now);
    n = grab(client, buf, sizeof(buf));
    CHECK(n > 0, "client did not emit a response");
    CHECK(buf[7] == 0x0D, "first frame is not a path response");

    /* The response proves the candidate. The server adopts it, so its next
     * message follows to the new address. */
    netchan_feed(server, buf, n, &new_caddr, g_now);
    netchan_chan_write(sch, "b", 1);
    n = netchan_send_next(server, buf, sizeof(buf), &dst, g_now);
    CHECK(n > 0, "server produced no packet after the response");
    CHECK(addr_eq(&dst, &new_caddr), "server did not migrate after the proof");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_channel_close(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10006);
    struct nc_addr saddr = make_addr(0x7f000001, 20006);

    struct netchan_event ev;
    int found_close;
    TEST(channel_close);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    struct netchan_chan *ch = netchan_chan_open(client, NETCHAN_RELIABLE,
                                               NETCHAN_DIR_SEND, "temp");
    pump_both(client, server,
              &caddr,
              &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* close the channel */
    netchan_chan_close(ch);
    pump(client, server, &caddr);

    /* server should get CHAN_CLOSE */
    found_close = 0;
    while (netchan_poll(server, &ev)) {
        if (ev.type == NETCHAN_EV_CHAN_CLOSE)
            found_close = 1;
    }
    CHECK(found_close, "no chan_close event");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_peek_id(void)
{
    uint8_t pkt[16];
    uint32_t id;
    TEST(peek_id);

    /* build a fake INIT packet */
    pkt[0] = 0x01; /* INIT flag */
    pkt[1] = 0xDE;
    pkt[2] = 0xAD;
    pkt[3] = 0xBE;
    pkt[4] = 0xEF;

    id = netchan_peek_id(pkt, 5);
    CHECK(id == 0xDEADBEEF, "peek_id wrong value");

    /* too short */
    CHECK(netchan_peek_id(pkt, 3) == 0, "peek_id should fail on short pkt");

    PASS();
}

static void
test_graceful_disconnect(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10007);
    struct nc_addr saddr = make_addr(0x7f000001, 20007);

    struct netchan_event ev;
    int saw_disconnect;
    TEST(graceful_disconnect);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* The client leaves gracefully: netchan_disconnect queues a DISCONNECT
     * and enters CLOSING, without freeing, so the frame can still be sent. */
    netchan_disconnect(client);
    CHECK(netchan_state(client) == NETCHAN_STATE_CLOSING,
          "disconnect did not enter CLOSING");

    /* One send cycle puts the DISCONNECT on the wire.  The peer must see it
     * at once, not have to wait out its idle timeout.  (netchan_close
     * alone would queue the same frame but free the conn before it could be
     * sent, which is why a graceful shutdown needs disconnect-then-flush.) */
    pump(client, server, &caddr);

    saw_disconnect = 0;
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DISCONNECTED)
            saw_disconnect = 1;
    CHECK(saw_disconnect, "server did not see the DISCONNECT");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/*
 * Both ends leave at the same moment, so each one's DISCONNECT arrives at a
 * peer that has already ended the session itself.  Neither has news for its
 * caller, who did the disconnecting, but both must still reach CLOSED.
 */
static void
test_simultaneous_disconnect(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10013);
    struct nc_addr saddr = make_addr(0x7f000001, 20013);

    struct netchan_event ev;
    int events;
    TEST(simultaneous_disconnect);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server, &caddr, &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    netchan_disconnect(client);
    netchan_disconnect(server);
    CHECK(netchan_state(client) == NETCHAN_STATE_CLOSING &&
          netchan_state(server) == NETCHAN_STATE_CLOSING,
          "both ends did not enter CLOSING");

    /* The two frames cross on the wire. */
    pump(client, server, &caddr);
    pump(server, client, &saddr);

    CHECK(netchan_state(client) == NETCHAN_STATE_CLOSED,
          "client did not reach CLOSED");
    CHECK(netchan_state(server) == NETCHAN_STATE_CLOSED,
          "server did not reach CLOSED");

    events = 0;
    while (netchan_poll(client, &ev))
        if (ev.type == NETCHAN_EV_DISCONNECTED)
            events++;
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DISCONNECTED)
            events++;
    CHECK(events == 0, "a caller was told about the disconnect it asked for");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/*
 * A DISCONNECT ends a session once.  Nothing in the receive path filters a
 * duplicated or replayed datagram, so the same frame can arrive twice, and
 * the second copy must not raise a second event for a connection the
 * application has already torn down.
 */
static void
test_duplicate_disconnect(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10012);
    struct nc_addr saddr = make_addr(0x7f000001, 20012);

    struct netchan_event ev;
    uint8_t bye[2048];
    struct nc_addr to;
    size_t byelen;
    int events;
    TEST(duplicate_disconnect);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server, &caddr, &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* Keep the datagram carrying the DISCONNECT so it can be delivered a
     * second time, the way a duplicating network would. */

    netchan_disconnect(client);
    byelen = netchan_send_next(client, bye, sizeof(bye), &to, g_now);
    CHECK(byelen != 0, "disconnect queued no frame");

    events = 0;
    netchan_feed(server, bye, byelen, &caddr, g_now);
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DISCONNECTED)
            events++;
    CHECK(events == 1, "first DISCONNECT did not end the session");
    CHECK(netchan_state(server) == NETCHAN_STATE_CLOSED,
          "server did not reach CLOSED");

    netchan_feed(server, bye, byelen, &caddr, g_now);
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DISCONNECTED)
            events++;
    CHECK(events == 1, "a repeated DISCONNECT raised a second event");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/*
 * Only a CONNECTED session has a peer to tell, so netchan_disconnect is a
 * quiet no-op everywhere else.  A caller that cannot know which state a link
 * reached, such as a wrapper tearing down after a failed open, depends on
 * that: the call must neither change the state nor leave a frame queued for
 * a peer that would not understand it.
 */
static void
test_disconnect_outside_connected(void)
{
    uint8_t buf[2048];
    struct nc_addr to;

    struct netchan_conn *client;
    struct netchan_conn *server;
    struct nc_addr caddr;
    struct nc_addr saddr;
    uint8_t init[2048];
    size_t initlen;
    TEST(disconnect_outside_connected);
    netchan_disconnect(NULL);   /* must not crash */

    client = netchan_open(0);
    server = netchan_open(1);

    caddr = make_addr(0x7f000001, 10011);
    saddr = make_addr(0x7f000001, 20011);

    /* NEW: nothing has been said to anyone yet. */
    netchan_disconnect(client);
    CHECK(netchan_state(client) == NETCHAN_STATE_NEW,
          "disconnect moved a NEW conn");
    CHECK(netchan_send_next(client, buf, sizeof(buf), &to, g_now) == 0,
          "disconnect queued a frame on a NEW conn");

    /* CONNECTING: hold the connect frame rather than delivering it, so the
     * queue is empty and anything in it afterward is the disconnect's own
     * doing.  The frame is delivered below to finish the handshake. */

    netchan_connect(client, &saddr);
    initlen = netchan_send_next(client, init, sizeof(init), &to, g_now);
    CHECK(initlen != 0, "connect queued no frame");
    netchan_disconnect(client);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTING,
          "disconnect moved a CONNECTING conn");
    CHECK(netchan_send_next(client, buf, sizeof(buf), &to, g_now) == 0,
          "disconnect queued a frame mid-handshake");

    /* Finish the handshake, then disconnect for real. */
    netchan_feed(server, init, initlen, &caddr, g_now);
    netchan_accept(server);
    pump_both(client, server, &caddr, &saddr);
    netchan_disconnect(client);
    CHECK(netchan_state(client) == NETCHAN_STATE_CLOSING,
          "disconnect did not enter CLOSING");
    while (netchan_send_next(client, buf, sizeof(buf), &to, g_now) != 0) {}

    /* CLOSING: a second call adds nothing. */
    netchan_disconnect(client);
    CHECK(netchan_state(client) == NETCHAN_STATE_CLOSING,
          "a second disconnect moved the conn");
    CHECK(netchan_send_next(client, buf, sizeof(buf), &to, g_now) == 0,
          "a second disconnect queued another frame");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

static void
test_stats(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr = make_addr(0x7f000001, 10010);
    struct nc_addr saddr = make_addr(0x7f000001, 20010);

    struct netchan_event ev;
    struct netchan_conn_stats cs;
    struct netchan_chan *sch, *ch;
    char buf[256];
    struct netchan_chan_stats send_stats;
    struct netchan_chan_stats recv_stats;
    TEST(stats);
    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump_both(client, server,
              &caddr,
              &saddr);

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* conn stats should have non-zero packet counts from handshake */
    netchan_conn_stats(client, &cs);
    CHECK(cs.pkts_sent > 0, "client pkts_sent should be > 0 after handshake");
    CHECK(cs.pkts_recv > 0, "client pkts_recv should be > 0 after handshake");

    /* open a reliable channel and send 3 messages */
    ch = netchan_chan_open(client, NETCHAN_RELIABLE,
                           NETCHAN_DIR_SEND, "stats-test");
    CHECK(ch != NULL, "chan_open failed");
    pump_both(client, server,
              &caddr,
              &saddr);
    while (netchan_poll(server, &ev)) {}
    while (netchan_poll(client, &ev)) {}

    for (int i = 0; i < 3; i++) {
        char msg[32];
        int wr;

        snprintf(msg, sizeof(msg), "msg-%d", i);
        wr = netchan_chan_write(ch, msg, strlen(msg));
        CHECK(wr > 0, "write failed");
        pump_both(client, server,
                  &caddr,
                  &saddr);
    }

    /* drain server events and read data */
    sch = NULL;
    while (netchan_poll(server, &ev)) {
        if (ev.type == NETCHAN_EV_DATA && ev.ch)
            sch = ev.ch;
    }
    CHECK(sch != NULL, "no data on server");

    while (netchan_chan_read(sch, buf, sizeof(buf)) > 0) {}

    /* check channel stats */
    netchan_chan_stats(ch, &send_stats);
    CHECK(send_stats.msgs_sent == 3, "expected 3 msgs_sent");
    CHECK(send_stats.msgs_acked == 3, "expected 3 msgs_acked");
    CHECK(send_stats.retransmissions == 0, "unexpected retransmissions");

    netchan_chan_stats(sch, &recv_stats);
    CHECK(recv_stats.msgs_recv == 3, "expected 3 msgs_recv");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/*
 * The read-only accessors. They look trivial enough to skip, which is the
 * reason to test them: they are the only way an application sees a channel
 * it did not open itself, and a receiver learns a channel's content type
 * from the peer's OPEN rather than from its own call.
 */
static void
test_accessors(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    struct netchan_chan *s_ctrl = NULL, *s_evts = NULL, *s_anon = NULL;

    TEST(accessors);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10011);
    saddr = make_addr(0x7f000001, 20011);

    CHECK(netchan_state(client) == NETCHAN_STATE_NEW, "fresh conn is not NEW");

    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump(server, client, &saddr);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "not connected");

    /* Ids are drawn per connection, so two ends must not collide. */
    CHECK(netchan_id(client) != 0, "client connection id is zero");
    CHECK(netchan_id(server) != 0, "server connection id is zero");
    CHECK(netchan_id(client) != netchan_id(server), "both ends share an id");

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    /* Two channels alike in every way but their content type: the case the
     * content-type accessor exists for. */
    struct netchan_chan *ctrl = netchan_chan_open(client, NETCHAN_RELIABLE,
                                                 NETCHAN_DIR_SEND, "control");
    struct netchan_chan *evts = netchan_chan_open(client, NETCHAN_RELIABLE,
                                                  NETCHAN_DIR_SEND, "events");
    struct netchan_chan *anon = netchan_chan_open(client, NETCHAN_UNRELIABLE,
                                                  NETCHAN_DIR_SEND, NULL);
    CHECK(ctrl && evts && anon, "chan_open failed");

    CHECK(netchan_chan_id(ctrl) != netchan_chan_id(evts), "channels share an id");
    CHECK(netchan_chan_type(ctrl) == NETCHAN_RELIABLE, "wrong channel type");
    CHECK(netchan_chan_type(anon) == NETCHAN_UNRELIABLE, "wrong channel type");
    CHECK(strcmp(netchan_chan_content_type(ctrl), "control") == 0,
          "content type not readable on the opener");
    CHECK(strcmp(netchan_chan_content_type(evts), "events") == 0,
          "content type not readable on the opener");

    /* Documented: never NULL, and empty when the channel was opened without
     * one. An application may dereference it without checking. */
    CHECK(netchan_chan_content_type(anon) != NULL, "content type is NULL");
    CHECK(netchan_chan_content_type(anon)[0] == '\0',
          "absent content type is not empty");

    pump_both(client, server, &caddr, &saddr);

    /* The receiving side never called chan_open, so everything it knows
     * about these channels arrived on the wire. */
    while (netchan_poll(server, &ev)) {
        const char *ct;

        if (ev.type != NETCHAN_EV_CHAN_OPEN || !ev.ch)
            continue;
        ct = netchan_chan_content_type(ev.ch);
        CHECK(ct != NULL, "peer-side content type is NULL");
        if (strcmp(ct, "control") == 0) s_ctrl = ev.ch;
        else if (strcmp(ct, "events") == 0) s_evts = ev.ch;
        else if (ct[0] == '\0') s_anon = ev.ch;
    }
    CHECK(s_ctrl != NULL, "peer did not learn the control content type");
    CHECK(s_evts != NULL, "peer did not learn the events content type");
    CHECK(s_anon != NULL, "peer did not see the channel with no content type");

    CHECK(netchan_chan_id(s_ctrl) == netchan_chan_id(ctrl),
          "channel id differs across the link");
    CHECK(netchan_chan_type(s_ctrl) == NETCHAN_RELIABLE, "peer type differs");
    CHECK(netchan_chan_type(s_anon) == NETCHAN_UNRELIABLE, "peer type differs");
    CHECK(netchan_chan_state(s_ctrl) == 1, "peer channel is not open");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/*
 * The field is 64 bytes and the wire length is a single byte capped at 63,
 * so an over-long content type has to survive being cut, and both ends have
 * to cut it the same way. Otherwise two peers disagree about the name of a
 * channel they are both looking at.
 */
static void
test_content_type_truncation(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);

    struct nc_addr caddr;
    struct nc_addr saddr;
    struct netchan_event ev;
    char longct[128];
    const char *local;
    struct netchan_chan *sch, *ch;
    const char *remote;
    TEST(content_type_truncation);
    CHECK(client && server, "alloc failed");

    caddr = make_addr(0x7f000001, 10012);
    saddr = make_addr(0x7f000001, 20012);

    netchan_connect(client, &saddr);
    pump(client, server, &caddr);
    netchan_accept(server);
    pump(server, client, &saddr);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "not connected");

    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    memset(longct, 'x', sizeof(longct));
    longct[sizeof(longct) - 1] = '\0';

    ch = netchan_chan_open(client, NETCHAN_RELIABLE,
                           NETCHAN_DIR_SEND, longct);
    CHECK(ch != NULL, "chan_open failed");

    local = netchan_chan_content_type(ch);
    CHECK(strlen(local) == 63, "opener did not cap the content type at 63");

    pump_both(client, server, &caddr, &saddr);

    sch = NULL;
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_CHAN_OPEN && ev.ch) sch = ev.ch;
    CHECK(sch != NULL, "no chan_open event on the peer");

    remote = netchan_chan_content_type(sch);
    CHECK(strlen(remote) == 63, "peer did not cap the content type at 63");
    CHECK(strcmp(local, remote) == 0, "the two ends cut the name differently");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* A message too large for one datagram is fragmented by the sender and put back
 * together by the receiver. A small MTU forces the split. This guards the
 * default (reassembly-on) path; the NETCHAN_NO_REASSEMBLY build has its own
 * test that the same message is instead dropped. */
static void
test_fragmented_reassembly(void)
{
    struct netchan_conn *client = netchan_open(0);
    struct netchan_conn *server = netchan_open(1);
    struct nc_addr caddr = make_addr(0x7f000001, 10060);
    struct nc_addr saddr = make_addr(0x7f000001, 20060);
    struct netchan_cfg cfg;
    struct netchan_event ev;
    struct netchan_chan *cs, *srv = NULL;
    uint8_t msg[200];
    uint8_t buf[256];
    int rd = -1;
    size_t i;

    TEST(fragmented_reassembly);
    CHECK(client && server, "alloc failed");

    /* The receiver places each fragment at its own max_frag_payload stride, so
     * both ends must share the MTU for reassembly to line up. */
    netchan_cfg_default(&cfg);
    cfg.mtu = 80;                 /* well under the message, forces a split */
    netchan_config(client, &cfg);
    netchan_config(server, &cfg);

    establish(client, server, &caddr, &saddr);

    cs = netchan_chan_open(client, NETCHAN_UNRELIABLE, NETCHAN_DIR_SEND, "f");
    CHECK(cs != NULL, "chan_open failed");
    pump(client, server, &caddr);
    pump(server, client, &saddr);
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_CHAN_OPEN && ev.ch)
            srv = ev.ch;
    while (netchan_poll(client, &ev)) {}
    CHECK(srv != NULL, "server did not get the channel");

    for (i = 0; i < sizeof(msg); i++)
        msg[i] = (uint8_t)(i * 7 + 1);
    CHECK(netchan_chan_write(cs, msg, sizeof(msg)) == (int)sizeof(msg),
          "write failed");
    pump(client, server, &caddr);

    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DATA && ev.ch)
            rd = netchan_chan_read(ev.ch, buf, sizeof(buf));

    CHECK(rd == (int)sizeof(msg), "reassembled message wrong size");
    CHECK(memcmp(buf, msg, sizeof(msg)) == 0, "reassembled bytes mismatch");
    CHECK(netchan_frags_dropped(server) == 0, "a reassembled message was counted as dropped");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

/* Phase 3: the per-connection footprint scales with the sizing, so a shard
 * pays for the players it chose to support rather than a compile-time maximum. */
static void
test_sizing_footprint(void)
{
    struct netchan_sizing def, small, big;
    size_t f_def, f_small, f_big, f_null;

    TEST(sizing_footprint);
    netchan_sizing_default(&def);

    small = def;
    small.pool_bufs = 8;
    small.max_msg = 256;
    small.max_chan = 2;

    big = def;
    big.pool_bufs = def.pool_bufs * 2;

    f_null = netchan_footprint(NULL);
    f_def = netchan_footprint(&def);
    f_small = netchan_footprint(&small);
    f_big = netchan_footprint(&big);

    CHECK(f_null == f_def, "NULL sizing is not the default sizing");
    CHECK(f_small < f_def, "a small profile is not smaller than the default");
    CHECK(f_big > f_def, "doubling the buffer count did not grow the footprint");
    /* The buffer store dominates: doubling pool_bufs adds at least one store. */
    CHECK(f_big - f_def >= (size_t)def.pool_bufs * def.max_msg,
          "the extra buffers did not account for the growth");
    /* A zero field falls back to the default, so an all-zero sizing matches. */
    {
        struct netchan_sizing zero;
        memset(&zero, 0, sizeof(zero));
        CHECK(netchan_footprint(&zero) == f_def, "zero sizing is not the default");
    }
    PASS();
}

/* A connection opened at the smallest sensible profile still completes the
 * handshake and moves a message, so the sizing path is not just smaller on
 * paper. */
static void
test_small_profile_handshake_and_data(void)
{
    struct netchan_sizing small;
    struct netchan_conn *client, *server;
    struct nc_addr caddr = make_addr(0x7f000001, 10050);
    struct nc_addr saddr = make_addr(0x7f000001, 20050);
    struct netchan_event ev;
    struct netchan_chan *ch, *sch;
    const char *msg = "hi";
    char buf[64];
    int rd;

    TEST(small_profile_handshake_and_data);
    netchan_sizing_default(&small);
    small.pool_bufs = 4;
    small.max_msg = 64;
    small.max_chan = 1;

    client = netchan_open_sized(0, &small);
    server = netchan_open_sized(1, &small);
    CHECK(client && server, "sized open failed");

    establish(client, server, &caddr, &saddr);
    CHECK(netchan_state(client) == NETCHAN_STATE_CONNECTED, "client not connected");

    ch = netchan_chan_open(client, NETCHAN_RELIABLE, NETCHAN_DIR_SEND, "s");
    CHECK(ch != NULL, "chan_open failed at the small profile");
    pump_both(client, server, &caddr, &saddr);
    while (netchan_poll(client, &ev)) {}
    while (netchan_poll(server, &ev)) {}

    CHECK(netchan_chan_write(ch, msg, strlen(msg)) == (int)strlen(msg),
          "write failed");
    pump_both(client, server, &caddr, &saddr);

    sch = NULL;
    while (netchan_poll(server, &ev))
        if (ev.type == NETCHAN_EV_DATA && ev.ch)
            sch = ev.ch;
    CHECK(sch != NULL, "no data event at the small profile");
    rd = netchan_chan_read(sch, buf, sizeof(buf));
    CHECK(rd == (int)strlen(msg) && memcmp(buf, msg, rd) == 0, "data mismatch");

    /* The one channel the profile allows is in use; a second must be refused
     * rather than overrun the pool. */
    CHECK(netchan_chan_open(client, NETCHAN_RELIABLE, NETCHAN_DIR_SEND, "t") == NULL,
          "a second channel opened past max_chan=1");

    netchan_close(client);
    netchan_close(server);
    PASS();
}

int
main(void)
{
    printf("netchan tests:\n");

    test_handshake();
    test_handshake_dropped_accept();
    test_handshake_duplicate_accept();
    test_handshake_init_wrong_id();
    test_service_now_behind_recv();
    test_unreliable_datagram();
    test_reliable_datagram();
    test_bidirectional_channels();
    test_multiple_messages();
    test_connection_migration();
    test_migration_return_routability();
    test_channel_close();
    test_peek_id();
    test_graceful_disconnect();
    test_duplicate_disconnect();
    test_simultaneous_disconnect();
    test_disconnect_outside_connected();
    test_stats();
    test_accessors();
    test_content_type_truncation();
    test_redirect_handoff();
    test_redirect_handoff_v6();
    test_redirect_dropped_retransmits();
    test_redirect_reap();
    test_redirect_duplicate_once();
    test_redirect_preconditions();
    test_cookie_handshake();
    test_cookie_challenge_builder();
    test_fragmented_reassembly();
    test_sizing_footprint();
    test_small_profile_handshake_and_data();

    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return tests_passed == tests_run ? 0 : 1;
}
