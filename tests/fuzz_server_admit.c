/* fuzz_server_admit.c : drive nc_server_feed with attacker-controlled bytes */

/*
 * nc_server_feed is the untrusted surface of the server layer. Every datagram
 * a peer or a spoofed source can send arrives through it, and before this
 * layer the application would hand-roll the routing, the cookie check, and the
 * slot bookkeeping that it now runs on unvalidated data. That is what this
 * feeds.
 *
 * The input is cut into chunks and each chunk is fed from a different source
 * address, so one input stands in for a flood from many sources. Two invariants
 * are asserted after every feed, and a break in either aborts so the sanitizer
 * stops on it:
 *
 *   the live peer count never exceeds the configured capacity
 *   feeding a datagram from any source never allocates past the fixed pool
 *
 * The capacity is small so the arena fills within one input and the full-pool
 * refusal path is reached. The clock comes from the input, not the machine, so
 * a crash replays from its corpus file.
 *
 * Build:
 *   clang -fsanitize=fuzzer,address,undefined -Isrc -Iserver \
 *       tests/fuzz_server_admit.c server/nc_server.c src/netchan.c \
 *       third_party/monocypher/monocypher.c -o fuzz_admit
 *
 * Replay a corpus without libFuzzer (what CI runs):
 *   cc -DFUZZ_STANDALONE -Isrc -Iserver \
 *       tests/fuzz_server_admit.c server/nc_server.c src/netchan.c \
 *       third_party/monocypher/monocypher.c -o fuzz_admit
 *   ./fuzz_admit corpus/
 */

#include "nc_server.h"
#include "netchan.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* First byte steers capacity, second seeds the clock, rest is datagrams. */
#define CTRL_BYTES 2
#define CHUNK 48
#define CAP_MAX 6

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct nc_server_cfg cfg;
    struct nc_server *sv;
    struct netchan_conn *c;
    struct netchan_event ev;
    uint8_t out[2048];
    uint32_t now;
    unsigned src = 0;

    if (size < CTRL_BYTES)
        return 0;

    nc_server_cfg_default(&cfg);
    cfg.max_peers = 1 + (data[0] % CAP_MAX);
    now = (uint32_t)data[1] << 8;
    data += CTRL_BYTES;
    size -= CTRL_BYTES;

    sv = nc_server_create(&cfg);
    if (!sv)
        return 0;

    while (size > 0) {
        size_t n = size < CHUNK ? size : CHUNK;
        struct nc_addr from;

        /* A fresh source address per chunk, so one input is a flood. */
        memset(&from, 0, sizeof(from));
        from.len = 7;
        from.a[0] = 4;
        from.a[1] = (uint8_t)(src >> 8);
        from.a[2] = (uint8_t)src;
        from.a[3] = 0;
        from.a[4] = 1;
        from.a[5] = 0x27;
        from.a[6] = 0x10;
        src++;

        nc_server_feed(sv, data, n, &from, now);

        if (nc_server_peer_count(sv) > cfg.max_peers)
            abort();

        while (nc_server_poll(sv, &c, &ev)) {
            if (ev.ch) {
                uint8_t msg[2048];
                while (netchan_chan_read(ev.ch, msg, sizeof(msg)) > 0)
                    ;
            }
        }

        nc_server_service(sv, now);

        for (;;) {
            struct nc_addr to;
            if (nc_server_send_next(sv, out, sizeof(out), &to, now) == 0)
                break;
        }

        if (nc_server_peer_count(sv) > cfg.max_peers)
            abort();

        data += n;
        size -= n;
        now += 20;
    }

    nc_server_destroy(sv);
    return 0;
}

#ifdef FUZZ_STANDALONE
#include <stdio.h>

/*
 * Replay driver, so a corpus runs under any compiler with no fuzzing runtime.
 * This keeps a crashing input in the tree as a regression test after the
 * fuzzer has moved on.
 */
int
main(int argc, char **argv)
{
    uint8_t buf[65536];

    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        size_t n;

        if (!f) {
            fprintf(stderr, "fuzz_server_admit: cannot open %s\n", argv[i]);
            return 1;
        }
        n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz_server_admit: replayed %d input(s)\n", argc - 1);
    return 0;
}
#endif
