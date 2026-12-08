/* fuzz_keystore.c : drive the keystore file loader with hostile file contents.
 *
 * The keystore API is file-based, so the harness writes the fuzz input to a
 * temp file and loads it. The loader parses the on-disk format; it must reject
 * a malformed file without reading past it or trusting a short field. */

#include "keystore.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char path[] = "/tmp/nc_fuzz_ks_XXXXXX";
    int fd = mkstemp(path);
    uint8_t sk[64], pk[32];

    if (fd < 0)
        return 0;
    if (size && write(fd, data, size) < 0) { close(fd); unlink(path); return 0; }
    close(fd);

    /* Both the unencrypted and the passphrase paths through the parser. */
    ks_keyfile_load(path, NULL, sk, pk);
    ks_keyfile_load(path, "pw", sk, pk);
    ks_keyfile_encrypted(path);

    unlink(path);
    return 0;
}

#ifdef FUZZ_STANDALONE
int
main(int argc, char **argv)
{
    uint8_t buf[65536];
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        size_t n;
        if (!f) { fprintf(stderr, "fuzz_keystore: cannot open %s\n", argv[i]); return 1; }
        n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz_keystore: replayed %d input(s)\n", argc - 1);
    return 0;
}
#endif
