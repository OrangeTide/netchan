/* fuzz_stun.c : drive the STUN response parser and the room-code decoder */

#include "nc_nat.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t txn[NC_STUN_TXN_LEN];
    struct nc_addr out;
    char code[64];

    /* A fixed transaction id: the parser must reject a reply that does not
     * echo it without reading past the packet. */
    memset(txn, 0x5a, sizeof(txn));
    memset(&out, 0, sizeof(out));
    nc_stun_parse_response(data, size, txn, &out);

    /* The room-code decoder takes a C string; give it a bounded, terminated
     * copy of the input. */
    {
        size_t n = size < sizeof(code) - 1 ? size : sizeof(code) - 1;
        memcpy(code, data, n);
        code[n] = '\0';
        nc_roomcode_decode(code, &out);
    }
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
        if (!f) { fprintf(stderr, "fuzz_stun: cannot open %s\n", argv[i]); return 1; }
        n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz_stun: replayed %d input(s)\n", argc - 1);
    return 0;
}
#endif
