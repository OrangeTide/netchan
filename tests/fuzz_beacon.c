/* fuzz_beacon.c : drive the discovery beacon parser with hostile bytes */

#include "nc_beacon.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct nc_beacon b;
    uint32_t game;

    /* Each is an independent view of the same bytes; none may read past them. */
    nc_beacon_kind(data, size);
    memset(&b, 0, sizeof(b));
    nc_beacon_parse(&b, data, size);
    nc_beacon_probe_game(data, size, &game);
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
        if (!f) { fprintf(stderr, "fuzz_beacon: cannot open %s\n", argv[i]); return 1; }
        n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz_beacon: replayed %d input(s)\n", argc - 1);
    return 0;
}
#endif
