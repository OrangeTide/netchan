/* fuzz_reach.c : drive the hole-punch packet classifier with hostile bytes */

#include "nc_reach.h"
#include "nc_addr.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static struct nc_addr
mk(uint32_t ip, uint16_t port)
{
    struct nc_addr a;
    memset(&a, 0, sizeof(a));
    a.len = 7; a.a[0] = 4;
    a.a[1] = ip >> 24; a.a[2] = ip >> 16; a.a[3] = ip >> 8; a.a[4] = ip;
    a.a[5] = port >> 8; a.a[6] = port;
    return a;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct nc_reach s;
    struct nc_addr me = mk(0x0a000001, 4000);
    struct nc_addr peer = mk(0x0a000002, 5000);

    if (nc_reach_session(&s, &me, &peer) != NC_REACH_OK)
        return 0;
    nc_reach_parse(&s, data, size);
    return 0;
}

#ifdef FUZZ_STANDALONE
#include <stdio.h>
int
main(int argc, char **argv)
{
    uint8_t buf[65536];
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        size_t n;
        if (!f) { fprintf(stderr, "fuzz_reach: cannot open %s\n", argv[i]); return 1; }
        n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz_reach: replayed %d input(s)\n", argc - 1);
    return 0;
}
#endif
