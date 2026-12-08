/* nc_server_test.c : admission, demux, reap, and capacity for the server layer.
 *
 * A plain core connection stands in for a client; the server side is an
 * nc_server. The two are pumped over an in-process loopback, so no socket is
 * involved and the clock is a variable the test advances. */

#include "nc_server.h"
#include "netchan.h"

#include <stdio.h>
#include <string.h>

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

/* One client->server step: deliver everything the client has queued. */
static void
push_client(struct netchan_conn *cl, struct nc_server *sv,
            const struct nc_addr *ca)
{
    uint8_t buf[2048];
    struct nc_addr dst;
    size_t n;

    while ((n = netchan_send_next(cl, buf, sizeof(buf), &dst, g_now)) > 0)
        nc_server_feed(sv, buf, n, ca, g_now);
}

/* Pump both directions to quiescence. */
static void
pump_cs(struct netchan_conn *cl, struct nc_server *sv,
        const struct nc_addr *ca, const struct nc_addr *sa)
{
    uint8_t buf[2048];
    struct nc_addr dst;
    size_t n;
    int it;

    for (it = 0; it < 16; it++) {
        int moved = 0;
        while ((n = netchan_send_next(cl, buf, sizeof(buf), &dst, g_now)) > 0) {
            nc_server_feed(sv, buf, n, ca, g_now);
            moved = 1;
        }
        while ((n = nc_server_send_next(sv, buf, sizeof(buf), &dst, g_now)) > 0) {
            netchan_feed(cl, buf, n, sa, g_now);
            moved = 1;
        }
        if (!moved)
            break;
    }
}

static void
drain_server(struct nc_server *sv)
{
    struct netchan_conn *c;
    struct netchan_event ev;
    while (nc_server_poll(sv, &c, &ev)) { /* drain and reap */ }
}

static void
test_admission_allocates_nothing_without_cookie(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    struct netchan_conn *cl;
    struct nc_addr ca = make_addr(0x0a000001, 5000);
    struct nc_addr sa = make_addr(0x0a0000ff, 6000);

    TEST(admission_allocates_nothing_without_cookie);
    nc_server_cfg_default(&cfg);
    cfg.max_peers = 8;
    sv = nc_server_create(&cfg);
    cl = netchan_open(0);
    CHECK(sv && cl, "alloc failed");

    netchan_connect(cl, &sa);
    /* Only the cold INIT reaches the server; the challenge is not delivered. */
    push_client(cl, sv, &ca);
    CHECK(nc_server_peer_count(sv) == 0, "a cold INIT allocated a peer");

    netchan_close(cl);
    nc_server_destroy(sv);
    PASS();
}

static void
test_admission_with_cookie_connects(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    struct netchan_conn *cl;
    struct nc_addr ca = make_addr(0x0a000002, 5000);
    struct nc_addr sa = make_addr(0x0a0000ff, 6000);

    TEST(admission_with_cookie_connects);
    nc_server_cfg_default(&cfg);
    cfg.max_peers = 8;
    sv = nc_server_create(&cfg);
    cl = netchan_open(0);
    CHECK(sv && cl, "alloc failed");

    netchan_connect(cl, &sa);
    pump_cs(cl, sv, &ca, &sa);   /* cold INIT, challenge, cookie INIT, accept */
    CHECK(nc_server_peer_count(sv) == 1, "a cookie INIT did not admit a peer");
    CHECK(netchan_state(cl) == NETCHAN_STATE_CONNECTED, "client not connected");

    netchan_close(cl);
    nc_server_destroy(sv);
    PASS();
}

static void
test_spoofed_flood_allocates_nothing(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    uint8_t buf[2048];
    struct nc_addr dst;
    int i;

    TEST(spoofed_flood_allocates_nothing);
    nc_server_cfg_default(&cfg);
    cfg.max_peers = 8;
    sv = nc_server_create(&cfg);
    CHECK(sv, "alloc failed");

    /* Many cold INITs from many spoofed source addresses. Each is built with a
     * throwaway client whose cold INIT we feed from a distinct address. */
    for (i = 0; i < 200; i++) {
        struct netchan_conn *cl = netchan_open(0);
        struct nc_addr sa = make_addr(0x0a0000ff, 6000);
        struct nc_addr spoof = make_addr(0x30000000 + (uint32_t)i, 7000);
        size_t n;

        netchan_connect(cl, &sa);
        n = netchan_send_next(cl, buf, sizeof(buf), &dst, g_now);
        if (n > 0)
            nc_server_feed(sv, buf, n, &spoof, g_now);
        netchan_close(cl);
    }
    CHECK(nc_server_peer_count(sv) == 0, "a spoofed flood allocated peers");

    nc_server_destroy(sv);
    PASS();
}

static void
test_two_clients_demux(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    struct netchan_conn *a, *b;
    struct nc_addr aa = make_addr(0x0a000003, 5000);
    struct nc_addr ba = make_addr(0x0a000004, 5000);
    struct nc_addr sa = make_addr(0x0a0000ff, 6000);

    TEST(two_clients_demux);
    nc_server_cfg_default(&cfg);
    cfg.max_peers = 8;
    sv = nc_server_create(&cfg);
    a = netchan_open(0);
    b = netchan_open(0);
    CHECK(sv && a && b, "alloc failed");

    netchan_connect(a, &sa);
    netchan_connect(b, &sa);
    pump_cs(a, sv, &aa, &sa);
    pump_cs(b, sv, &ba, &sa);
    CHECK(nc_server_peer_count(sv) == 2, "two clients did not both admit");
    CHECK(netchan_state(a) == NETCHAN_STATE_CONNECTED &&
          netchan_state(b) == NETCHAN_STATE_CONNECTED, "both not connected");
    CHECK(netchan_id(a) != netchan_id(b), "two peers share an id");

    netchan_close(a);
    netchan_close(b);
    nc_server_destroy(sv);
    PASS();
}

static void
test_capacity_refuses_without_allocating(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    struct netchan_conn *a, *b;
    struct nc_addr aa = make_addr(0x0a000005, 5000);
    struct nc_addr ba = make_addr(0x0a000006, 5000);
    struct nc_addr sa = make_addr(0x0a0000ff, 6000);

    TEST(capacity_refuses_without_allocating);
    nc_server_cfg_default(&cfg);
    cfg.max_peers = 1;
    sv = nc_server_create(&cfg);
    a = netchan_open(0);
    b = netchan_open(0);
    CHECK(sv && a && b, "alloc failed");

    netchan_connect(a, &sa);
    pump_cs(a, sv, &aa, &sa);
    CHECK(nc_server_peer_count(sv) == 1, "first client not admitted");

    netchan_connect(b, &sa);
    pump_cs(b, sv, &ba, &sa);
    CHECK(nc_server_peer_count(sv) == 1, "a full server admitted a second peer");
    CHECK(netchan_state(b) != NETCHAN_STATE_CONNECTED, "second client connected");

    netchan_close(a);
    netchan_close(b);
    nc_server_destroy(sv);
    PASS();
}

static void
test_reap_frees_the_slot(void)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    struct netchan_conn *a, *b;
    struct nc_addr aa = make_addr(0x0a000007, 5000);
    struct nc_addr ba = make_addr(0x0a000008, 5000);
    struct nc_addr sa = make_addr(0x0a0000ff, 6000);

    TEST(reap_frees_the_slot);
    nc_server_cfg_default(&cfg);
    cfg.max_peers = 1;
    sv = nc_server_create(&cfg);
    a = netchan_open(0);
    b = netchan_open(0);
    CHECK(sv && a && b, "alloc failed");

    netchan_connect(a, &sa);
    pump_cs(a, sv, &aa, &sa);
    drain_server(sv);
    CHECK(nc_server_peer_count(sv) == 1, "first client not admitted");

    /* The client leaves. Its DISCONNECT reaches the server, which closes the
     * peer; draining its events recycles the one slot. */
    netchan_disconnect(a);
    pump_cs(a, sv, &aa, &sa);
    nc_server_service(sv, g_now);
    drain_server(sv);
    CHECK(nc_server_peer_count(sv) == 0, "the slot was not reaped");

    /* The freed slot takes a new client. */
    netchan_connect(b, &sa);
    pump_cs(b, sv, &ba, &sa);
    CHECK(nc_server_peer_count(sv) == 1, "the reaped slot was not reused");
    CHECK(netchan_state(b) == NETCHAN_STATE_CONNECTED, "reused slot not connected");

    netchan_close(a);
    netchan_close(b);
    nc_server_destroy(sv);
    PASS();
}

int
main(void)
{
    printf("nc_server tests:\n");
    test_admission_allocates_nothing_without_cookie();
    test_admission_with_cookie_connects();
    test_spoofed_flood_allocates_nothing();
    test_two_clients_demux();
    test_capacity_refuses_without_allocating();
    test_reap_frees_the_slot();
    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return tests_passed == tests_run ? 0 : 1;
}
