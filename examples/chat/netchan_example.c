/* netchan_example.c : chat server + client over localhost UDP */
/*
 * Demonstrates netchan with real sockets: one server, up to 4 clients.
 *
 * Build:
 *   cc -Wall -W -o netchan_example netchan_example.c netchan.c
 *
 * Run (each in a separate terminal):
 *   ./netchan_example server
 *   ./netchan_example client Alice
 *   ./netchan_example client Bob
 *
 * Type messages in any client terminal. They appear on all other clients.
 * Ctrl-C or "quit" to disconnect.
 */

#include "netchan.h"
#include "nc_server.h"
#include "nc_udp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <poll.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#define SERVER_PORT 9900
#define MAX_PEERS   4
#define TICK_MS     50
#define MSG_MAX     512

static volatile sig_atomic_t running = 1;

static void
handle_sigint(int sig)
{
    (void)sig;
    running = 0;
}

/* Return monotonic time in milliseconds. */
static uint32_t
now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* Create a non-blocking UDP socket bound to the given port (0 for any). */
static int
udp_socket(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {0};
    int one = 1;

    if (fd < 0) { perror("socket"); exit(1); }

    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        exit(1);
    }
    return fd;
}

/* Send all pending netchan packets out through the UDP socket. */
static void
flush_sends(int fd, struct netchan_conn *conn)
{
    uint8_t buf[2048];
    struct nc_addr dst = {0};

    for (;;) {
        struct sockaddr_storage ss;
        socklen_t sl;
        size_t n;

        n = netchan_send_next(conn, buf, sizeof(buf), &dst, now_ms());
        if (n == 0) break;
        sl = nc_udp_to_sockaddr(&dst, &ss);
        if (sl == 0) continue;
        sendto(fd, buf, n, 0, (struct sockaddr *)&ss, sl);
    }
}

/*-------------------------------------------------------------
 * Server: accept up to MAX_PEERS clients, broadcast messages
 *
 * The demux, the cookie admission, the fixed pool of connections, and the
 * reaping of closed peers all live in nc_server now. What stays here is the
 * application's own per-peer state: a display name and the send channel this
 * server pushes broadcasts down. That table is keyed by the conn pointer
 * nc_server hands back with every event.
 *-------------------------------------------------------------*/

struct peer {
    struct netchan_conn *conn;     /* the identity nc_server gives us */
    struct netchan_chan *send_ch;  /* our send channel to them */
    char name[MSG_MAX];
};

/* Send every datagram the server has queued: cookie challenges first, then
 * each peer's own output. */
static void
flush_server(int fd, struct nc_server *srv)
{
    uint8_t buf[2048];
    struct nc_addr dst = {0};

    for (;;) {
        struct sockaddr_storage ss;
        socklen_t sl;
        size_t n = nc_server_send_next(srv, buf, sizeof(buf), &dst, now_ms());

        if (n == 0) break;
        sl = nc_udp_to_sockaddr(&dst, &ss);
        if (sl == 0) continue;
        sendto(fd, buf, n, 0, (struct sockaddr *)&ss, sl);
    }
}

static struct peer *
peer_of(struct peer peers[], struct netchan_conn *conn)
{
    for (int i = 0; i < MAX_PEERS; i++)
        if (peers[i].conn == conn)
            return &peers[i];
    return NULL;
}

static void
server_broadcast(struct peer peers[], struct netchan_conn *from,
                 const char *text, size_t len)
{
    for (int i = 0; i < MAX_PEERS; i++) {
        if (!peers[i].conn || !peers[i].send_ch || peers[i].conn == from)
            continue;
        netchan_chan_write(peers[i].send_ch, text, len);
    }
}

static void
run_server(void)
{
    int fd = udp_socket(SERVER_PORT);
    struct nc_server_cfg cfg;
    struct nc_server *srv;
    struct peer peers[MAX_PEERS] = {{0}};

    nc_server_cfg_default(&cfg);
    cfg.max_peers = MAX_PEERS;
    srv = nc_server_create(&cfg);
    if (!srv) { fprintf(stderr, "nc_server_create failed\n"); exit(1); }

    printf("server listening on 127.0.0.1:%d (max %d peers)\n",
           SERVER_PORT, MAX_PEERS);

    while (running) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        struct netchan_conn *conn;
        struct netchan_event ev;
        int ret = poll(&pfd, 1, TICK_MS);

        if (ret > 0 && (pfd.revents & POLLIN)) {
            uint8_t pkt[2048];
            struct sockaddr_storage from;
            struct nc_addr naddr;
            socklen_t fromlen = sizeof(from);
            ssize_t n;

            n = recvfrom(fd, pkt, sizeof(pkt), 0,
                         (struct sockaddr *)&from, &fromlen);
            if (n > 0) {
                /* One call routes to the right peer, admits a cookie-bearing
                 * newcomer, or answers a cold INIT with a challenge and takes
                 * no slot. */
                nc_udp_from_sockaddr(&naddr, (struct sockaddr *)&from,
                                     fromlen);
                nc_server_feed(srv, pkt, (size_t)n, &naddr, now_ms());
            }
        }

        nc_server_service(srv, now_ms());

        while (nc_server_poll(srv, &conn, &ev)) {
            struct peer *p = peer_of(peers, conn);

            switch (ev.type) {
            case NETCHAN_EV_CONNECTED: {
                /* A new peer took a slot. Record it and open the channel we
                 * push broadcasts down. */
                struct peer *slot = peer_of(peers, NULL);

                if (!slot) break;   /* cannot happen: pool sized to MAX_PEERS */
                slot->conn = conn;
                snprintf(slot->name, sizeof(slot->name), "peer-%d",
                         (int)(slot - peers));
                slot->send_ch = netchan_chan_open(conn, NETCHAN_RELIABLE,
                                                  NETCHAN_DIR_SEND, "chat");
                printf("server: %s connected\n", slot->name);
                break;
            }

            case NETCHAN_EV_CHAN_OPEN:
                /* the client opened its channel; nothing to store, we read
                 * from ev.ch when data arrives */
                break;

            case NETCHAN_EV_DATA: {
                char buf[MSG_MAX], out[MSG_MAX];
                int rd, outlen;

                if (!p) break;
                rd = netchan_chan_read(ev.ch, buf, sizeof(buf) - 1);
                if (rd <= 0) break;
                buf[rd] = '\0';

                /* first message is the client's name */
                if (p->name[0] == 'p' && strcmp(p->name, buf) != 0) {
                    snprintf(p->name, sizeof(p->name), "%s", buf);
                    printf("server: peer is \"%s\"\n", p->name);
                    break;
                }

                printf("[%s] %s\n", p->name, buf);
                outlen = snprintf(out, sizeof(out), "[%s] %s", p->name, buf);
                server_broadcast(peers, conn, out, (size_t)outlen);
                break;
            }

            case NETCHAN_EV_DISCONNECTED:
                /* nc_server reaps the connection; we only drop our own
                 * record of it. */
                if (p) {
                    printf("server: %s disconnected\n", p->name);
                    memset(p, 0, sizeof(*p));
                }
                break;
            }
        }

        flush_server(fd, srv);
    }

    nc_server_destroy(srv);
    close(fd);
    printf("server: shutdown\n");
}

/*-------------------------------------------------------------
 * Client: connect, open a chat channel, read from stdin
 *-------------------------------------------------------------*/

static void
run_client(const char *name)
{
    int fd = udp_socket(0);
    struct sockaddr_in saddr = {0};
    struct netchan_chan *send_ch = NULL;
    struct netchan_chan *recv_ch = NULL;
    struct netchan_conn *conn;
    struct nc_addr server_naddr;
    int connected = 0;

    saddr.sin_family = AF_INET;
    saddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    saddr.sin_port = htons(SERVER_PORT);

    nc_udp_from_sockaddr(&server_naddr, (struct sockaddr *)&saddr,
                         sizeof(saddr));

    conn = netchan_open(0);
    netchan_connect(conn, &server_naddr);
    flush_sends(fd, conn);

    printf("connecting as \"%s\"...\n", name);

    while (running) {
        /*
         * Poll both the UDP socket and stdin. The socket carries
         * netchan packets; stdin carries user-typed chat messages.
         */
        struct pollfd pfds[2];
        struct netchan_event ev;

        pfds[0].fd = fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = STDIN_FILENO;
        pfds[1].events = connected ? POLLIN : 0;

        poll(pfds, 2, TICK_MS);

        /* read incoming UDP packets */
        if (pfds[0].revents & POLLIN) {
            uint8_t pkt[2048];
            struct sockaddr_storage from;
            socklen_t fromlen = sizeof(from);
            ssize_t n = recvfrom(fd, pkt, sizeof(pkt), 0,
                                 (struct sockaddr *)&from, &fromlen);
            if (n > 0) {
                struct nc_addr naddr;
                nc_udp_from_sockaddr(&naddr, (struct sockaddr *)&from,
                                     fromlen);
                netchan_feed(conn, pkt, (size_t)n, &naddr, now_ms());
            }
        }

        netchan_service(conn, now_ms());
        flush_sends(fd, conn);

        /* process events */
        while (netchan_poll(conn, &ev)) {
            switch (ev.type) {
            case NETCHAN_EV_CONNECTED:
                printf("connected!\n");
                connected = 1;

                /* open a reliable channel for sending chat messages */
                send_ch = netchan_chan_open(conn, NETCHAN_RELIABLE,
                                           NETCHAN_DIR_SEND, "chat");
                flush_sends(fd, conn);

                /* send our name as the first message */
                netchan_chan_write(send_ch, name, strlen(name));
                flush_sends(fd, conn);
                break;

            case NETCHAN_EV_CHAN_OPEN:
                /* the server opened a channel to us for receiving */
                recv_ch = ev.ch;
                break;

            case NETCHAN_EV_DATA: {
                char buf[MSG_MAX];
                int rd = netchan_chan_read(ev.ch, buf, sizeof(buf) - 1);
                if (rd > 0) {
                    buf[rd] = '\0';
                    printf("%s\n", buf);
                }
                break;
            }

            case NETCHAN_EV_DISCONNECTED:
                printf("disconnected by server\n");
                running = 0;
                break;
            }
        }

        flush_sends(fd, conn);

        /* read a line from stdin and send it */
        if (connected && send_ch && (pfds[1].revents & POLLIN)) {
            char line[MSG_MAX];

            if (fgets(line, sizeof(line), stdin)) {
                struct netchan_conn_stats cs;
                /* strip newline */
                size_t len = strlen(line);

                if (len > 0 && line[len - 1] == '\n')
                    line[--len] = '\0';
                if (len == 0) continue;

                if (strcmp(line, "quit") == 0) {
                    running = 0;
                    break;
                }

                /* print stats inline with the message */
                netchan_conn_stats(conn, &cs);
                printf("(rtt %ums, %u sent, %u recv) > %s\n",
                       cs.rtt_ms, cs.pkts_sent, cs.pkts_recv, line);

                netchan_chan_write(send_ch, line, len);
                flush_sends(fd, conn);
            }
        }
    }

    /* tell the server we are leaving before dropping the socket, so it
     * does not wait out the idle timeout to notice. */
    netchan_disconnect(conn);
    flush_sends(fd, conn);
    netchan_close(conn);
    close(fd);
    (void)recv_ch;
}

/*-------------------------------------------------------------
 * Main
 *-------------------------------------------------------------*/

int
main(int argc, char **argv)
{
    signal(SIGINT, handle_sigint);

    if (argc < 2) {
        fprintf(stderr, "usage: %s server\n", argv[0]);
        fprintf(stderr, "       %s client <name>\n", argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "server") == 0) {
        run_server();
    } else if (strcmp(argv[1], "client") == 0) {
        const char *name = (argc > 2) ? argv[2] : "anon";
        run_client(name);
    } else {
        fprintf(stderr, "unknown mode: %s\n", argv[1]);
        return 1;
    }
    return 0;
}
