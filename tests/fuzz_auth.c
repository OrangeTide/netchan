/* fuzz_auth.c : drive the auth message decoder with hostile bytes.
 *
 * A server-side nc_auth is fed arbitrary datagrams through nc_auth_feed, the
 * one untrusted entry point. The callbacks are inert stubs: the point is the
 * message and form decoders (nc_auth.c, nc_auth_ia.c), not the policy. */

#include "nc_auth.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static unsigned
cb_methods(void *ctx, const char *user)
{
    (void)ctx; (void)user;
    return 0xffffffffu;   /* offer everything, so the decoder is reached */
}

static bool
cb_check_key(void *ctx, const char *user, const uint8_t pk[32])
{
    (void)ctx; (void)user; (void)pk;
    return false;
}

static bool
cb_check_password(void *ctx, const char *user, const char *password)
{
    (void)ctx; (void)user; (void)password;
    return false;
}

static void
send_sink(void *ctx, const void *msg, size_t len)
{
    (void)ctx; (void)msg; (void)len;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct nc_auth a;
    struct nc_auth_server_cb cb;
    uint8_t sid[32];

    memset(sid, 0x11, sizeof(sid));
    memset(&cb, 0, sizeof(cb));
    cb.methods = cb_methods;
    cb.check_key = cb_check_key;
    cb.check_password = cb_check_password;

    nc_auth_server_init(&a, sid, &cb, send_sink, NULL);
    /* Feed the whole input as one message; the decoder must bound every field
     * against len and never read past it. */
    nc_auth_feed(&a, data, size);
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
        if (!f) { fprintf(stderr, "fuzz_auth: cannot open %s\n", argv[i]); return 1; }
        n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz_auth: replayed %d input(s)\n", argc - 1);
    return 0;
}
#endif
