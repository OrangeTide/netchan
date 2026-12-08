/* h_core_rng.c : exercise the last-resort id/nonce fallback (core H-014).
 *
 * Built with -DNETCHAN_NO_OS_RANDOM, nc_random_id cannot reach any OS entropy
 * source and must use its last-resort mixer. This makes the previously
 * "reasoned only" finding runnable: the old mixer was a bare clock reading
 * XOR a fixed stack address, so two calls within the same millisecond returned
 * the same value. In particular the two words of a single path nonce were
 * identical, halving it, and consecutive ids collided.
 *
 * The fix adds a per-call counter and a splitmix64 finalizer, so the fallback
 * no longer repeats. This harness draws many ids and nonces and fails if any
 * repetition shows. It does not and cannot assert the output is cryptographic:
 * with no OS entropy the values are still guessable, which is why a deployment
 * that needs unguessable ids must run under the nc_crypto decorator. */
#include "netchan.c"
#include <stdio.h>
#include <string.h>

#define N 2000

int
main(void)
{
    static uint32_t ids[N];
    int i, j, fails = 0;

    /* Consecutive ids must differ; check the whole batch for any collision. */
    for (i = 0; i < N; i++)
        ids[i] = nc_random_id();
    for (i = 0; i < N && fails == 0; i++)
        for (j = i + 1; j < N; j++)
            if (ids[i] == ids[j]) {
                printf("ID COLLISION: draw %d == draw %d (0x%08x)\n",
                       i, j, ids[i]);
                fails++;
                break;
            }

    /* A nonce is two id words; the old fallback made them equal. Check that
     * the two halves of each nonce differ. */
    for (i = 0; i < N; i++) {
        uint8_t n[NC_PATH_NONCE_LEN];

        nc_random_nonce(n);
        if (memcmp(n, n + 4, 4) == 0) {
            printf("NONCE HALVED: both words equal\n");
            fails++;
            break;
        }
    }

    if (fails == 0) {
        printf("survived\n");
        return 0;
    }
    return 1;
}
