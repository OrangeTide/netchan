/* h_size.c : reproduce the sizing-overflow finding (core H-003). An overflowing
 * sizing must be refused (netchan_footprint 0, netchan_open_sized NULL), per the
 * header's "NULL on a bad sizing". Before the fix the product wrapped to a small
 * total and open returned a non-NULL, undersized connection. */
#include "netchan.h"
#include <stdio.h>

int
main(void)
{
    struct netchan_sizing s, d;

    netchan_sizing_default(&s);
    s.pool_bufs = 2;
    s.max_msg = (size_t)1 << 63;   /* pool_bufs * max_msg overflows size_t */
    s.max_chan = 1;

    if (netchan_footprint(&s) != 0) { printf("footprint not refused\n"); return 1; }
    if (netchan_open_sized(0, &s) != NULL) { printf("open not refused\n"); return 1; }

    netchan_sizing_default(&d);
    if (netchan_footprint(&d) == 0) { printf("default refused\n"); return 1; }

    printf("survived\n");
    return 0;
}
